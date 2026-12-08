#pragma once

#include "crawler_types.hpp"

#include <memory>
#include <string>

class crawler_worker
{
public:
    // Creates a worker using the supplied crawler configuration
    // and shared statistics object.
    crawler_worker(
        const crawler_config& config,
        crawler_stats& stats
    );

    ~crawler_worker();

    // Workers cannot be copied or moved.
    crawler_worker(const crawler_worker&) = delete;
    crawler_worker& operator=(const crawler_worker&) = delete;

    crawler_worker(crawler_worker&&) = delete;
    crawler_worker& operator=(crawler_worker&&) = delete;

    // Starts the worker thread.
    bool start();

    // Submits a URL for downloading.
    // Returns false if the worker is not accepting work
    // or has reached its capacity.
    bool submit(std::string url);

    // Retrieves a completed crawl result.
    // Returns false if no result is currently available.
    bool tryPopResult(crawl_result& result);

    // Returns whether the worker can accept another URL.
    bool hasCapacity() const noexcept;

    // Returns true when the worker has no outstanding tasks
    // or results waiting to be collected.
    bool isIdle() const noexcept;

    // Stops accepting new URLs, finishes accepted work,
    // and joins the worker thread.
    void stop();

private:
    struct implementation;

    std::unique_ptr<implementation> impl_;
};
