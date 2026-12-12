#include "crawler/crawler.hpp"
#include "database.hpp"
#include "indexer/indexer.hpp"
#include "indexer/Normalizer.hpp"
#include "ranker/pageranker.hpp"
#include "ranker/ranker.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include "webview/webview.h"
namespace
{
    // how often PageRank is recomputed over the whole link graph
    constexpr auto PAGERANK_INTERVAL = std::chrono::seconds(180);

    // how often the query engine reloads the document metadata, so pages the
    // indexer finished in the background become searchable
    constexpr auto META_REFRESH_INTERVAL = std::chrono::seconds(30);

    constexpr int TOP_K = 20;
}



int main()
{
    using clock = std::chrono::steady_clock;

    const std::string db_path = defaultDbPath();
    const std::string schema_path = defaultSchemaPath();

    std::cout << "Database: " << db_path << '\n';
    std::cout << "Schema:   " << schema_path << '\n';
        // TEMP: webview smoke test. Remove once you see the window.
    try
    {
        webview::webview w(false, nullptr);   // false = no devtools

        w.set_title("Crow webview test");
        w.set_size(520, 320, WEBVIEW_HINT_NONE);

        // JS can call hello(), which runs this C++ lambda and returns JSON
        w.bind("hello", [](const std::string&) -> std::string
        {
            return "\"hi from C++\"";
        });

        w.set_html(R"(
            <body style="font-family:sans-serif;padding:2rem">
              <h1>webview works</h1>
              <p id="out">waiting for C++...</p>
              <script>
                hello().then(r => document.getElementById('out').textContent = r);
              </script>
            </body>)");

//        w.run();      // blocks until you close the window
    }
    catch (const std::exception& e)
    {
        std::cerr << "webview failed: " << e.what() << '\n';
        return 1;
    }

    // ------------------------------------------------------------
    // Crawler (background thread)
    // ------------------------------------------------------------
    // Opened FIRST in the main thread: this creates the database file and
    // applies the schema before any other connection exists. After this it is
    // used only by the crawler thread, never by two threads at once.
    auto crawlerDb = std::make_unique<database>(db_path, schema_path);

    crawler_config config;
    config.worker_count = 2;
    config.max_concurrent_downloads_per_worker = 200;
    config.database_batch_size = 500;
    config.stats_every_pages = 1000;
    config.stats_interval = std::chrono::seconds(60);

    auto engine = std::make_unique<crawler>(*crawlerDb, config);

    std::thread crawlerThread([&engine]()
    {
        try
        {
            engine->crawl();
        }
        catch (const std::exception& e)
        {
            std::cerr << "[Main] Crawler thread failed: " << e.what() << '\n';
        }
    });

    // ------------------------------------------------------------
    // Indexer (background thread)
    // ------------------------------------------------------------
    // Everything is created INSIDE the thread, so its database connection
    // belongs to that thread only.
    std::thread indexerThread([db_path, schema_path]()
    {
        try
        {
            indexer idx(db_path, schema_path);
            idx.index();   // loops forever: indexes batches, sleeps when idle
        }
        catch (const std::exception& e)
        {
            std::cerr << "[Main] Indexer thread failed: " << e.what() << '\n';
        }
    });
    indexerThread.detach();   // index() has no stop flag, see notes

    // ------------------------------------------------------------
    // PageRanker (background thread)
    // ------------------------------------------------------------
    std::thread pageRankThread([db_path, schema_path]()
    {
        try
        {
            pageRanker ranker(db_path, schema_path);
            ranker.run(PAGERANK_INTERVAL);   // loops forever
        }
        catch (const std::exception& e)
        {
            std::cerr << "[Main] PageRanker thread failed: " << e.what() << '\n';
        }
    });
    pageRankThread.detach();   // run() has no stop flag, see notes

    // ------------------------------------------------------------
    // Query engine (main thread)
    // ------------------------------------------------------------
    // Own read-only connection, opened after the file and schema exist.
    database queryDb(db_path, schema_path, db_mode::read_only);
    Normalizer normalizer;

    std::vector<DocumentMeta> documentMeta;
    std::unordered_map<std::int64_t, unsigned int> idToDoc;
    clock::time_point lastMetaLoad{};   // epoch, so the first query always loads

    // Reloads into temporaries first, so a failed load keeps the old data.
    auto refreshMeta = [&]() -> bool
    {
        std::vector<DocumentMeta> docs;
        std::unordered_map<std::int64_t, unsigned int> map;

        if (!queryDb.getDocumentMeta(docs, map))
            return false;

        documentMeta = std::move(docs);
        idToDoc = std::move(map);
        lastMetaLoad = clock::now();
        return true;
    };

    refreshMeta();

    std::cout << "\nCrawler, indexer and PageRanker are running in the background.\n"
              << "Type a query and press ENTER.\n"
              << "Commands:  :refresh  reload the index now,  exit  quit\n\n";

    std::string line;

    while (true)
    {
        std::cout << "Enter your query: " << std::flush;

        if (!std::getline(std::cin, line))
            break;   // stdin closed

        if (line == "exit" || line == "quit")
            break;

        if (line == ":refresh")
        {
            if (refreshMeta())
                std::cout << "Loaded " << documentMeta.size() << " documents.\n";
            else
                std::cout << "Refresh failed.\n";
            continue;
        }

        if (line.empty())
            continue;

        // pick up pages the indexer finished since the last load
        if (clock::now() - lastMetaLoad >= META_REFRESH_INTERVAL)
            refreshMeta();

        if (documentMeta.empty())
        {
            std::cout << "Nothing is indexed yet, try again in a moment.\n";
            continue;
        }

        const std::vector<token> queryTokens = normalizer.normalize(line);

        std::vector<std::string> terms;
        terms.reserve(queryTokens.size());
        for (const token& t : queryTokens)
            terms.push_back(t.word);

        std::vector<PostingList> matchedLists;
        if (!queryDb.getPostingLists(terms, idToDoc, matchedLists))
        {
            std::cout << "Query failed.\n";
            continue;
        }

        Ranker ranker(matchedLists, documentMeta);
        const std::vector<ScoredDoc> ranked = ranker.rankTopK(TOP_K);

        if (ranked.empty())
        {
            std::cout << "No results.\n";
            continue;
        }

        for (std::size_t i = 0; i < ranked.size(); ++i)
        {
            const DocumentMeta& doc = documentMeta[ranked[i].doc_id];

            std::cout << "Rank " << i + 1 << ": " << doc.url
                      << "  (score " << ranked[i].score << ")\n";
        }
    }

    // ------------------------------------------------------------
    // Shutdown
    // ------------------------------------------------------------
    std::cout << "\nStopping crawler (waiting for in-flight downloads)...\n"
              << std::flush;

    engine->stop();
    crawlerThread.join();   // flushes pending results to the database

    engine.reset();
    crawlerDb.reset();      // closes the crawler's connection cleanly

    std::cout << "Shutting down.\n" << std::flush;

    // The indexer and PageRanker threads have no stop flag and are still
    // running. Returning from main would destroy globals (stopwords, ...)
    // underneath them, so the process exits immediately instead. SQLite
    // transactions are atomic and WAL recovers on the next open, so no data
    // is corrupted.
    std::_Exit(0);
}
