#include "crawler.hpp"
#include "database.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

int main()
{
    // Resolve paths independently of the working directory.
    const std::filesystem::path project_dir = CROW_SOURCE_DIR;
    const std::filesystem::path build_dir = CROW_BUILD_DIR;

    const std::filesystem::path db_path =
        project_dir / "db" / "search_engine.db";

    const std::filesystem::path schema_path =
        build_dir / "db" / "schema.sql";

    // Open the project-level database using the build-level schema.
    database db(db_path.string(), schema_path.string());

    // Original crawler seed URLs.
    const std::vector<std::string> seed_urls =
    {
        "https://www.imdb.com/list/ls006131498",

        "https://www.discovermagazine.com/planet-earth/20-of-the-most-adorable-animals-to-help-make-anyones-day",

        "https://www.nick.com/shows/dora-the-explorer",

        "https://www.commonsensemedia.org/tv-reviews/dora-the-explorer",

        "https://www.imdb.com/title/tt7547410/",

        "https://www.rottentomatoes.com/browse/movies_at_home/genres:kids_and_family",

        "https://www.netflix.com/browse/genre/783",

        "https://www.directv.com/insider/top-cartoons-for-kids/",

        "https://www.disneyplus.com/browse/kids",

        "https://www.vudu.com/content/movies/kids-family",

        "https://www.youtube.com/@NickJr",

        "https://github.com/LoayAhmed304/search-engine",

        "https://github.com",

        "https://medium.com",

        "https://www.bbc.com/news",

        "https://www.theverge.com",

        "https://leetcode.com/problemset",

        "https://www.reddit.com/r/learnprogramming"
    };

    // Insert seeds without resetting existing URLs.
    if (!db.addSeedUrls(seed_urls))
    {
        std::cerr << "Failed to insert crawler seed URLs.\n";
        return 1;
    }

    std::cout << "Database: " << db_path << '\n';
    std::cout << "Schema:   " << schema_path << '\n';
    std::cout << "Seeds inserted/verified: " << seed_urls.size() << '\n';

    // Crawler configuration.
    crawler_config config;

    config.worker_count = 1;
    config.max_concurrent_downloads_per_worker = 300;
    config.database_batch_size = 500;
    config.stats_every_pages = 1000;
    config.stats_interval = std::chrono::seconds(60);

    crawler engine(db, config);

    std::cout << "\nStarting crawler...\n";
    std::cout << "Workers: " << config.worker_count << '\n';
    std::cout << "Concurrent downloads per worker: "
              << config.max_concurrent_downloads_per_worker << '\n';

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

    return 0;
}
