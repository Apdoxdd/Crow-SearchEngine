#pragma once

#include "crawler_types.hpp"   // brings database.hpp and defaultDbPath and defaultSchemaPath
#include "crawler.hpp"
#include "Normalizer.hpp"
#include "ranker.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>


// one search hit as plain data so any frontend can print it or turn it into json
struct search_result
{
    std::string url;
    std::string title;
    double score = 0.0;
};

// where the crawler is in its life
enum class crawler_state
{
    stopped,    // nothing is running
    running,    // downloading and saving pages
    stopping    // asked to stop and still finishing its downloads
};

class engine
{
public:

	//throw if no db
    explicit engine(
        std::string dbPath = defaultDbPath(),
        std::string schemaPath = defaultSchemaPath()
    );

    // stops the refresh thread and the crawler
    // blocks until the in flight downloads finish so it can take a while
    ~engine();

    // starts the indexer and the page ranker threads
    // they run until the process exits and calling it again does nothing
    void startBackgroundWorkers();

    // starts a new crawler and returns true
    // returns false if one is already running or still stopping
    bool startCrawler();
    bool startCrawler(const crawler_config& config);

    // asks the crawler to stop and returns right away
    // returns false if it was not running
    bool stopCrawler();

    crawler_state crawlerState() const noexcept { return crawlerState_; }
    bool isCrawlerRunning() const noexcept { return crawlerState_ == crawler_state::running; }

    // reloads the document list from the database
    // returns false and keeps the old cache if the load fails
    bool refreshCache();

    // how many documents are in the cache right now
    std::size_t cachedDocumentCount() const;

    // runs a query and returns the best topK results
    // an empty vector means no results or a failed query
    std::vector<search_result> search(const std::string& query, int topK = 20);

    const std::string& databasePath() const noexcept { return dbPath_; }
    const std::string& schemaPath() const noexcept { return schemaPath_; }

private:
    // everything the query side knows about the indexed pages at one moment
    // doc_id is the position in docs and idToDoc maps pages.id to that position
    struct snapshot
    {
        std::vector<DocumentMeta> docs;
        std::unordered_map<std::int64_t, unsigned int> idToDoc;
    };

    // a search takes its own handle on the cache so a refresh cannot pull it away
    std::shared_ptr<const snapshot> currentSnapshot() const;

    // the body of the refresh thread
    void refreshLoop(std::stop_token stop);

    // joins and deletes a crawler that already finished
    // the caller must hold crawlerMutex_
    void reapCrawlerLocked();

    // members are built top to bottom so the order below matters
    // the paths come first because the connections need them
    std::string dbPath_;
    std::string schemaPath_;

    // opened first so the file and the schema exist before the read only connections
    // the crawler uses it and nobody else does
    std::unique_ptr<database> crawlerDb_;

    // the query connection and the normalizer are not safe for two threads at once
    database queryDb_;
    Normalizer normalizer_;
    std::mutex queryMutex_;

    // a second read only connection used only to reload the cache
    // so a reload never makes a search wait
    database refreshDb_;
    std::mutex refreshMutex_;

    // guards only the pointer swap so it is never held for long
    mutable std::mutex cacheMutex_;
    std::shared_ptr<const snapshot> cache_;
    std::chrono::steady_clock::time_point lastRefresh_{};

    // the crawler and its thread are only touched while holding crawlerMutex_
    std::mutex crawlerMutex_;
    std::unique_ptr<crawler> crawler_;
    std::thread crawlerThread_;
    std::atomic<crawler_state> crawlerState_{crawler_state::stopped};

    // makes sure the indexer and the page ranker start only once
    std::once_flag workersOnce_;

    // declared last so it is destroyed first
    // it uses the cache and refreshDb_ so they must still exist when it is joined
    std::jthread refreshThread_;
};
