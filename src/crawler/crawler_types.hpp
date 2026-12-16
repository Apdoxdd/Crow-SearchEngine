#pragma once

#include "database.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>


// Default seed URLs (edit the set in crawler.cpp)
const std::set<std::string>& defaultSeedUrls();

// Default database/schema locations (same ones main.cpp used)
std::string defaultDbPath();
std::string defaultSchemaPath();

// Seeds using an already-open database
bool seedDatabase(
    database& db,
    const std::set<std::string>& urls = defaultSeedUrls()
);

// Opens a database like the database constructor does, then seeds it
// Every argument is optional: omit them to use the defaults
bool seedDatabase(
    const std::string& dbPath = defaultDbPath(),
    const std::string& schemaPath = defaultSchemaPath(),
    const std::set<std::string>& urls = defaultSeedUrls()
);

struct crawler_config
{
    // Number of independent worker threads
    std::size_t worker_count = 1;

    // Simultaneous downloads handled by EACH worker
    std::size_t max_concurrent_downloads_per_worker = 300;

    // Number of completed pages accumulated before a DB write
    std::size_t database_batch_size = 500;

    // Minimum time between two download STARTS against the same host
    // 0 = no limit
    std::int64_t host_delay_ms = 1000;

    // Most downloads running at the same time against one host (all workers together)
    std::size_t max_in_flight_per_host = 2;

    // Print statistics after this many completed downloads
    std::size_t stats_every_pages = 1000;

    // Also print statistics after this much time
    std::chrono::seconds stats_interval{60};

        // Seed the database with seed_urls when crawl() starts
    bool seed_on_start = true;
    std::set<std::string> seed_urls = defaultSeedUrls();
};

struct crawler_stats
{
    // Request statistics
    std::atomic<std::uint64_t> requests_started{0};
    std::atomic<std::uint64_t> requests_completed{0};

    std::atomic<std::uint64_t> successful_downloads{0};
    std::atomic<std::uint64_t> failed_downloads{0};

    // HTTP response statistics
    std::atomic<std::uint64_t> http_2xx{0};
    std::atomic<std::uint64_t> http_3xx{0};
    std::atomic<std::uint64_t> http_4xx{0};
    std::atomic<std::uint64_t> http_5xx{0};

    // Transfer and processing statistics
    std::atomic<std::uint64_t> bytes_downloaded{0};
    std::atomic<std::uint64_t> pages_saved{0};
    std::atomic<std::uint64_t> links_extracted{0};
        // Time spent in link extraction only (matches your parse_seconds)
    std::atomic<std::uint64_t> parse_nanoseconds{0};
    std::atomic<std::uint64_t> parse_calls{0};

    // Failure breakdown (matches your fail_timeout / fail_http / fail_other)
    std::atomic<std::uint64_t> fail_timeout{0};
    std::atomic<std::uint64_t> fail_http{0};
    std::atomic<std::uint64_t> fail_other{0};

    // Detailed failure breakdown (guarded by detail_mutex)
    std::mutex detail_mutex;
    std::map<int, std::uint64_t>         fail_codes;   // CURLcode -> count
    std::map<long, std::uint64_t>        http_status;  // non-2xx status -> count
    std::map<std::string, std::uint64_t> http_host;    // host -> non-2xx count

    // Timing
    std::chrono::steady_clock::time_point start_time;
};


struct crawl_result
{
    // Compressed HTML and its content hash
    html_url page;

    // Links extracted from that page
    page_links links;
};
