#pragma once

#include "crawler_types.hpp"

#include <memory>

class crawler
{
public:
    // Uses an existing database instance and crawler configuration.
    explicit crawler(
        database& db,
        crawler_config config = {}
    );

    ~crawler();

    // A crawler owns its resources and cannot be copied or moved.
    crawler(const crawler&) = delete;
    crawler& operator=(const crawler&) = delete;

    crawler(crawler&&) = delete;
    crawler& operator=(crawler&&) = delete;

    // Starts the crawler manager loop.
    // This function blocks until stop() is called.
    void crawl();

    // Requests a graceful shutdown.
    // Accepted downloads are allowed to finish and pending
    // results are flushed to the database.
    void stop() noexcept;

    // Provides access to the crawler's statistics.
    const crawler_stats& getStats() const noexcept;

private:
    struct implementation;

    std::unique_ptr<implementation> impl_;
};
