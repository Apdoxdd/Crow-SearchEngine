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

const std::filesystem::path PAGERANK_DB_PATH{
    "tests/db/temp/pageranker_tests.db"
};

const std::filesystem::path SCHEMA_PATH{
    "db/schema.sql"
};

// computePageRank() stops when the L1 change between two iterations drops
// below 1e-6, which can leave a per-node error of a few 1e-6. 1e-5 keeps the
// tests stable while still catching any real mistake in the algorithm.
constexpr double RANK_EPSILON = 1e-5;

// Exact PageRank values for the graph built by seedGraph() (alpha = 0.15).
//
//   Stored edges: A->B, A->PH1, B->A, B->PH2   (the A->A self-link is NOT stored)
//   Dangling nodes: C, PH1, PH2
//
// By symmetry A = B = PH1 = PH2 = y, and C = b, where y = b / 0.575
// and 4y + b = 1, which gives b = 23/183 and y = 40/183.
constexpr double EXPECTED_A   = 40.0 / 183.0;   // 0.21857923
constexpr double EXPECTED_B   = 40.0 / 183.0;   // 0.21857923
constexpr double EXPECTED_C   = 23.0 / 183.0;   // 0.12568306
constexpr double EXPECTED_PH1 = 40.0 / 183.0;   // 0.21857923
constexpr double EXPECTED_PH2 = 40.0 / 183.0;   // 0.21857923

// Number of edges saveCrawledPages() really stores for seedGraph().
constexpr std::size_t SEED_GRAPH_EDGES = 4;

//////////////////////////// TEST RUNNER ////////////////////////////

struct test_case
{
    std::string name;
    std::function<bool()> run;
};

//////////////////////////// DB HELPERS ////////////////////////////

void removeDbFiles(const std::filesystem::path& path)
{
    std::error_code ec;

    std::filesystem::remove(path, ec);
    std::filesystem::remove(path.string() + "-wal", ec);
    std::filesystem::remove(path.string() + "-shm", ec);
}

std::int64_t scalar(const std::string& sql)
{
    SQLite::Database db(
        PAGERANK_DB_PATH.string(),
        SQLite::OPEN_READONLY
    );

    SQLite::Statement query(db, sql);

    if (!query.executeStep())
        return -1;

    return query.getColumn(0).getInt64();
}

double realScalar(const std::string& sql)
{
    SQLite::Database db(
        PAGERANK_DB_PATH.string(),
        SQLite::OPEN_READONLY
    );

    SQLite::Statement query(db, sql);

    if (!query.executeStep())
        return std::numeric_limits<double>::quiet_NaN();

    if (query.getColumn(0).isNull())
        return std::numeric_limits<double>::quiet_NaN();

    return query.getColumn(0).getDouble();
}

std::int64_t getFrontierId(const std::string& url)
{
    SQLite::Database db(
        PAGERANK_DB_PATH.string(),
        SQLite::OPEN_READONLY
    );

    SQLite::Statement query(
        db,
        "SELECT id FROM frontier WHERE url = ?;"
    );

    query.bind(1, url);

    if (!query.executeStep())
        return -1;

    return query.getColumn(0).getInt64();
}

double getPageRank(std::int64_t id)
{
    SQLite::Database db(
        PAGERANK_DB_PATH.string(),
        SQLite::OPEN_READONLY
    );

    SQLite::Statement query(
        db,
        "SELECT pageRank FROM pages WHERE id = ?;"
    );

    query.bind(1, id);

    if (!query.executeStep() || query.getColumn(0).isNull())
        return std::numeric_limits<double>::quiet_NaN();

    return query.getColumn(0).getDouble();
}

bool pageRankIsNull(std::int64_t id)
{
    SQLite::Database db(
        PAGERANK_DB_PATH.string(),
        SQLite::OPEN_READONLY
    );

    SQLite::Statement query(
        db,
        "SELECT pageRank FROM pages WHERE id = ?;"
    );

    query.bind(1, id);

    if (!query.executeStep())
        return false;

    return query.getColumn(0).isNull();
}

//////////////////////////// GRAPH HELPERS ////////////////////////////

std::size_t indexOf(
    const link_graph& graph,
    std::int64_t id)
{
    const auto it = std::find(
        graph.ids.begin(),
        graph.ids.end(),
        id
    );

    if (it == graph.ids.end())
        return graph.ids.size();

    return static_cast<std::size_t>(
        it - graph.ids.begin()
    );
}

bool hasEdge(
    const link_graph& graph,
    std::int64_t sourceId,
    std::int64_t targetId)
{
    const std::size_t sourceIndex = indexOf(graph, sourceId);
    const std::size_t targetIndex = indexOf(graph, targetId);

    if (
        sourceIndex >= graph.ids.size() ||
        targetIndex >= graph.ids.size()
    )
        return false;

    const auto& outgoing = graph.adjacency[sourceIndex];

    return std::find(
        outgoing.begin(),
        outgoing.end(),
        static_cast<unsigned int>(targetIndex)
    ) != outgoing.end();
}

std::size_t edgeCount(const link_graph& graph)
{
    std::size_t count = 0;

    for (const auto& outgoing : graph.adjacency)
        count += outgoing.size();

    return count;
}

bool graphIsConsistent(const link_graph& graph)
{
    if (graph.ids.size() != graph.adjacency.size())
        return false;

    for (std::size_t source = 0; source < graph.adjacency.size(); ++source)
    {
        for (const unsigned int target : graph.adjacency[source])
        {
            if (target >= graph.ids.size())
                return false;
        }
    }

    return true;
}

//////////////////////////// TEST DATA ////////////////////////////

const html_url PAGE_A{
    "https://example.com/pagerank-a",
    "<html><body>page a</body></html>",
    "pagerank_hash_a"
};

const html_url PAGE_B{
    "https://example.com/pagerank-b",
    "<html><body>page b</body></html>",
    "pagerank_hash_b"
};

const html_url PAGE_C{
    "https://example.com/pagerank-c",
    "<html><body>page c</body></html>",
    "pagerank_hash_c"
};

const std::string PLACEHOLDER_A =
    "https://example.com/pagerank-placeholder-a";

const std::string PLACEHOLDER_B =
    "https://example.com/pagerank-placeholder-b";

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

/*
    Creates the following graph:

       A ---------> B
       |  ^         |
       |   \        |
       v    \       v
      PH1    +----- (B also points back to A)

       C

    More precisely, the stored edges are:

       A -> B
       A -> PH1
       B -> A
       B -> PH2

       C   -> nothing
       PH1 -> nothing
       PH2 -> nothing

    NOTE: the crawler data also lists A -> A, but saveCrawledPages()
    deliberately ignores self-links, so that edge is NOT stored.
    The graph therefore has exactly 4 edges.

    All five URLs are frontier nodes.

    Only A, B and C are indexed pages.
    PH1 and PH2 are placeholders.

    This deliberately tests whether PageRank includes
    frontier nodes that do not yet have a pages row.
*/
bool seedGraph(database& db)
{
    const std::vector<html_url> pages{
        PAGE_A,
        PAGE_B,
        PAGE_C
    };

    const std::vector<page_links> links{
        {
            PAGE_A.url,
            {
                PAGE_A.url,        // self-link: ignored by saveCrawledPages()
                PAGE_B.url,
                PLACEHOLDER_A
            }
        },
        {
            PAGE_B.url,
            {
                PAGE_A.url,
                PLACEHOLDER_B
            }
        },
        {
            PAGE_C.url,
            {}
        }
    };

    if (!db.saveCrawledPages(pages, links))
        return false;

    const std::int64_t idA = getFrontierId(PAGE_A.url);
    const std::int64_t idB = getFrontierId(PAGE_B.url);
    const std::int64_t idC = getFrontierId(PAGE_C.url);

    if (idA <= 0 || idB <= 0 || idC <= 0)
        return false;

    const std::vector<indexed_page> indexedPages{
        makeIndexed(idA, PAGE_A),
        makeIndexed(idB, PAGE_B),
        makeIndexed(idC, PAGE_C)
    };

    return db.saveIndexedPages(indexedPages, {});
}

//////////////////////////// ASSERTION HELPERS ////////////////////////////

bool approximatelyEqual(
    double actual,
    double expected,
    double epsilon = RANK_EPSILON)
{
    return
        std::isfinite(actual) &&
        std::abs(actual - expected) <= epsilon;
}

bool allPageRanksAreNull()
{
    return scalar(
        "SELECT COUNT(*) FROM pages WHERE pageRank IS NOT NULL;"
    ) == 0;
}

//////////////////////////// MAIN ////////////////////////////

int main()
{
    std::filesystem::create_directories(
        PAGERANK_DB_PATH.parent_path()
    );

    std::vector<test_case> tests;

    int passed = 0;
    int failed = 0;

    // ============================================================
    // getLinkGraph()
    // ============================================================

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

    tests.push_back({
        "getLinkGraph: includes all frontier nodes, including placeholders",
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

            if (!graphIsConsistent(graph))
                return false;

            if (graph.ids.size() != 5)
                return false;

            if (graph.adjacency.size() != 5)
                return false;

            const std::vector<std::int64_t> expectedIds{
                getFrontierId(PAGE_A.url),
                getFrontierId(PAGE_B.url),
                getFrontierId(PAGE_C.url),
                getFrontierId(PLACEHOLDER_A),
                getFrontierId(PLACEHOLDER_B)
            };

            for (const std::int64_t id : expectedIds)
            {
                if (id <= 0)
                    return false;

                if (indexOf(graph, id) >= graph.ids.size())
                    return false;
            }

            // IDs are expected to be ordered by database ID.
            if (!std::is_sorted(graph.ids.begin(), graph.ids.end()))
                return false;

            // IDs must be unique.
            const auto duplicate = std::adjacent_find(
                graph.ids.begin(),
                graph.ids.end()
            );

            return duplicate == graph.ids.end();
        }
    });

    tests.push_back({
        "getLinkGraph: correctly maps every edge to graph indexes",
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

            const auto idA = getFrontierId(PAGE_A.url);
            const auto idB = getFrontierId(PAGE_B.url);
            const auto idC = getFrontierId(PAGE_C.url);
            const auto idPH1 = getFrontierId(PLACEHOLDER_A);
            const auto idPH2 = getFrontierId(PLACEHOLDER_B);

            // A -> B, PH1
            if (!hasEdge(graph, idA, idB))
                return false;

            if (!hasEdge(graph, idA, idPH1))
                return false;

            // B -> A, PH2
            if (!hasEdge(graph, idB, idA))
                return false;

            if (!hasEdge(graph, idB, idPH2))
                return false;

            // The A -> A self-link is ignored by saveCrawledPages(),
            // so it must not appear in the graph.
            if (hasEdge(graph, idA, idA))
                return false;

            // C, PH1 and PH2 have no outgoing edges.
            if (!graph.adjacency[indexOf(graph, idC)].empty())
                return false;

            if (!graph.adjacency[indexOf(graph, idPH1)].empty())
                return false;

            if (!graph.adjacency[indexOf(graph, idPH2)].empty())
                return false;

            return edgeCount(graph) == SEED_GRAPH_EDGES;
        }
    });

    tests.push_back({
        "getLinkGraph: repeated calls replace rather than append graph data",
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

            const auto firstIds = graph.ids;
            const auto firstEdges = edgeCount(graph);

            if (!db.getLinkGraph(graph))
                return false;

            return
                graph.ids == firstIds &&
                edgeCount(graph) == firstEdges &&
                graph.ids.size() == 5 &&
                firstEdges == SEED_GRAPH_EDGES;
        }
    });

    // ============================================================
    // savePageRanks()
    // ============================================================

    tests.push_back({
        "savePageRanks: stores ranks for indexed pages",
        [&]()
        {
            removeDbFiles(PAGERANK_DB_PATH);

            database db(
                PAGERANK_DB_PATH.string(),
                SCHEMA_PATH.string()
            );

            if (!seedGraph(db))
                return false;

            const std::vector<std::int64_t> ids{
                getFrontierId(PAGE_A.url),
                getFrontierId(PAGE_B.url),
                getFrontierId(PAGE_C.url)
            };

            const std::vector<double> ranks{
                0.50,
                0.30,
                0.20
            };

            if (!db.savePageRanks(ids, ranks))
                return false;

            return
                approximatelyEqual(getPageRank(ids[0]), 0.50, 1e-10) &&
                approximatelyEqual(getPageRank(ids[1]), 0.30, 1e-10) &&
                approximatelyEqual(getPageRank(ids[2]), 0.20, 1e-10) &&
                scalar(
                    "SELECT COUNT(*) FROM pages WHERE pageRank IS NOT NULL;"
                ) == 3;
        }
    });

    tests.push_back({
        "savePageRanks: accepts placeholder IDs without creating pages rows",
        [&]()
        {
            removeDbFiles(PAGERANK_DB_PATH);

            database db(
                PAGERANK_DB_PATH.string(),
                SCHEMA_PATH.string()
            );

            if (!seedGraph(db))
                return false;

            const std::vector<std::int64_t> ids{
                getFrontierId(PAGE_A.url),
                getFrontierId(PAGE_B.url),
                getFrontierId(PLACEHOLDER_A),
                getFrontierId(PLACEHOLDER_B)
            };

            const std::vector<double> ranks{
                0.40,
                0.30,
                0.20,
                0.10
            };

            if (!db.savePageRanks(ids, ranks))
                return false;

            // Only A and B have pages rows in this batch.
            return
                approximatelyEqual(getPageRank(ids[0]), 0.40, 1e-10) &&
                approximatelyEqual(getPageRank(ids[1]), 0.30, 1e-10) &&
                scalar(
                    "SELECT COUNT(*) FROM pages WHERE pageRank IS NOT NULL;"
                ) == 2 &&
                scalar("SELECT COUNT(*) FROM frontier;") == 5;
        }
    });

    tests.push_back({
        "savePageRanks: updates previously stored ranks",
        [&]()
        {
            removeDbFiles(PAGERANK_DB_PATH);

            database db(
                PAGERANK_DB_PATH.string(),
                SCHEMA_PATH.string()
            );

            if (!seedGraph(db))
                return false;

            const std::int64_t idA = getFrontierId(PAGE_A.url);

            if (!db.savePageRanks({idA}, {0.25}))
                return false;

            if (!approximatelyEqual(getPageRank(idA), 0.25, 1e-10))
                return false;

            if (!db.savePageRanks({idA}, {0.75}))
                return false;

            return approximatelyEqual(
                getPageRank(idA),
                0.75,
                1e-10
            );
        }
    });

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

            const std::vector<std::int64_t> ids{
                getFrontierId(PAGE_A.url),
                getFrontierId(PAGE_B.url)
            };

            const std::vector<double> ranks{
                0.5
            };

            if (db.savePageRanks(ids, ranks))
                return false;

            return allPageRanksAreNull();
        }
    });

    tests.push_back({
        "savePageRanks: rejects duplicate IDs",
        [&]()
        {
            removeDbFiles(PAGERANK_DB_PATH);

            database db(
                PAGERANK_DB_PATH.string(),
                SCHEMA_PATH.string()
            );

            if (!seedGraph(db))
                return false;

            const std::int64_t idA = getFrontierId(PAGE_A.url);

            if (db.savePageRanks(
                    {idA, idA},
                    {0.25, 0.75}
                ))
                return false;

            return allPageRanksAreNull();
        }
    });

    tests.push_back({
        "savePageRanks: rejects invalid database IDs",
        [&]()
        {
            removeDbFiles(PAGERANK_DB_PATH);

            database db(
                PAGERANK_DB_PATH.string(),
                SCHEMA_PATH.string()
            );

            if (!seedGraph(db))
                return false;

            if (db.savePageRanks({0}, {0.5}))
                return false;

            if (db.savePageRanks({-1}, {0.5}))
                return false;

            return allPageRanksAreNull();
        }
    });

    tests.push_back({
        "savePageRanks: rejects negative ranks",
        [&]()
        {
            removeDbFiles(PAGERANK_DB_PATH);

            database db(
                PAGERANK_DB_PATH.string(),
                SCHEMA_PATH.string()
            );

            if (!seedGraph(db))
                return false;

            const std::int64_t idA = getFrontierId(PAGE_A.url);

            if (db.savePageRanks({idA}, {-0.5}))
                return false;

            return allPageRanksAreNull();
        }
    });

    tests.push_back({
        "savePageRanks: rejects NaN and infinite ranks",
        [&]()
        {
            removeDbFiles(PAGERANK_DB_PATH);

            database db(
                PAGERANK_DB_PATH.string(),
                SCHEMA_PATH.string()
            );

            if (!seedGraph(db))
                return false;

            const std::int64_t idA = getFrontierId(PAGE_A.url);

            const double nan =
                std::numeric_limits<double>::quiet_NaN();

            const double infinity =
                std::numeric_limits<double>::infinity();

            if (db.savePageRanks({idA}, {nan}))
                return false;

            if (db.savePageRanks({idA}, {infinity}))
                return false;

            return allPageRanksAreNull();
        }
    });

    tests.push_back({
        "savePageRanks: empty input is a successful no-op",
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

            return allPageRanksAreNull();
        }
    });

    // ============================================================
    // computePageRank()
    // ============================================================

    tests.push_back({
        "computePageRank: empty graph returns an empty vector",
        [&]()
        {
            pageRanker ranker(0.15, 125, 1e-6);

            const std::vector<std::vector<unsigned int>> graph;

            const auto ranks = ranker.computePageRank(graph);

            return ranks.empty();
        }
    });

    tests.push_back({
        "computePageRank: returns finite nonnegative ranks summing to one",
        [&]()
        {
            pageRanker ranker(0.15, 125, 1e-6);

            const std::vector<std::vector<unsigned int>> graph{
                {1},
                {0, 2},
                {},
                {2}
            };

            const auto ranks = ranker.computePageRank(graph);

            if (ranks.size() != graph.size())
                return false;

            double sum = 0.0;

            for (const double rank : ranks)
            {
                if (!std::isfinite(rank) || rank < 0.0)
                    return false;

                sum += rank;
            }

            return std::abs(sum - 1.0) < 1e-6;
        }
    });

    tests.push_back({
        "computePageRank: matches known result for a small graph",
        [&]()
        {
            pageRanker ranker(0.15, 125, 1e-6);

            /*
                Graph:

                    0 ---> 1
                    |      |
                    v      v
                    2 <----+

                    2 is dangling.

                Expected values for alpha=0.15:

                    node 0: 0.19757959
                    node 1: 0.28155111
                    node 2: 0.52086930
            */

            const std::vector<std::vector<unsigned int>> graph{
                {1, 2},
                {2},
                {}
            };

            const auto ranks = ranker.computePageRank(graph);

            if (ranks.size() != 3)
                return false;

            return
                approximatelyEqual(ranks[0], 0.19757959) &&
                approximatelyEqual(ranks[1], 0.28155111) &&
                approximatelyEqual(ranks[2], 0.52086930);
        }
    });

    // ============================================================
    // FULL PIPELINE: DATABASE -> GRAPH -> PAGERANK -> DATABASE
    // ============================================================

    tests.push_back({
        "pipeline: calculates and stores correct ranks for the complete graph",
        [&]()
        {
            removeDbFiles(PAGERANK_DB_PATH);

            // First, populate the database.
            {
                database db(
                    PAGERANK_DB_PATH.string(),
                    SCHEMA_PATH.string()
                );

                if (!seedGraph(db))
                    return false;
            }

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

            // Confirm that only A, B and C are indexed.
            if (scalar("SELECT COUNT(*) FROM pages;") != 3)
                return false;

            if (scalar("SELECT COUNT(*) FROM frontier;") != 5)
                return false;

            if (!allPageRanksAreNull())
                return false;

            /*
                Expected PageRank values for this exact five-node graph.

                Nodes:
                    A, B, C, PH1, PH2

                Stored edges (the A -> A self-link is not stored):
                    A -> B
                    A -> PH1
                    B -> A
                    B -> PH2

                Dangling nodes:
                    C, PH1, PH2

                alpha = 0.15
                maxIterations = 125
                tolerance = 1e-6

                The expected values are the global EXPECTED_* constants,
                derived by hand (A = B = PH1 = PH2 = 40/183, C = 23/183),
                not values generated by calling computePageRank() here.
            */

            const double expectedTotal =
                EXPECTED_A +
                EXPECTED_B +
                EXPECTED_C +
                EXPECTED_PH1 +
                EXPECTED_PH2;

            if (std::abs(expectedTotal - 1.0) > 1e-6)
                return false;

            // Create the PageRanker with its own database connection.
            pageRanker ranker(
                PAGERANK_DB_PATH.string(),
                SCHEMA_PATH.string()
            );

            // Run exactly one database -> calculate -> save cycle.
            if (!ranker.updateRanks())
                return false;

            // Verify the stored ranks against independently fixed values.
            if (!approximatelyEqual(getPageRank(idA), EXPECTED_A))
                return false;

            if (!approximatelyEqual(getPageRank(idB), EXPECTED_B))
                return false;

            if (!approximatelyEqual(getPageRank(idC), EXPECTED_C))
                return false;

            // Placeholders participate in the calculation but do not
            // have a pages row, so there is nowhere to store their ranks.
            if (!pageRankIsNull(idPH1) && std::isfinite(getPageRank(idPH1)))
                return false;

            if (!pageRankIsNull(idPH2) && std::isfinite(getPageRank(idPH2)))
                return false;

            // The pipeline must not create pages rows for placeholders.
            if (scalar("SELECT COUNT(*) FROM pages;") != 3)
                return false;

            // All three indexed pages must now have a stored rank.
            if (
                scalar(
                    "SELECT COUNT(*) FROM pages WHERE pageRank IS NOT NULL;"
                ) != 3
            )
                return false;

            // The frontier and link graph must remain unchanged.
            if (scalar("SELECT COUNT(*) FROM frontier;") != 5)
                return false;

            if (
                scalar("SELECT COUNT(*) FROM page_links;") !=
                static_cast<std::int64_t>(SEED_GRAPH_EDGES)
            )
                return false;

            return true;
        }
    });

    tests.push_back({
        "pipeline: a second update overwrites old PageRank values",
        [&]()
        {
            removeDbFiles(PAGERANK_DB_PATH);

            {
                database db(
                    PAGERANK_DB_PATH.string(),
                    SCHEMA_PATH.string()
                );

                if (!seedGraph(db))
                    return false;

                const std::int64_t idA = getFrontierId(PAGE_A.url);
                const std::int64_t idB = getFrontierId(PAGE_B.url);
                const std::int64_t idC = getFrontierId(PAGE_C.url);

                // Put deliberately incorrect values in the database.
                if (!db.savePageRanks(
                        {idA, idB, idC},
                        {0.90, 0.05, 0.05}
                    ))
                    return false;
            }

            pageRanker ranker(
                PAGERANK_DB_PATH.string(),
                SCHEMA_PATH.string()
            );

            if (!ranker.updateRanks())
                return false;

            const std::int64_t idA = getFrontierId(PAGE_A.url);
            const std::int64_t idB = getFrontierId(PAGE_B.url);
            const std::int64_t idC = getFrontierId(PAGE_C.url);

            return
                approximatelyEqual(getPageRank(idA), EXPECTED_A) &&
                approximatelyEqual(getPageRank(idB), EXPECTED_B) &&
                approximatelyEqual(getPageRank(idC), EXPECTED_C);
        }
    });

    tests.push_back({
        "pipeline: empty database is handled successfully",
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

    std::cout << "\n========== PAGERANK TEST SUMMARY ==========\n";
    std::cout << "Passed: " << passed << '\n';
    std::cout << "Failed: " << failed << '\n';
    std::cout << "Total:  " << passed + failed << '\n';

    std::cout << "\nTest database preserved at: "
              << PAGERANK_DB_PATH << '\n';

    return failed == 0 ? 0 : 1;
}
