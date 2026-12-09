#include "crawler/crawler.hpp"
#include "database.hpp"
#include "indexer/Normalizer.hpp"
#include "ranker/ranker.hpp"

#include <vector>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>

int main()
{
    // Default database and schema locations (db/search_engine.db).
    const std::string db_path = defaultDbPath();
    const std::string schema_path = defaultSchemaPath();

    database db(db_path, schema_path);

    std::cout << "Database: " << db_path << '\n';
    std::cout << "Schema:   " << schema_path << '\n';

    // Crawler configuration.
    crawler_config config;

    config.worker_count = 1;
    config.max_concurrent_downloads_per_worker = 300;
    config.database_batch_size = 500;
    config.stats_every_pages = 1000;
    config.stats_interval = std::chrono::seconds(60);

    // Seeding happens inside crawl() using config.seed_urls
    // (defaults to defaultSeedUrls()). To customize:
    //   config.seed_urls = {"https://example.com/"};
    //   config.seed_on_start = false;

    crawler engine(db, config);

    std::cout << "\nStarting crawler...\n";
    std::cout << "Workers: " << config.worker_count << '\n';
    std::cout << "Concurrent downloads per worker: "
              << config.max_concurrent_downloads_per_worker << '\n';
    std::cout << "Seed URLs: " << config.seed_urls.size() << '\n';

    std::cout << "\nPress ENTER to stop the crawler gracefully.\n";

    std::thread crawler_thread([&engine]()
    {
        engine.crawl();
    });

    std::cin.get();

    std::cout << "\nStopping crawler...\n";

    engine.stop();
    crawler_thread.join();

    std::cout << "Crawler stopped.\n";

    std::string query;
    Normalizer normalizer;

    std::vector<DocumentMeta> documentMeta; // Sameh::Populate this with ALL documents metadata (not efficent I know but for now)
    
    while(true)
    {    
        std::cout << "Enter your query: ";
        std::getline(std::cin, query);

        std::vector<token> queryTokens = normalizer.normalize(query);

        std::vector<PostingList> matchedLists; // Sameh::Populate this with the posting lists for the query tokens only
        
        Ranker ranker(matchedLists, documentMeta);
        std::vector<ScoredDoc> rankedDocs = ranker.rankTopK(20);
        
        for (int i=0; i<rankedDocs.size(); i++)
        {
            std::cout << "Rank " << i+1 << ": " << rankedDocs[i].doc_id << " | url: " << ranker.documentMeta_[rankedDocs[i].doc_id].url << std::endl;
        }
    }

}
