#include "engine.hpp"
#include "webview_app.hpp"

#include <cstdlib>
#include <cstring>
#include <exception>
#include <iostream>
#include <string>


// The old terminal interface, kept for debugging:  ./crow --cli
static void runCli(engine& eng)
{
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

        if (line.empty())
            continue;

        if (line == ":refresh")
        {
            if (eng.refreshCache())
                std::cout << "Loaded " << eng.cachedDocumentCount() << " documents.\n";
            else
                std::cout << "Refresh failed.\n";
            continue;
        }

        if (eng.cachedDocumentCount() == 0)
        {
            std::cout << "Nothing is indexed yet, try again in a moment.\n";
            continue;
        }

        const auto results = eng.search(line, 20);

        if (results.empty())
        {
            std::cout << "No results.\n";
            continue;
        }

        for (std::size_t i = 0; i < results.size(); ++i)
            std::cout << "Rank " << i + 1 << ": " << results[i].url
                      << "  (score " << results[i].score << ")\n";
    }
}


int main(int argc, char** argv)
{
    const bool cliMode = argc > 1 && std::strcmp(argv[1], "--cli") == 0;

    try
    {
        {
            engine eng;   // opens the DB, applies the schema, starts the cache refresh thread

            std::cout << "Database: " << eng.databasePath() << '\n'
                      << "Schema:   " << eng.schemaPath()   << '\n';

            eng.startBackgroundWorkers();   // indexer + PageRanker
            eng.startCrawler();             // uses the same default config your old main had

            if (cliMode)
            {
                runCli(eng);
            }
            else
            {
                std::cout << "\nCrawler, indexer and PageRanker are running in the background.\n"
                          << "Opening the window (use --cli for the terminal interface).\n";

                // Must run on this (the main) thread. Blocks until the window closes.
                runWebView(eng);
            }

            std::cout << "\nStopping crawler (waiting for in-flight downloads)...\n" << std::flush;
            // ~engine stops the refresh thread and the crawler, and blocks until downloads finish
        }

        std::cout << "Shutting down.\n" << std::flush;
    }
    catch (const std::exception& e)
    {
        std::cerr << "Fatal: " << e.what() << '\n';
        return 1;
    }

    // The indexer and PageRanker threads are detached and have no stop flag.
    // Returning normally would destroy globals underneath them, so exit directly.
    std::_Exit(0);
}
