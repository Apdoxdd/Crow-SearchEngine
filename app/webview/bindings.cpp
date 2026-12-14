
#include "bindings.hpp"

#include <nlohmann/json.hpp>

#include <exception>
#include <string>

using json = nlohmann::json;

void registerBindings(webview::webview& w, engine& eng)
{
    w.bind("crowSearch", [&eng](const std::string& request) -> std::string
    {
        try
        {
            // Parse the arguments received from JavaScript.
            const json args = json::parse(request);

            if (!args.is_array() || args.empty() || !args[0].is_string())
            {
                throw std::invalid_argument("Invalid search request.");
            }

            const std::string query = args[0].get<std::string>();

            if (query.empty())
            {
                throw std::invalid_argument("Search query cannot be empty.");
            }

            // Check whether indexed documents are available.
            if (eng.cachedDocumentCount() == 0)
            {
                return json{
                    {"success", false},
                    {"error", "No indexed documents available yet."}
                }.dump();
            }

            // Execute the actual search.
            const auto results = eng.search(query, 20);

            // Prepare the response.
            json response;

            response["success"] = true;
            response["query"] = query;
            response["results"] = json::array();

            // Convert each search_result into JSON.
            for (const auto& result : results)
            {
                response["results"].push_back({
                    {"title", result.title},
                    {"url", result.url},
                    {"score", result.score}
                });
            }

            return response.dump();
        }
        catch (const std::exception& e)
        {
            return json{
                {"success", false},
                {"error", e.what()}
            }.dump();
        }
    });
}
