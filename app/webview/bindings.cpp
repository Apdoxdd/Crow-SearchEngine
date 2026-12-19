#include "bindings.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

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

    // Search history limits.
    constexpr std::size_t kMaxHistory = 200;
    constexpr std::size_t kMaxQueryLength = 500;   // bytes

    // Trending links (frontend/data/links.json) limits.
    constexpr std::size_t kMaxLinks = 200;
    constexpr std::size_t kMaxTitleLength = 200;          // bytes
    constexpr std::size_t kMaxDescriptionLength = 300;    // bytes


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


    // Cuts text to at most maxBytes without splitting a multi-byte character.
    std::string limitBytes(std::string text, std::size_t maxBytes)
    {
        if (text.size() <= maxBytes)
        {
            return text;
        }

        std::size_t cut = maxBytes;

        while (cut > 0
               && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
        {
            --cut;
        }

        text.resize(cut);

        return text;
    }


    // ---------- Search history ----------
    // Kept in a small JSON file next to the database:
    //   { "entries": [ { "query": "...", "time": 1734430000 }, ... ] }
    // Newest first. "time" is seconds since 1970.

    struct history_entry
    {
        std::string query;
        std::int64_t time = 0;
    };

    // The bindings run one at a time on the UI thread; the lock is just a safety net.
    std::mutex historyMutex;


    std::filesystem::path historyPath(engine& eng)
    {
        return std::filesystem::path(eng.databasePath()).parent_path()
             / "search_history.json";
    }


    // "  mac   os " -> "mac os": no leading, trailing or repeated spaces.
    std::string collapseSpaces(const std::string& text)
    {
        std::string result;
        bool pendingSpace = false;

        for (const char c : text)
        {
            if (std::isspace(static_cast<unsigned char>(c)))
            {
                pendingSpace = !result.empty();
                continue;
            }

            if (pendingSpace)
            {
                result += ' ';
                pendingSpace = false;
            }

            result += c;
        }

        return result;
    }


    // A search, tidied up and never longer than kMaxQueryLength bytes.
    std::string cleanQuery(const std::string& text)
    {
        return limitBytes(collapseSpaces(text), kMaxQueryLength);
    }


    // A missing or damaged file simply means "no history".
    std::vector<history_entry> loadHistory(const std::filesystem::path& path)
    {
        std::vector<history_entry> entries;

        std::ifstream file(path);

        if (!file)
        {
            return entries;
        }

        const json data = json::parse(file, nullptr, false);

        if (data.is_discarded() || !data.is_object()
            || !data.contains("entries") || !data["entries"].is_array())
        {
            return entries;
        }

        for (const auto& item : data["entries"])
        {
            if (!item.is_object()
                || !item.contains("query") || !item["query"].is_string())
            {
                continue;
            }

            history_entry entry;

            entry.query = item["query"].get<std::string>();

            if (item.contains("time") && item["time"].is_number_integer())
            {
                entry.time = item["time"].get<std::int64_t>();
            }

            entries.push_back(std::move(entry));
        }

        return entries;
    }


    // Writes to a temporary file first, then swaps it in, so a crash
    // cannot leave a half-written history behind.
    bool saveHistory(const std::filesystem::path& path,
                     const std::vector<history_entry>& entries)
    {
        json data;

        data["entries"] = json::array();

        for (const auto& entry : entries)
        {
            data["entries"].push_back({
                {"query", entry.query},
                {"time", entry.time}
            });
        }

        const std::filesystem::path temp = path.string() + ".tmp";

        {
            std::ofstream out(temp, std::ios::trunc);

            if (!out)
            {
                return false;
            }

            out << toJsonString(data);

            if (!out)
            {
                return false;
            }
        }

        std::error_code ec;
        std::filesystem::rename(temp, path, ec);

        return !ec;
    }


    json historyResponse(const std::vector<history_entry>& entries)
    {
        json response;

        response["success"] = true;
        response["entries"] = json::array();

        for (const auto& entry : entries)
        {
            response["entries"].push_back({
                {"query", entry.query},
                {"time", entry.time}
            });
        }

        return response;
    }


    // ---------- Trending links ----------
    // frontend/data/links.json, edited by hand:
    //   { "links": [ { "title": "...", "url": "https://...", "description": "..." } ] }
    // (a bare [ ... ] list also works). Only "url" is required.

    std::filesystem::path linksPath()
    {
        return std::filesystem::path(CROW_SOURCE_DIR)
             / "frontend" / "data" / "links.json";
    }


    // A text field of a link entry: tidied up, limited in length, "" if missing.
    std::string linkText(const json& item, const char* key, std::size_t maxBytes)
    {
        if (!item.contains(key) || !item[key].is_string())
        {
            return {};
        }

        return limitBytes(collapseSpaces(item[key].get<std::string>()), maxBytes);
    }


    // Reads links.json. The file is read on every call, so edits show up
    // without restarting the app.
    json readLinks(const std::filesystem::path& path)
    {
        json response;

        response["path"] = path.string();

        std::ifstream file(path);

        if (!file)
        {
            response["success"] = false;
            response["error"] = "links.json was not found.";
            return response;
        }

        json data;

        try
        {
            data = json::parse(file);
        }
        catch (const json::parse_error& e)
        {
            response["success"] = false;
            response["error"] = std::string("links.json has a mistake: ") + e.what();
            return response;
        }

        const json* list = nullptr;

        if (data.is_array())
        {
            list = &data;
        }
        else if (data.is_object() && data.contains("links") && data["links"].is_array())
        {
            list = &data["links"];
        }

        if (list == nullptr)
        {
            response["success"] = false;
            response["error"] = "links.json must contain a \"links\" list.";
            return response;
        }

        response["links"] = json::array();

        std::size_t skipped = 0;

        for (const auto& item : *list)
        {
            if (response["links"].size() >= kMaxLinks
                || !item.is_object()
                || !item.contains("url") || !item["url"].is_string())
            {
                ++skipped;
                continue;
            }

            const std::string url = collapseSpaces(item["url"].get<std::string>());

            if (!isHttpUrl(url))
            {
                ++skipped;
                continue;
            }

            response["links"].push_back({
                {"title", linkText(item, "title", kMaxTitleLength)},
                {"url", url},
                {"description", linkText(item, "description", kMaxDescriptionLength)}
            });
        }

        response["skipped"] = skipped;
        response["success"] = true;

        return response;
    }


    json failure(const std::exception& e)
    {
        return json{{"success", false}, {"error", e.what()}};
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
            return toJsonString(failure(e));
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
            return toJsonString(failure(e));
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
            return toJsonString(failure(e));
        }
    });


    // ---------- History: list ----------
    w.bind("crowHistoryList", [&eng](const std::string&) -> std::string
    {
        try
        {
            std::lock_guard<std::mutex> lock(historyMutex);

            return toJsonString(historyResponse(loadHistory(historyPath(eng))));
        }
        catch (const std::exception& e)
        {
            return toJsonString(failure(e));
        }
    });


    // ---------- History: remember a search ----------
    // Searching for something already in the list moves it to the top.
    w.bind("crowHistoryAdd", [&eng](const std::string& request) -> std::string
    {
        try
        {
            const std::string query = cleanQuery(
                firstStringArg(request, "Invalid history request.")
            );

            if (query.empty())
            {
                throw std::invalid_argument("Empty search.");
            }

            const auto now = static_cast<std::int64_t>(
                std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::system_clock::now().time_since_epoch()
                ).count()
            );

            std::lock_guard<std::mutex> lock(historyMutex);

            const auto path = historyPath(eng);
            auto entries = loadHistory(path);

            entries.erase(
                std::remove_if(entries.begin(), entries.end(),
                    [&query](const history_entry& entry)
                    {
                        return entry.query == query;
                    }),
                entries.end()
            );

            entries.insert(entries.begin(), history_entry{query, now});

            if (entries.size() > kMaxHistory)
            {
                entries.resize(kMaxHistory);
            }

            if (!saveHistory(path, entries))
            {
                throw std::runtime_error("Could not save the history.");
            }

            return toJsonString(json{{"success", true}});
        }
        catch (const std::exception& e)
        {
            return toJsonString(failure(e));
        }
    });


    // ---------- History: forget one search ----------
    w.bind("crowHistoryRemove", [&eng](const std::string& request) -> std::string
    {
        try
        {
            const std::string query =
                firstStringArg(request, "Invalid history request.");

            std::lock_guard<std::mutex> lock(historyMutex);

            const auto path = historyPath(eng);
            auto entries = loadHistory(path);

            entries.erase(
                std::remove_if(entries.begin(), entries.end(),
                    [&query](const history_entry& entry)
                    {
                        return entry.query == query;
                    }),
                entries.end()
            );

            if (!saveHistory(path, entries))
            {
                throw std::runtime_error("Could not save the history.");
            }

            return toJsonString(json{{"success", true}});
        }
        catch (const std::exception& e)
        {
            return toJsonString(failure(e));
        }
    });


    // ---------- History: forget everything ----------
    w.bind("crowHistoryClear", [&eng](const std::string&) -> std::string
    {
        try
        {
            std::lock_guard<std::mutex> lock(historyMutex);

            if (!saveHistory(historyPath(eng), {}))
            {
                throw std::runtime_error("Could not clear the history.");
            }

            return toJsonString(json{{"success", true}});
        }
        catch (const std::exception& e)
        {
            return toJsonString(failure(e));
        }
    });


    // ---------- Trending links (frontend/data/links.json) ----------
    w.bind("crowLinksList", [](const std::string&) -> std::string
    {
        try
        {
            return toJsonString(readLinks(linksPath()));
        }
        catch (const std::exception& e)
        {
            return toJsonString(failure(e));
        }
    });
}
