#include "engine.hpp"

#include <cstdlib>
#include <exception>
#include <iostream>
#include <string>
#include <algorithm>
#ifndef _WIN32
#include <sys/resource.h>
#endif

// the crawler opens many sockets at once and SQLite needs spare descriptors too,
// the default limit (often 1024) is too low. a process may raise its own soft limit
// up to the hard limit without root
static void raiseFileDescriptorLimit()
{
#ifndef _WIN32
    rlimit limit{};

    if (getrlimit(RLIMIT_NOFILE, &limit) != 0)
        return;

    // biggest first: macOS refuses anything above 10240
    for (const rlim_t wanted : {rlim_t(65536), rlim_t(10240), rlim_t(4096)})
    {
        const rlim_t target = std::min(wanted, limit.rlim_max);

        if (target <= limit.rlim_cur)
            return;   // already high enough

        rlimit next = limit;
        next.rlim_cur = target;

        if (setrlimit(RLIMIT_NOFILE, &next) == 0)
            return;
    }
#endif
}

int main()
{
	    raiseFileDescriptorLimit();
    try
    {
        {
            engine eng;   // opens the DB, applies the schema, starts the cache refresh thread

            std::cout << "Database: " << eng.databasePath() << '\n'
                      << "Schema:   " << eng.schemaPath()   << '\n';

            eng.startBackgroundWorkers();   // indexer + PageRanker
            eng.startCrawler();             // uses the same default config your old main had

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
