#include "bindings.hpp"

#include <nlohmann/json.hpp>

#include <cctype>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <system_error>

#if defined(_WIN32)
    #include <windows.h>
    #include <shellapi.h>
#else
    #include <spawn.h>
    #include <sys/types.h>
    #include <sys/wait.h>
    #include <unistd.h>

    #include <thread>

    extern char** environ;
#endif

using json = nlohmann::json;

namespace
{
    // How many results one search asks the engine for.
    // The page shows them 5 at a time, so 50 gives 10 pages.
    constexpr int kMaxResults = 50;


    bool startsWithIgnoreCase(const std::string& text, const std::string& prefix)
    {
        if (text.size() < prefix.size())
        {
            return false;
        }

        for (std::size_t i = 0; i < prefix.size(); ++i)
        {
            const auto c = static_cast<unsigned char>(text[i]);

            if (std::tolower(c) != prefix[i])
            {
                return false;
            }
        }

        return true;
    }


    // Only web links may be opened. This also makes sure the URL can
    // never start with "-" and be mistaken for an option by the opener.
    bool isHttpUrl(const std::string& url)
    {
        return startsWithIgnoreCase(url, "http://")
            || startsWithIgnoreCase(url, "https://");
    }


    // Opens the URL in the system's default browser.
    // The URL is passed as an argument, never through a shell.
    bool openInSystemBrowser(const std::string& url)
    {
#if defined(_WIN32)

        const auto result = reinterpret_cast<INT_PTR>(
            ShellExecuteA(nullptr, "open", url.c_str(),
                          nullptr, nullptr, SW_SHOWNORMAL));

        return result > 32;

#else

    #if defined(__APPLE__)
        const char* opener = "open";
    #else
        const char* opener = "xdg-open";
    #endif

        char* const argv[] = {
            const_cast<char*>(opener),
            const_cast<char*>(url.c_str()),
            nullptr
        };

        pid_t pid = 0;

        if (posix_spawnp(&pid, opener, nullptr, nullptr, argv, environ) != 0)
        {
            return false;
        }

        // Collect the finished child so it does not stay a zombie.
        std::thread([pid]()
        {
            int status = 0;
            waitpid(pid, &status, 0);
        }).detach();

        return true;

#endif
    }


    // Crawled titles can contain invalid UTF-8. The default dump() throws
    // on that, so bad bytes are replaced instead.
    std::string toJsonString(const json& value)
    {
        return value.dump(-1, ' ', false, json::error_handler_t::replace);
    }


    // Reads args[0] as a string from the JSON array JavaScript sends.
    std::string firstStringArg(const std::string& request, const char* errorMessage)
    {
        const json args = json::parse(request);

        if (!args.is_array() || args.empty() || !args[0].is_string())
        {
            throw std::invalid_argument(errorMessage);
        }

        return args[0].get<std::string>();
    }


    const char* crawlerStateName(crawler_state state)
    {
        switch (state)
        {
            case crawler_state::running:  return "running";
            case crawler_state::stopping: return "stopping";
            default:                      return "stopped";
        }
    }


    // What the Discovery window and the Disk Status window show.
    // "documents" comes from the search cache, so it can lag by up to 30 s.
    json crawlerStatus(engine& eng)
    {
        json status;

        status["state"]     = crawlerStateName(eng.crawlerState());
        status["documents"] = eng.cachedDocumentCount();

        std::error_code ec;
        const auto bytes = std::filesystem::file_size(eng.databasePath(), ec);

        status["db_bytes"] = ec ? 0 : static_cast<std::uint64_t>(bytes);

        return status;
    }
}


void registerBindings(webview::webview& w, engine& eng)
{
    // ---------- Search ----------
    w.bind("crowSearch", [&eng](const std::string& request) -> std::string
    {
        try
        {
            const std::string query =
                firstStringArg(request, "Invalid search request.");

            if (query.empty())
            {
                throw std::invalid_argument("Search query cannot be empty.");
            }

            // Check whether indexed documents are available.
            if (eng.cachedDocumentCount() == 0)
            {
                return toJsonString(json{
                    {"success", false},
                    {"error", "No indexed documents available yet."}
                });
            }

            // Execute the actual search and time only the engine.
            const auto started = std::chrono::steady_clock::now();

            const auto results = eng.search(query, kMaxResults);

            const double elapsedMs =
                std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - started
                ).count();

            // Prepare the response.
            json response;

            response["success"]    = true;
            response["query"]      = query;
            response["total"]      = results.size();
            response["limit"]      = kMaxResults;
            response["elapsed_ms"] = elapsedMs;
            response["results"]    = json::array();

            // Convert each search_result into JSON.
            for (const auto& result : results)
            {
                response["results"].push_back({
                    {"title", result.title},
                    {"url", result.url},
                    {"score", result.score}
                });
            }

            return toJsonString(response);
        }
        catch (const std::exception& e)
        {
            return toJsonString(json{
                {"success", false},
                {"error", e.what()}
            });
        }
    });


    // ---------- Open a link in the system browser ----------
    w.bind("crowOpenUrl", [](const std::string& request) -> std::string
    {
        try
        {
            const std::string url =
                firstStringArg(request, "Invalid URL request.");

            if (!isHttpUrl(url))
            {
                throw std::invalid_argument(
                    "Only http and https links can be opened."
                );
            }

            if (!openInSystemBrowser(url))
            {
                throw std::runtime_error("Could not open the system browser.");
            }

            return toJsonString(json{{"success", true}});
        }
        catch (const std::exception& e)
        {
            return toJsonString(json{
                {"success", false},
                {"error", e.what()}
            });
        }
    });


    // ---------- Crawler status ----------
    w.bind("crowCrawlerStatus", [&eng](const std::string&) -> std::string
    {
        json response = crawlerStatus(eng);

        response["success"] = true;

        return toJsonString(response);
    });


    // ---------- Crawler on / off ----------
    // JavaScript sends one boolean: true = start, false = stop.
    // Both calls return immediately; stopping finishes in the background
    // (the state is "stopping" until the in-flight downloads are done).
    w.bind("crowCrawlerSet", [&eng](const std::string& request) -> std::string
    {
        try
        {
            const json args = json::parse(request);

            if (!args.is_array() || args.empty() || !args[0].is_boolean())
            {
                throw std::invalid_argument("Invalid crawler request.");
            }

            const bool enable = args[0].get<bool>();

            if (enable)
            {
                eng.startCrawler();   // false just means "already running or stopping"
            }
            else
            {
                eng.stopCrawler();    // false just means "was not running"
            }

            // Report what the crawler is doing now. Being in the requested
            // state already counts as success; the only real failure is
            // asking to start while the last run is still stopping.
            json response = crawlerStatus(eng);

            const auto state = eng.crawlerState();

            const bool ok = enable
                ? state == crawler_state::running
                : state != crawler_state::running;

            response["success"] = ok;

            if (!ok)
            {
                response["error"] = "Still stopping. Try again in a moment.";
            }

            return toJsonString(response);
        }
        catch (const std::exception& e)
        {
            return toJsonString(json{
                {"success", false},
                {"error", e.what()}
            });
        }
    });
}
