#include "database.hpp"
#include "pageranker.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

const std::filesystem::path PAGERANK_DB_PATH {
    "tests/db/temp/pageranker_tests.db"
};

const std::filesystem::path SCHEMA_PATH {
    "db/schema.sql"
};

/////////////////////// TEST HELPERS ///////////////////////////////

struct test_case
{
    std::string name;
    std::function<bool()> run;
};

void removeDbFiles(const std::filesystem::path& path)
{
    std::error_code ec;

    std::filesystem::remove(path, ec);
    std::filesystem::remove(path.string() + "-wal", ec);
    std::filesystem::remove(path.string() + "-shm", ec);
}

// Reads the first column of the first row as an integer.
std::int64_t scalar(const std::string& sql)
{
    SQLite::Database inspect(
        PAGERANK_DB_PATH.string(),
        SQLite::OPEN_READONLY
    );

    SQLite::Statement query(inspect, sql);

    if (!query.executeStep())
        return -1;

    return query.getColumn(0).getInt64();
}

// Reads the first column of the first row as a double.
double realScalar(const std::string& sql)
{
    SQLite::Database inspect(
        PAGERANK_DB_PATH.string(),
        SQLite::OPEN_READONLY
    );

    SQLite::Statement query(inspect, sql);

    if (!query.executeStep())
        return std::numeric_limits<double>::quiet_NaN();

    return query.getColumn(0).getDouble();
}

// Returns the frontier ID associated with a URL.
// Returns -1 if it does not exist.
std::int64_t getFrontierId(const std::string& url)
{
    SQLite::Database inspect(
        PAGERANK_DB_PATH.string(),
        SQLite::OPEN_READONLY
    );

    SQLite::Statement query(
        inspect,
        "SELECT id FROM frontier WHERE url = ?;"
    );

    query.bind(1, url);

    if (!query.executeStep())
        return -1;

    return query.getColumn(0).getInt64();
}

// Returns the stored PageRank of a page.
double getPageRank(std::int64_t id)
{
    SQLite::Database inspect(
        PAGERANK_DB_PATH.string(),
        SQLite::OPEN_READONLY
    );

    SQLite::Statement query(
        inspect,
        "SELECT pageRank FROM pages WHERE id = ?;"
    );

    query.bind(1, id);

    if (!query.executeStep())
        return std::numeric_limits<double>::quiet_NaN();

    return query.getColumn(0).getDouble();
}

// Checks whether an edge exists in an adjacency list.
bool hasEdge(
    const link_graph& graph,
    std::int64_t sourceId,
    std::int64_t targetId)
{
    const auto sourceIt = std::find(
        graph.ids.begin(),
        graph.ids.end(),
        sourceId
    );

    const auto targetIt = std::find(
        graph.ids.begin(),
        graph.ids.end(),
        targetId
    );

    if (sourceIt == graph.ids.end() || targetIt == graph.ids.end())
        return false;

    const std::size_t sourceIndex =
        static_cast<std::size_t>(sourceIt - graph.ids.begin());

    const unsigned int targetIndex =
        static_cast<unsigned int>(targetIt - graph.ids.begin());

    const auto& outgoing = graph.adjacency[sourceIndex];

    return std::find(
        outgoing.begin(),
        outgoing.end(),
        targetIndex
    ) != outgoing.end();
}

// Counts all edges in the graph.
std::size_t edgeCount(const link_graph& graph)
{
    std::size_t count = 0;

    for (const auto& outgoing : graph.adjacency)
        count += outgoing.size();

    return count;
}

// Creates an indexed_page exactly as the indexer would hand it
// to saveIndexedPages().
indexed_page makeIndexed(
    std::int64_t id,
    const html_url& source)
{
    indexed_page page;

    page.id = id;
    page.url = source.url;
    page.contentHash = source.contentHash;
    page.token_count = 3;
    page.l2_norm = 1.0;
    page.content = "alpha beta gamma";

    return page;
}

/////////////////////// TEST GRAPH ///////////////////////////////

const html_url PAGE_A {
    "https://example.com/pagerank-a",
    "<html>page a</html>",
    "pagerank_hash_a"
};

const html_url PAGE_B {
    "https://example.com/pagerank-b",
    "<html>page b</html>",
    "pagerank_hash_b"
};

const html_url PAGE_C {
    "https://example.com/pagerank-c",
    "<html>page c</html>",
    "pagerank_hash_c"
};

const std::string PLACEHOLDER_A =
    "https://example.com/pagerank-placeholder-a";

const std::string PLACEHOLDER_B =
    "https://example.com/pagerank-placeholder-b";

// Creates this graph:
//
//       A -----> B
//       ^        |
//       |        |
//       +--------+
//
//       A -----> A       (self-link)
//       A -----> PH1     (uncrawled placeholder)
//       B -----> PH2     (uncrawled placeholder)
//
//       C                 (no outgoing links)
//
// All five URLs must be graph nodes.
// Only A, B and C are indexed pages.
bool seedGraph(database& db)
{
    const std::vector<html_url> pages {
        PAGE_A,
        PAGE_B,
        PAGE_C
    };

    const std::vector<page_links> links {
        { PAGE_A.url, {
            PAGE_A.url,
            PAGE_B.url,
            PLACEHOLDER_A
        }},
        { PAGE_B.url, {
            PAGE_A.url,
            PLACEHOLDER_B
        }},
        { PAGE_C.url, {} }
    };

    if (!db.saveCrawledPages(pages, links))
        return false;

    // Simulate the indexer saving the three crawled pages.
    // The two placeholder URLs deliberately remain unindexed.
    const std::vector<indexed_page> indexedPages {
        makeIndexed(getFrontierId(PAGE_A.url), PAGE_A),
        makeIndexed(getFrontierId(PAGE_B.url), PAGE_B),
        makeIndexed(getFrontierId(PAGE_C.url), PAGE_C)
    };

    return db.saveIndexedPages(indexedPages, {});
}

//////////////////////////// MAIN ////////////////////////////////

int main()
{
    std::filesystem::create_directories(
        PAGERANK_DB_PATH.parent_path()
    );

    std::vector<test_case> tests;

    int passed = 0;
    int failed = 0;

    // ============================================================
    // getLinkGraph
    // ============================================================

    // An empty database should produce an empty graph successfully.
    tests.push_back({
        "getLinkGraph: empty database returns an empty graph",
        [&]()
        {
            removeDbFiles(PAGERANK_DB_PATH);

            database db(
                PAGERANK_DB_PATH.string(),
                SCHEMA_PATH.string()
            );

            link_graph graph;

            if (!db.getLinkGraph(graph))
                return false;

            return
                graph.ids.empty() &&
                graph.adjacency.empty();
        }
    });


    // All frontier URLs must be represented, including placeholders.
    tests.push_back({
        "getLinkGraph: includes every frontier URL, including placeholders",
        [&]()
        {
            removeDbFiles(PAGERANK_DB_PATH);

            database db(
                PAGERANK_DB_PATH.string(),
                SCHEMA_PATH.string()
            );

            if (!seedGraph(db))
                return false;

            link_graph graph;

            if (!db.getLinkGraph(graph))
                return false;

            const std::int64_t idA = getFrontierId(PAGE_A.url);
            const std::int64_t idB = getFrontierId(PAGE_B.url);
            const std::int64_t idC = getFrontierId(PAGE_C.url);
            const std::int64_t idPH1 = getFrontierId(PLACEHOLDER_A);
            const std::int64_t idPH2 = getFrontierId(PLACEHOLDER_B);

            if (
                idA <= 0 ||
                idB <= 0 ||
                idC <= 0 ||
                idPH1 <= 0 ||
                idPH2 <= 0
            )
                return false;

            if (
                graph.ids.size() != 5 ||
                graph.adjacency.size() != 5
            )
                return false;

            // The IDs must be unique.
            std::vector<std::int64_t> uniqueIds = graph.ids;

            std::sort(uniqueIds.begin(), uniqueIds.end());

            if (
                std::adjacent_find(
                    uniqueIds.begin(),
                    uniqueIds.end()
                ) != uniqueIds.end()
            )
                return false;

            // Every frontier ID must be present.
            for (const std::int64_t id : {
                    idA, idB, idC, idPH1, idPH2
                })
            {
                if (
                    std::find(
                        graph.ids.begin(),
                        graph.ids.end(),
                        id
                    ) == graph.ids.end()
                )
                    return false;
            }

            return true;
        }
    });


    // The graph must preserve the actual source -> target relationships.
    tests.push_back({
        "getLinkGraph: preserves edges and correct ID-to-index mapping",
        [&]()
        {
            removeDbFiles(PAGERANK_DB_PATH);

            database db(
                PAGERANK_DB_PATH.string(),
                SCHEMA_PATH.string()
            );

            if (!seedGraph(db))
                return false;

            link_graph graph;

            if (!db.getLinkGraph(graph))
                return false;

            const std::int64_t idA = getFrontierId(PAGE_A.url);
            const std::int64_t idB = getFrontierId(PAGE_B.url);
            const std::int64_t idC = getFrontierId(PAGE_C.url);
            const std::int64_t idPH1 = getFrontierId(PLACEHOLDER_A);
            const std::int64_t idPH2 = getFrontierId(PLACEHOLDER_B);

            // A -> A, B, PH1
            if (!hasEdge(graph, idA, idA))
                return false;

            if (!hasEdge(graph, idA, idB))
                return false;

            if (!hasEdge(graph, idA, idPH1))
                return false;

            // B -> A, PH2
            if (!hasEdge(graph, idB, idA))
                return false;

            if (!hasEdge(graph, idB, idPH2))
                return false;

            // C and both placeholders have no outgoing edges.
            const auto indexOf = [&](std::int64_t id) -> std::size_t
            {
                const auto it = std::find(
                    graph.ids.begin(),
                    graph.ids.end(),
                    id
                );

                return static_cast<std::size_t>(
                    it - graph.ids.begin()
                );
            };

            if (!graph.adjacency[indexOf(idC)].empty())
                return false;

            if (!graph.adjacency[indexOf(idPH1)].empty())
                return false;

            if (!graph.adjacency[indexOf(idPH2)].empty())
                return false;

            // A has 3 edges and B has 2 edges.
            return edgeCount(graph) == 5;
        }
    });


    // ============================================================
    // savePageRanks
    // ============================================================

    // Saving ranks for all graph nodes must update indexed pages.
    // Placeholder IDs are valid inputs, but have no matching pages row.
    tests.push_back({
        "savePageRanks: saves indexed page ranks and ignores placeholders",
        [&]()
        {
            removeDbFiles(PAGERANK_DB_PATH);

            database db(
                PAGERANK_DB_PATH.string(),
                SCHEMA_PATH.string()
            );

            if (!seedGraph(db))
                return false;

            const std::vector<std::int64_t> ids {
                getFrontierId(PAGE_A.url),
                getFrontierId(PAGE_B.url),
                getFrontierId(PAGE_C.url),
                getFrontierId(PLACEHOLDER_A),
                getFrontierId(PLACEHOLDER_B)
            };

            const std::vector<double> ranks {
                0.30,
                0.25,
                0.20,
                0.15,
                0.10
            };

            if (!db.savePageRanks(ids, ranks))
                return false;

            return
                std::abs(getPageRank(ids[0]) - 0.30) < 1e-10 &&
                std::abs(getPageRank(ids[1]) - 0.25) < 1e-10 &&
                std::abs(getPageRank(ids[2]) - 0.20) < 1e-10 &&
                scalar("SELECT COUNT(*) FROM pages WHERE pageRank IS NOT NULL;") == 3 &&
                scalar("SELECT COUNT(*) FROM frontier;") == 5;
        }
    });


    // Invalid input must not partially save ranks.
    tests.push_back({
        "savePageRanks: rejects mismatched vector sizes",
        [&]()
        {
            removeDbFiles(PAGERANK_DB_PATH);

            database db(
                PAGERANK_DB_PATH.string(),
                SCHEMA_PATH.string()
            );

            if (!seedGraph(db))
                return false;

            const std::vector<std::int64_t> ids {
                getFrontierId(PAGE_A.url),
                getFrontierId(PAGE_B.url)
            };

            const std::vector<double> ranks {
                0.5
            };

            if (db.savePageRanks(ids, ranks))
                return false;

            return
                scalar("SELECT COUNT(*) FROM pages WHERE pageRank IS NOT NULL;") == 0;
        }
    });


    // An empty batch is a valid no-op.
    tests.push_back({
        "savePageRanks: empty input succeeds without changing anything",
        [&]()
        {
            removeDbFiles(PAGERANK_DB_PATH);

            database db(
                PAGERANK_DB_PATH.string(),
                SCHEMA_PATH.string()
            );

            if (!seedGraph(db))
                return false;

            if (!db.savePageRanks({}, {}))
                return false;

            return
                scalar("SELECT COUNT(*) FROM pages WHERE pageRank IS NOT NULL;") == 0;
        }
    });


    // ============================================================
    // computePageRank
    // ============================================================

    tests.push_back({
        "computePageRank: empty graph returns an empty result",
        [&]()
        {
            pageRanker ranker(0.15, 125, 1e-6);

            const std::vector<std::vector<unsigned int>> graph;

            const std::vector<double> ranks =
                ranker.computePageRank(graph);

            return ranks.empty();
        }
    });


    // Test a graph with a cycle and dangling nodes.
    // Every node should receive a finite rank, and the total should be 1.
    tests.push_back({
        "computePageRank: handles cycles and dangling nodes",
        [&]()
        {
            pageRanker ranker(0.15, 125, 1e-6);

            const std::vector<std::vector<unsigned int>> graph {
                {1},       // 0 -> 1
                {0, 2},    // 1 -> 0, 2
                {},        // 2 is dangling
                {2}        // 3 -> 2
            };

            const std::vector<double> ranks =
                ranker.computePageRank(graph);

            if (ranks.size() != 4)
                return false;

            double sum = 0.0;

            for (const double rank : ranks)
            {
                if (!std::isfinite(rank) || rank < 0.0)
                    return false;

                sum += rank;
            }

            return
                std::abs(sum - 1.0) < 1e-6;
        }
    });


    // ============================================================
    // pageRanker::updateRanks
    // ============================================================

    // This is the complete integration test:
    //
    // 1. Create frontier rows and page_links.
    // 2. Create indexed pages for A, B and C.
    // 3. Leave PH1 and PH2 as placeholders.
    // 4. Let pageRanker load the complete graph.
    // 5. Calculate PageRank across all five nodes.
    // 6. Save the results into pages.pageRank.
    //
    // The expected values are calculated independently using the
    // math-only pageRanker constructor.
    tests.push_back({
        "updateRanks: calculates ranks using all frontier nodes and saves indexed pages",
        [&]()
        {
            removeDbFiles(PAGERANK_DB_PATH);

            // Seed the database and close this connection before the
            // pageRanker opens its own database connection.
            {
                database db(
                    PAGERANK_DB_PATH.string(),
                    SCHEMA_PATH.string()
                );

                if (!seedGraph(db))
                    return false;
            }

            // First load the graph and calculate the expected values.
            link_graph graph;

            {
                database db(
                    PAGERANK_DB_PATH.string(),
                    SCHEMA_PATH.string()
                );

                if (!db.getLinkGraph(graph))
                    return false;
            }

            if (graph.ids.size() != 5)
                return false;

            pageRanker mathRanker(0.15, 125, 1e-6);

            const std::vector<double> expectedRanks =
                mathRanker.computePageRank(graph.adjacency);

            if (expectedRanks.size() != graph.ids.size())
                return false;

            // Now run the actual database-integrated PageRanker.
            pageRanker ranker(
                PAGERANK_DB_PATH.string(),
                SCHEMA_PATH.string()
            );

            if (!ranker.updateRanks())
                return false;

            // Only the three indexed pages have a row in pages.
            // Their stored ranks must match the full five-node calculation.
            for (std::size_t i = 0; i < graph.ids.size(); ++i)
            {
                const std::int64_t id = graph.ids[i];

                const bool isIndexed =
                    id == getFrontierId(PAGE_A.url) ||
                    id == getFrontierId(PAGE_B.url) ||
                    id == getFrontierId(PAGE_C.url);

                if (!isIndexed)
                    continue;

                const double storedRank = getPageRank(id);

                if (!std::isfinite(storedRank))
                    return false;

                if (std::abs(storedRank - expectedRanks[i]) > 1e-10)
                    return false;
            }

            // Exactly A, B and C should have stored ranks.
            if (
                scalar(
                    "SELECT COUNT(*) FROM pages WHERE pageRank IS NOT NULL;"
                ) != 3
            )
                return false;

            // Placeholder URLs must still exist in frontier.
            // They participate in the graph but have no pages rows.
            if (
                scalar(
                    "SELECT COUNT(*) FROM frontier "
                    "WHERE url IN ("
                    "'https://example.com/pagerank-placeholder-a', "
                    "'https://example.com/pagerank-placeholder-b'"
                    ");"
                ) != 2
            )
                return false;

            return
                scalar("SELECT COUNT(*) FROM pages;") == 3 &&
                scalar("SELECT COUNT(*) FROM frontier;") == 5;
        }
    });


    // An empty frontier should be a successful no-op for updateRanks.
    tests.push_back({
        "updateRanks: empty database succeeds without doing work",
        [&]()
        {
            removeDbFiles(PAGERANK_DB_PATH);

            pageRanker ranker(
                PAGERANK_DB_PATH.string(),
                SCHEMA_PATH.string()
            );

            if (!ranker.updateRanks())
                return false;

            return
                scalar("SELECT COUNT(*) FROM frontier;") == 0 &&
                scalar("SELECT COUNT(*) FROM pages;") == 0;
        }
    });


    // ============================================================
    // RUN TESTS
    // ============================================================

    for (const auto& test : tests)
    {
        std::cout << "[ RUN      ] " << test.name << '\n';

        try
        {
            if (test.run())
            {
                std::cout << "[       OK ] " << test.name << '\n';
                ++passed;
            }
            else
            {
                std::cout << "[  FAILED  ] " << test.name << '\n';
                ++failed;
            }
        }
        catch (const std::exception& e)
        {
            std::cout << "[  ERROR   ] " << test.name
                      << ": " << e.what() << '\n';

            ++failed;
        }
    }


    // ============================================================
    // SUMMARY
    // ============================================================

    std::cout << "\n========== TEST SUMMARY ==========\n";
    std::cout << "Passed: " << passed << '\n';
    std::cout << "Failed: " << failed << '\n';
    std::cout << "Total:  " << passed + failed << '\n';

    std::cout << "\nTest database preserved at: "
              << PAGERANK_DB_PATH << '\n';

    return failed == 0 ? 0 : 1;
}
