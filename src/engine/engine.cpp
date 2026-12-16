#include "engine.hpp"
#include "indexer.hpp"
#include "pageranker.hpp"

#include <condition_variable>
#include <exception>
#include <iostream>
#include <utility>

namespace
{
    // how often the refresh thread reloads the document list
    constexpr auto CACHE_REFRESH_INTERVAL = std::chrono::seconds(30);

    // how often PageRank is recomputed over the whole link graph
    constexpr auto PAGERANK_INTERVAL = std::chrono::seconds(180);

    // the same settings main.cpp used for the crawler
    crawler_config makeDefaultCrawlerConfig()
    {
        crawler_config config;
        config.worker_count = 2;
        config.max_concurrent_downloads_per_worker = 200;
        config.database_batch_size = 500;
        config.stats_every_pages = 1000;
        config.stats_interval = std::chrono::seconds(60);
        config.host_delay_ms = 1000;
        config.max_in_flight_per_host = 2;
        return config;
    }
}

engine::engine(std::string dbPath, std::string schemaPath)
    : dbPath_(std::move(dbPath)),
      schemaPath_(std::move(schemaPath)),
      // read write connection first so it creates the file and applies the schema
      crawlerDb_(std::make_unique<database>(dbPath_, schemaPath_)),
      // read only connections after it because they cannot create anything
      queryDb_(dbPath_, schemaPath_, db_mode::read_only),
      refreshDb_(dbPath_, schemaPath_, db_mode::read_only)
{
    // the first load so a search right after construction already works
    refreshCache();

    // last thing in the constructor so nothing can throw after the thread exists
    refreshThread_ = std::jthread([this](std::stop_token stop)
    {
        refreshLoop(stop);
    });
}

engine::~engine()
{
    // ask the refresh thread to stop first and it is joined when the member is destroyed
    refreshThread_.request_stop();

    // only sets a flag so it returns right away
    stopCrawler();

    // the thread has to be joined before the crawler and its database go away
    std::lock_guard<std::mutex> lock(crawlerMutex_);

    if (crawlerThread_.joinable())
        crawlerThread_.join();

    crawler_.reset();
}

////////////////////////////////// BACKGROUND WORKERS ////////////////////////////////////

void engine::startBackgroundWorkers()
{
    std::call_once(workersOnce_, [this]()
    {
        // each thread builds its own object so its connection belongs to that thread only
        // they only copy the paths so they never touch the engine
        std::thread([db = dbPath_, schema = schemaPath_]()
        {
            try
            {
                indexer idx(db, schema);
                idx.index();   // loops forever and sleeps when idle
            }
            catch (const std::exception& e)
            {
                std::cerr << "[Engine] Indexer thread failed: " << e.what() << '\n';
            }
        }).detach();

        std::thread([db = dbPath_, schema = schemaPath_]()
        {
            try
            {
                pageRanker ranker(db, schema);
                ranker.run(PAGERANK_INTERVAL);   // loops forever
            }
            catch (const std::exception& e)
            {
                std::cerr << "[Engine] PageRanker thread failed: " << e.what() << '\n';
            }
        }).detach();
    });
}

////////////////////////////////// CRAWLER ////////////////////////////////////

void engine::reapCrawlerLocked()
{
    // only a crawler that already finished can be cleaned up
    // the thread sets stopped as its very last step so this join is almost instant
    if (crawlerThread_.joinable() && crawlerState_ == crawler_state::stopped)
    {
        crawlerThread_.join();
        crawler_.reset();
    }
}

bool engine::startCrawler()
{
    return startCrawler(makeDefaultCrawlerConfig());
}

bool engine::startCrawler(const crawler_config& config)
{
    std::lock_guard<std::mutex> lock(crawlerMutex_);

    // clean up the last crawler if it finished
    reapCrawlerLocked();

    // a running or still stopping crawler cannot be started again
    if (crawlerState_ != crawler_state::stopped)
        return false;

    crawler_ = std::make_unique<crawler>(*crawlerDb_, config);
    crawlerState_ = crawler_state::running;

    // the thread gets the raw pointer because crawler_ is only reset after the join
    crawler* raw = crawler_.get();

    crawlerThread_ = std::thread([this, raw]()
    {
        try
        {
            raw->crawl();   // blocks until stop is called
        }
        catch (const std::exception& e)
        {
            std::cerr << "[Engine] Crawler thread failed: " << e.what() << '\n';
        }

        // the very last step so the next start or the destructor can clean up
        crawlerState_ = crawler_state::stopped;
    });

    return true;
}

bool engine::stopCrawler()
{
    std::lock_guard<std::mutex> lock(crawlerMutex_);

    // only a running crawler can be asked to stop
    // compare exchange so a crawler that just finished on its own is not overwritten
    crawler_state expected = crawler_state::running;

    if (!crawlerState_.compare_exchange_strong(expected, crawler_state::stopping))
        return false;

    // only sets a flag so this returns right away
    // the thread finishes the in flight downloads and flushes the last batch by itself
    crawler_->stop();

    return true;
}

////////////////////////////////// CACHE ////////////////////////////////////

std::shared_ptr<const engine::snapshot> engine::currentSnapshot() const
{
    std::lock_guard<std::mutex> lock(cacheMutex_);
    return cache_;
}

std::size_t engine::cachedDocumentCount() const
{
    std::lock_guard<std::mutex> lock(cacheMutex_);
    return cache_ ? cache_->docs.size() : 0;
}

bool engine::refreshCache()
{
    // build the new data on the side so a failed load keeps the old cache
    auto fresh = std::make_shared<snapshot>();

    {
        // refreshDb_ is used only here so searches never wait for this
        // it also means two refreshes at the same time run one after the other
        std::lock_guard<std::mutex> lock(refreshMutex_);

        if (!refreshDb_.getDocumentMeta(fresh->docs, fresh->idToDoc))
            return false;
    }

    // swap the pointer last and keep the lock short
    std::lock_guard<std::mutex> lock(cacheMutex_);
    cache_ = std::move(fresh);
    lastRefresh_ = std::chrono::steady_clock::now();

    return true;
}

void engine::refreshLoop(std::stop_token stop)
{
    // nobody else uses these two, they only exist so the wait below can be interrupted
    std::mutex sleepMutex;
    std::condition_variable_any sleepCv;
    std::unique_lock<std::mutex> lock(sleepMutex);

    while (!stop.stop_requested())
    {
        // sleeps for the interval but wakes up right away when stop is requested
        sleepCv.wait_for(lock, stop, CACHE_REFRESH_INTERVAL, []() { return false; });

        if (stop.stop_requested())
            break;

        refreshCache();
    }
}

////////////////////////////////// SEARCH ////////////////////////////////////

std::vector<search_result> engine::search(const std::string& query, int topK)
{
    std::vector<search_result> results;

    // searches never refresh the cache any more, the refresh thread does that
    const std::shared_ptr<const snapshot> snap = currentSnapshot();

    if (!snap || snap->docs.empty())
        return results;

    // normalize edits the string it is given so it gets a copy
    std::string text = query;

    std::vector<PostingList> matchedLists;

    {
        // one connection and one stemmer so one search at a time in this part
        std::lock_guard<std::mutex> lock(queryMutex_);

        const std::vector<token> queryTokens = normalizer_.normalize(text);

        std::vector<std::string> terms;
        terms.reserve(queryTokens.size());

        for (const token& t : queryTokens)
            terms.push_back(t.word);

        if (!queryDb_.getPostingLists(terms, snap->idToDoc, matchedLists))
        {
            std::cerr << "[Engine] Query failed\n";
            return results;
        }
    }

    // ranking only reads memory so it runs outside the lock
    Ranker ranker(matchedLists, snap->docs);
    const std::vector<ScoredDoc> ranked = ranker.rankTopK(topK);

    results.reserve(ranked.size());

    for (const ScoredDoc& hit : ranked)
    {
        const DocumentMeta& doc = snap->docs[hit.doc_id];
        results.push_back({doc.url, doc.title, hit.score});
    }

    return results;
}
