#include "crawler.hpp"
#include "crawler_worker.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>
#include <iomanip>
#include <sstream>
#include <filesystem>
#include <set>
#include <mutex>
#include <unordered_map>

// ============================================================
// Seeding
// ============================================================

const std::set<std::string>& defaultSeedUrls()
{
    // Edit this set to change the default seeds.
    static const std::set<std::string> urls =
    {
        "https://www.imdb.com/list/ls006131498",
        "https://www.discovermagazine.com/planet-earth/20-of-the-most-adorable-animals-to-help-make-anyones-day",
        "https://www.nick.com/shows/dora-the-explorer",
        "https://www.aun.edu.eg/engineering/index.php/hisham-abdel-ghaffar-aboulenien-mohammed",
        "https://www.imdb.com/title/tt7547410/",
        "https://www.rottentomatoes.com/browse/movies_at_home/genres:kids_and_family",
        "https://www.netflix.com/browse/genre/783",
        "https://www.directv.com/insider/top-cartoons-for-kids/",
        "https://www.disneyplus.com/browse/kids",
        "https://www.vudu.com/content/movies/kids-family",
        "https://github.com/LoayAhmed304/search-engine",
        "https://github.com",
        "https://medium.com",
        "https://www.bbc.com/news",
        "https://www.aun.edu.eg/engineering/index.php/faculty/staff",
        "https://www.theverge.com",
        "https://leetcode.com/problemset",
        "https://man7.org/linux/man-pages/",
        "https://what-if.xkcd.com/",
        "https://www.reddit.com/r/learnprogramming",
        "https://plato.stanford.edu/contents.html"
    };

    return urls;
}

std::string defaultDbPath()
{
#ifdef CROW_SOURCE_DIR
    return (std::filesystem::path(CROW_SOURCE_DIR) / "db" / "search_engine.db").string();
#else
    return "db/search_engine.db";
#endif
}

std::string defaultSchemaPath()
{
#ifdef CROW_BUILD_DIR
    return (std::filesystem::path(CROW_BUILD_DIR) / "db" / "schema.sql").string();
#else
    return "db/schema.sql";
#endif
}

bool seedDatabase(database& db, const std::set<std::string>& urls)
{
    const std::vector<std::string> list(urls.begin(), urls.end());

    if (!db.addSeedUrls(list))
    {
        std::cerr << "[Crawler] Failed to insert seed URLs.\n";
        return false;
    }

    return true;
}

bool seedDatabase(
    const std::string& dbPath,
    const std::string& schemaPath,
    const std::set<std::string>& urls)
{
    try
    {
        database db(dbPath, schemaPath);
        return seedDatabase(db, urls);
    }
    catch (const std::exception& e)
    {
        std::cerr << "[Crawler] Could not open database for seeding: "
                  << e.what() << '\n';
        return false;
    }
}
// ============================================================
// crawler implementation
// ============================================================

struct crawler::implementation
{
    using clock = std::chrono::steady_clock;

    explicit implementation(
        database& db,
        crawler_config config
    )
        : db(db),
          config(std::move(config))
    {
    }

    database& db;
    const crawler_config config;

    crawler_stats stats;

    std::vector<std::unique_ptr<crawler_worker>> workers;

    // URLs submitted to workers but not yet committed to the DB.
    //
    // A URL stays here while its result is:
    // - being downloaded,
    // - waiting in a worker's result queue,
    // - waiting in the database batch,
    // - or waiting for a failed database write to be retried.
    std::unordered_map<std::string, std::int64_t> in_flight;   // url -> host_id

    // downloads running right now, per host.
    // released when the download ENDS, not when its result is saved
    std::unordered_map<std::int64_t, std::size_t> host_in_flight;

    // urls given to workers whose result the manager has not collected yet
    std::size_t outstanding = 0;

    // Results waiting for a database write.
    std::vector<html_url> pending_pages;
    std::vector<page_links> pending_links;

    std::atomic<bool> stop_requested{false};
    std::atomic<bool> crawl_started{false};

    bool curl_initialized = false;

    std::size_t next_worker = 0;

    clock::time_point batch_started{};
    clock::time_point last_stats_report{};

    std::uint64_t last_reported_successes = 0;

    // --------------------------------------------------------
    // Configuration validation
    // --------------------------------------------------------

    bool validConfig() const noexcept
    {
        return config.worker_count > 0 &&
               config.max_concurrent_downloads_per_worker > 0 &&
               config.database_batch_size > 0 &&
               config.max_in_flight_per_host > 0 &&
               config.host_delay_ms >= 0;
    }

    // --------------------------------------------------------
    // Worker management
    // --------------------------------------------------------

    bool startWorkers()
    {
        workers.reserve(config.worker_count);

        for (std::size_t i = 0; i < config.worker_count; ++i)
        {
            auto worker = std::make_unique<crawler_worker>(
                config,
                stats
            );

            if (!worker->start())
            {
                /*std::cerr
                    << "[Crawler] Failed to start worker "
                    << i
                    << '\n';*/

                worker->stop();

                stopWorkers();

                return false;
            }

            workers.push_back(std::move(worker));
        }

        return true;
    }

    void stopWorkers()
    {
        for (auto& worker : workers)
        {
            if (worker)
                worker->stop();
        }

        workers.clear();
    }

    bool allWorkersIdle() const noexcept
    {
        for (const auto& worker : workers)
        {
            if (!worker->isIdle())
                return false;
        }

        return true;
    }

    // --------------------------------------------------------
    // Result collection
    // --------------------------------------------------------

   bool collectResults()
    {
        bool collected_any = false;

        for (auto& worker : workers)
        {
            crawl_result result;

            while (worker->tryPopResult(result))
            {
                collected_any = true;

                // the download has ended: it no longer uses a worker slot or counts
                // against its host. the url stays in in_flight until it is saved
                if (outstanding > 0)
                    --outstanding;

                const auto flying = in_flight.find(result.page.url);

                if (flying != in_flight.end())
                {
                    const auto host = host_in_flight.find(flying->second);

                    if (host != host_in_flight.end())
                    {
                        if (host->second <= 1)
                            host_in_flight.erase(host);
                        else
                            --host->second;
                    }
                }

                if (pending_pages.empty())
                    batch_started = clock::now();

                pending_pages.push_back(
                    std::move(result.page)
                );

                pending_links.push_back(
                    std::move(result.links)
                );
            }
        }

        return collected_any;
    }

    // --------------------------------------------------------
    // Database batch handling
    // --------------------------------------------------------

    bool flushBatch()
    {
        if (pending_pages.empty())
            return true;

        bool saved = false;

        try
        {
            saved = db.saveCrawledPages(
                pending_pages,
                pending_links
            );
        }
        catch (const std::exception& e)
        {
            /*std::cerr
                << "[Crawler] Database write exception: "
                << e.what()
                << '\n';
                */
        }
        catch (...)
        {
            std::cerr
                << "[Crawler] Unknown database write exception.\n";
        }

        if (!saved)
        {
            std::cerr
                << "[Crawler] Database batch write failed. "
                << "The batch will be retried.\n";

            return false;
        }

        std::uint64_t successfully_saved = 0;

        // Remove URLs from the in-flight set only after the
        // database confirms that the batch was committed.
        for (const auto& page : pending_pages)
        {
            in_flight.erase(page.url);

            if (!page.html.empty())
                ++successfully_saved;
        }

        stats.pages_saved.fetch_add(
            successfully_saved,
            std::memory_order_relaxed
        );

        /*std::cout
            << "[Crawler] Saved "
            << pending_pages.size()
            << " crawl results to the database."
            << '\n';
            */

        pending_pages.clear();
        pending_links.clear();

        return true;
    }

    bool shouldFlushBatch() const noexcept
    {
        if (pending_pages.empty())
            return false;

        if (pending_pages.size() >= config.database_batch_size)
            return true;

        // Flush smaller batches periodically rather than keeping
        // them in memory indefinitely.
        constexpr auto MAX_BATCH_AGE = std::chrono::seconds(1);

        return clock::now() - batch_started >= MAX_BATCH_AGE;
    }

    // --------------------------------------------------------
    // URL dispatch
    // --------------------------------------------------------

    std::size_t totalWorkerCapacity() const noexcept
    {
        return config.worker_count *
               config.max_concurrent_downloads_per_worker;
    }

        bool dispatchUrls()
    {
        if (workers.empty())
            return false;

        const std::size_t capacity = totalWorkerCapacity();

        // every download slot is taken
        if (outstanding >= capacity)
            return false;

        const std::size_t free_slots = capacity - outstanding;

        // hosts that already have as many downloads as they are allowed
        std::unordered_set<std::int64_t> busy_hosts;

        for (const auto& [host, running] : host_in_flight)
        {
            if (running >= config.max_in_flight_per_host)
                busy_hosts.insert(host);
        }

        // claim only what can be started now: a claimed url is leased and its host waits
        const int limit = static_cast<int>(
            std::min<std::size_t>(
                free_slots,
                static_cast<std::size_t>(std::numeric_limits<int>::max())
            )
        );

        std::vector<claimed_url> claimed;

        bool query_successful = false;

        try
        {
            query_successful = db.claimUrlsToCrawl(
                limit,
                busy_hosts,
                config.host_delay_ms,
                claimed
            );
        }
        catch (const std::exception& e)
        {
            std::cerr
                << "[Crawler] Failed to claim URLs: "
                << e.what()
                << '\n';

            return false;
        }
        catch (...)
        {
            std::cerr
                << "[Crawler] Unknown error claiming URLs.\n";

            return false;
        }

        if (!query_successful)
        {
            std::cerr
                << "[Crawler] Database URL claim failed.\n";

            return false;
        }

        bool dispatched_any = false;

        for (auto& item : claimed)
        {
            if (stop_requested.load(std::memory_order_relaxed))
                break;

            if (item.url.empty())
                continue;

            // a url still waiting for its database write is never sent twice
            auto [it, inserted] = in_flight.emplace(item.url, item.host_id);

            if (!inserted)
                continue;

            bool submitted = false;

            // Try workers in round-robin order.
            for (std::size_t attempt = 0;
                 attempt < workers.size();
                 ++attempt)
            {
                const std::size_t index =
                    (next_worker + attempt) % workers.size();

                auto& worker = workers[index];

                if (!worker->hasCapacity())
                    continue;

                if (worker->submit(item.url))
                {
                    submitted = true;

                    next_worker = (index + 1) % workers.size();

                    break;
                }
            }

            if (!submitted)
            {
                // No worker accepted the URL. Its lease runs out and it comes back.
                in_flight.erase(it);
                continue;
            }

            ++outstanding;
            ++host_in_flight[item.host_id];

            dispatched_any = true;
        }

        return dispatched_any;
    }

    // --------------------------------------------------------
    // Statistics
    // --------------------------------------------------------

        void reportStats(bool force = false)
    {
        const auto now = clock::now();

        const std::uint64_t successful =
            stats.successful_downloads.load(std::memory_order_relaxed);

        const std::uint64_t successes_since_report =
            successful - last_reported_successes;

        const auto elapsed_since_report =
            std::chrono::duration_cast<std::chrono::seconds>(
                now - last_stats_report
            );

        const bool page_threshold_reached =
            config.stats_every_pages > 0 &&
            successes_since_report >= config.stats_every_pages;

        const bool time_threshold_reached =
            config.stats_interval.count() > 0 &&
            elapsed_since_report >= config.stats_interval;

        if (!force &&
            !page_threshold_reached &&
            !time_threshold_reached)
        {
            return;
        }

        // Which trigger fired.
        const char* trigger =
            force                  ? "final" :
            page_threshold_reached ? "1000 pages" :
                                     "60 s";

        // Same metric as your version: cumulative successes / minutes since start.
        const double total_seconds =
            std::chrono::duration<double>(now - stats.start_time).count();

        const double mins = std::max(total_seconds, 1e-9) / 60.0;
        const double pages_per_min = successful / mins;

        const std::uint64_t parse_calls =
            stats.parse_calls.load(std::memory_order_relaxed);

        const double parse_seconds =
            stats.parse_nanoseconds.load(std::memory_order_relaxed) / 1e9;

        const double ms_per_page =
            parse_calls ? parse_seconds * 1000.0 / parse_calls : 0.0;

        std::ostringstream line;
        line << std::fixed << std::setprecision(1)
             << "[stats: " << trigger << "] "
             << pages_per_min << " pages/min (" << successful << " pages) "
             << "parse=" << parse_seconds << "s of " << total_seconds << "s, "
             << std::setprecision(2) << ms_per_page << " ms/page "
             << "fail: timeout " << stats.fail_timeout.load(std::memory_order_relaxed)
             << " http "         << stats.fail_http.load(std::memory_order_relaxed)
             << " other "        << stats.fail_other.load(std::memory_order_relaxed)
             << '\n';

        std::cout << line.str();
                {
            std::lock_guard<std::mutex> lock(stats.detail_mutex);
            for (const auto& [code, n] : stats.fail_codes)
                std::cout << "  code " << code << " "
                          << curl_easy_strerror(static_cast<CURLcode>(code))
                          << ": " << n << '\n';
            for (const auto& [st, n] : stats.http_status)
                std::cout << "  http " << st << ": " << n << '\n';
            for (const auto& [h, n] : stats.http_host)
                if (n > 50)
                    std::cout << "  host " << h << ": " << n << '\n';
        }

        last_reported_successes = successful;
        last_stats_report = now;
    }


    // --------------------------------------------------------
    // Main manager loop
    // --------------------------------------------------------

    void run()
    {
        if (!validConfig())
        {
            std::cerr
                << "[Crawler] Invalid crawler configuration.\n";

            return;
        }
                if (config.seed_on_start && !seedDatabase(db, config.seed_urls))
            return;

        const CURLcode curl_result =
            curl_global_init(CURL_GLOBAL_DEFAULT);

        if (curl_result != CURLE_OK)
        {
            std::cerr
                << "[Crawler] curl_global_init failed: "
                << curl_easy_strerror(curl_result)
                << '\n';

            return;
        }

        curl_initialized = true;

        stats.start_time = clock::now();

        last_stats_report = clock::now();

        last_reported_successes = 0;

        if (!startWorkers())
        {
            stopWorkers();

            curl_global_cleanup();
            curl_initialized = false;

            return;
        }

        std::cout
            << "[Crawler] Started with "
            << config.worker_count
            << " worker(s), "
            << config.max_concurrent_downloads_per_worker
            << " download slot(s) per worker."
            << '\n';

        bool database_retry_needed = false;

        while (true)
        {
            // 1. Collect completed worker results.
            collectResults();

            // 2. Flush a full or sufficiently old batch.
            if (shouldFlushBatch())
            {
                if (!flushBatch())
                    database_retry_needed = true;
                else
                    database_retry_needed = false;
            }

            // 3. Stop accepting new work after stop() is called.
            const bool stopping =
                stop_requested.load(std::memory_order_relaxed);

	    bool dispatched = false;

            if (!stopping && !database_retry_needed)
            {
                dispatched = dispatchUrls();
            }

            // 4. During shutdown, let accepted work finish.
            //    Workers remain active until all their accepted
            //    tasks have produced results and those results
            //    have been collected by the manager.
            if (stopping && allWorkersIdle())
            {
                if (!pending_pages.empty())
                {
                    if (!flushBatch())
                    {
                        std::this_thread::sleep_for(
                            std::chrono::seconds(1)
                        );

                        continue;
                    }
                }

                break;
            }

            // 5. Report statistics.
            reportStats();

	     // 6. Avoid busy-waiting when nothing could be dispatched.
            //    After a successful dispatch loop again right away: a host gives
            //    only one URL per claim, so this is what keeps the downloads coming.
            if (!dispatched)
            {
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(50)
                );
            }

            // If a DB write failed, retry it after a short delay.
            if (database_retry_needed)
            {
                std::this_thread::sleep_for(
                    std::chrono::seconds(1)
                );

                if (flushBatch())
                    database_retry_needed = false;
            }
        }

        // Final statistics report.
        reportStats(true);

        // No work remains, so workers can now be stopped and joined.
        stopWorkers();

        if (curl_initialized)
        {
            curl_global_cleanup();
            curl_initialized = false;
        }

        std::cout
            << "[Crawler] Shutdown complete.\n";
    }

    // --------------------------------------------------------
    // Public implementation methods
    // --------------------------------------------------------

    void crawl()
    {
        bool expected = false;

        if (!crawl_started.compare_exchange_strong(
                expected,
                true,
                std::memory_order_relaxed
            ))
        {
            std::cerr
                << "[Crawler] crawl() can only be called once.\n";

            return;
        }

        run();
    }

    void stop() noexcept
    {
        stop_requested.store(
            true,
            std::memory_order_relaxed
        );
    }
};


// ============================================================
// crawler public interface
// ============================================================

crawler::crawler(
    database& db,
    crawler_config config
)
    : impl_(
          std::make_unique<implementation>(
              db,
              std::move(config)
          )
      )
{
}


crawler::~crawler()
{
    stop();
}


void crawler::crawl()
{
    impl_->crawl();
}


void crawler::stop() noexcept
{
    if (impl_)
        impl_->stop();
}


const crawler_stats& crawler::getStats() const noexcept
{
    return impl_->stats;
}
