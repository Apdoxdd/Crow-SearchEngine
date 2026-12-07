
#include "indexer.hpp"
#include "database.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <zlib.h>

#include <iostream>
#include <string>
#include <vector>
#include <functional>
#include <filesystem>
#include <stdexcept>

// ============================================================
// CONFIGURATION
// ============================================================

const std::filesystem::path TEST_DB_PATH{
    "tests/indexer/temp/indexer_integration.db"
};

const std::filesystem::path SCHEMA_PATH{
    "db/schema.sql"
};

// ============================================================
// ASSERTION HELPERS
// ============================================================

int assertionFailures = 0;

#define REQUIRE(condition)                                      \
    do {                                                         \
        if (!(condition)) {                                      \
            std::cerr << "\n[ASSERTION FAILED] Line "            \
                      << __LINE__ << ": "                       \
                      << #condition << '\n';                     \
            ++assertionFailures;                                 \
            return false;                                        \
        }                                                        \
    } while (false)

#define REQUIRE_EQ(actual, expected)                             \
    do {                                                         \
        auto actualValue = (actual);                             \
        auto expectedValue = (expected);                         \
        if (actualValue != expectedValue) {                      \
            std::cerr << "\n[ASSERTION FAILED] Line "            \
                      << __LINE__ << '\n'                        \
                      << "  Expected: " << expectedValue << '\n'\
                      << "  Actual:   " << actualValue << '\n';  \
            ++assertionFailures;                                 \
            return false;                                        \
        }                                                        \
    } while (0)

// ============================================================
// TEST STRUCTURE
// ============================================================

struct test_case
{
    std::string name;
    std::function<bool()> run;
};

// ============================================================
// DATABASE HELPERS
// ============================================================

void removeDbFiles()
{
    std::error_code ec;

    std::filesystem::remove(TEST_DB_PATH, ec);
    std::filesystem::remove(TEST_DB_PATH.string() + "-wal", ec);
    std::filesystem::remove(TEST_DB_PATH.string() + "-shm", ec);
}

int scalarInt(const std::string& sql)
{
    SQLite::Database db(
        TEST_DB_PATH.string(),
        SQLite::OPEN_READONLY
    );

    SQLite::Statement query(db, sql);

    if (!query.executeStep())
        return -1;

    return query.getColumn(0).getInt();
}

std::string scalarText(const std::string& sql)
{
    SQLite::Database db(
        TEST_DB_PATH.string(),
        SQLite::OPEN_READONLY
    );

    SQLite::Statement query(db, sql);

    if (!query.executeStep())
        return "";

    return query.getColumn(0).getString();
}

std::string wordPositions(
    const std::string& term,
    int pageId)
{
    SQLite::Database db(
        TEST_DB_PATH.string(),
        SQLite::OPEN_READONLY
    );

    SQLite::Statement query(
        db,
        "SELECT p.word_positions "
        "FROM postings p "
        "JOIN tokens t ON t.id = p.token_id "
        "WHERE t.term = ? AND p.page_id = ?;"
    );

    query.bind(1, term);
    query.bind(2, pageId);

    if (!query.executeStep())
        return "";

    return query.getColumn(0).getString();
}

void printDatabaseState()
{
    std::cout << "\n========== DATABASE STATE ==========\n";

    try
    {
        std::cout << "Frontier rows: "
                  << scalarInt("SELECT COUNT(*) FROM frontier;")
                  << '\n';

        std::cout << "Crawled HTML rows: "
                  << scalarInt("SELECT COUNT(*) FROM frontier WHERE html IS NOT NULL;")
                  << '\n';

        std::cout << "Indexed frontier rows: "
                  << scalarInt("SELECT COUNT(*) FROM frontier WHERE isIndexed = 1;")
                  << '\n';

        std::cout << "Pages: "
                  << scalarInt("SELECT COUNT(*) FROM pages;")
                  << '\n';

        std::cout << "Tokens: "
                  << scalarInt("SELECT COUNT(*) FROM tokens;")
                  << '\n';

        std::cout << "Postings: "
                  << scalarInt("SELECT COUNT(*) FROM postings;")
                  << '\n';
    }
    catch (const std::exception& e)
    {
        std::cerr << "Could not inspect database: "
                  << e.what() << '\n';
    }

    std::cout << "====================================\n\n";
}

// ============================================================
// CRAWLER SIMULATION HELPERS
// ============================================================

std::string compressHtml(const std::string& html)
{
    uLongf compressedSize =
        compressBound(static_cast<uLong>(html.size()));

    std::string compressed(compressedSize, '\0');

    int result = compress2(
        reinterpret_cast<Bytef*>(compressed.data()),
        &compressedSize,
        reinterpret_cast<const Bytef*>(html.data()),
        static_cast<uLong>(html.size()),
        Z_BEST_SPEED
    );

    if (result != Z_OK)
        throw std::runtime_error("HTML compression failed");

    compressed.resize(compressedSize);

    return compressed;
}

html_url makeCrawledPage(
    const std::string& url,
    const std::string& html,
    const std::string& hash)
{
    html_url page;

    page.url = url;
    page.html = compressHtml(html);
    page.contentHash = hash;

    return page;
}

// ============================================================
// TEST 1: BASIC END-TO-END INDEXING
// ============================================================

bool testBasicIndexing()
{
    std::cout << "\n[STEP 1] Preparing temporary database...\n";

    removeDbFiles();

    const std::string html1 =
        "<html>"
        "<head><title>Alpha</title></head>"
        "<body>"
        "<h1>Beta</h1>"
        "<p>Alpha beta</p>"
        "</body>"
        "</html>";

    const std::string html2 =
        "<html>"
        "<body>"
        "<p>Beta gamma</p>"
        "</body>"
        "</html>";

    std::vector<html_url> crawledPages{
        makeCrawledPage(
            "https://example.com/page1",
            html1,
            "hash_page_1"
        ),
        makeCrawledPage(
            "https://example.com/page2",
            html2,
            "hash_page_2"
        )
    };

    std::cout << "[STEP 2] Simulating crawler and saving 2 pages...\n";

    {
        database crawlerDB(
            TEST_DB_PATH.string(),
            SCHEMA_PATH.string()
        );

        REQUIRE(crawlerDB.saveCrawledPages(crawledPages, {}));
    }

    printDatabaseState();

    std::cout << "[STEP 3] Running indexer for 1 batch...\n";

    {
        indexer worker(
            TEST_DB_PATH.string(),
            SCHEMA_PATH.string()
        );

        worker.index(1);
    }

    std::cout << "[STEP 4] Checking database output...\n";

    printDatabaseState();

    // Expected page count
    REQUIRE_EQ(
        scalarInt("SELECT COUNT(*) FROM pages;"),
        2
    );

    // Expected unique terms: alpha, beta, gamma
    REQUIRE_EQ(
        scalarInt("SELECT COUNT(*) FROM tokens;"),
        3
    );

    // alpha: page 1
    // beta: page 1 and page 2
    // gamma: page 2
    REQUIRE_EQ(
        scalarInt("SELECT COUNT(*) FROM postings;"),
        4
    );

    // Token counts
    REQUIRE_EQ(
        scalarInt("SELECT token_count FROM pages WHERE id = 1;"),
        4
    );

    REQUIRE_EQ(
        scalarInt("SELECT token_count FROM pages WHERE id = 2;"),
        2
    );

    // Word positions
    REQUIRE_EQ(
        wordPositions("alpha", 1),
        std::string("0,2")
    );

    REQUIRE_EQ(
        wordPositions("beta", 1),
        std::string("1,3")
    );

    REQUIRE_EQ(
        wordPositions("beta", 2),
        std::string("0")
    );

    REQUIRE_EQ(
        wordPositions("gamma", 2),
        std::string("1")
    );

    // Extracted page content should not contain HTML markup.
    std::string pageContent = scalarText(
        "SELECT content FROM pages WHERE id = 1;"
    );

    REQUIRE(!pageContent.empty());
    REQUIRE(pageContent.find("<html") == std::string::npos);
    REQUIRE(pageContent.find("Alpha") != std::string::npos);

    // Frontier state
    REQUIRE_EQ(
        scalarInt("SELECT COUNT(*) FROM frontier WHERE isIndexed = 1;"),
        2
    );

    REQUIRE_EQ(
        scalarInt("SELECT COUNT(*) FROM frontier WHERE html IS NULL;"),
        2
    );

    std::cout << "[STEP 5] Basic indexing checks passed.\n";

    return true;
}

// ============================================================
// TEST 2: MULTIPLE BATCHES
// ============================================================

bool testMultipleBatches()
{
    std::cout << "\n[STEP 1] Preparing temporary database...\n";

    removeDbFiles();

    constexpr int PAGE_COUNT = BATCH_SIZE + 1;

    const std::string html =
        "<html><body><p>Alpha beta</p></body></html>";

    std::vector<html_url> crawledPages;
    crawledPages.reserve(PAGE_COUNT);

    for (int i = 0; i < PAGE_COUNT; ++i)
    {
        std::string url =
            "https://example.com/page" + std::to_string(i);

        std::string hash =
            "unique_hash_" + std::to_string(i);

        crawledPages.push_back(
            makeCrawledPage(url, html, hash)
        );
    }

    std::cout << "[STEP 2] Simulating crawler and saving "
              << PAGE_COUNT << " pages...\n";

    {
        database crawlerDB(
            TEST_DB_PATH.string(),
            SCHEMA_PATH.string()
        );

        REQUIRE(crawlerDB.saveCrawledPages(crawledPages, {}));
    }

    printDatabaseState();

    std::cout << "[STEP 3] Running indexer for 2 batches...\n";

    {
        indexer worker(
            TEST_DB_PATH.string(),
            SCHEMA_PATH.string()
        );

        worker.index(2);
    }

    std::cout << "[STEP 4] Checking database output...\n";

    printDatabaseState();

    // All pages should be indexed.
    REQUIRE_EQ(
        scalarInt("SELECT COUNT(*) FROM pages;"),
        PAGE_COUNT
    );

    // Only alpha and beta should exist.
    REQUIRE_EQ(
        scalarInt("SELECT COUNT(*) FROM tokens;"),
        2
    );

    // Each page has alpha and beta.
    REQUIRE_EQ(
        scalarInt("SELECT COUNT(*) FROM postings;"),
        PAGE_COUNT * 2
    );

    // Every page should have two tokens.
    REQUIRE_EQ(
        scalarInt("SELECT COUNT(*) FROM pages WHERE token_count = 2;"),
        PAGE_COUNT
    );

    // All frontier rows should be indexed.
    REQUIRE_EQ(
        scalarInt("SELECT COUNT(*) FROM frontier WHERE isIndexed = 1;"),
        PAGE_COUNT
    );

    // No crawled HTML should remain after successful indexing.
    REQUIRE_EQ(
        scalarInt("SELECT COUNT(*) FROM frontier WHERE html IS NULL;"),
        PAGE_COUNT
    );

    // Alpha should have one posting per page.
    REQUIRE_EQ(
        scalarInt(
            "SELECT COUNT(*) FROM postings p "
            "JOIN tokens t ON t.id = p.token_id "
            "WHERE t.term = 'alpha';"
        ),
        PAGE_COUNT
    );

    // Beta should have one posting per page.
    REQUIRE_EQ(
        scalarInt(
            "SELECT COUNT(*) FROM postings p "
            "JOIN tokens t ON t.id = p.token_id "
            "WHERE t.term = 'beta';"
        ),
        PAGE_COUNT
    );

    std::cout << "[STEP 5] Multiple-batch checks passed.\n";

    return true;
}

// ============================================================
// MAIN
// ============================================================

int main()
{
    std::filesystem::create_directories(
        TEST_DB_PATH.parent_path()
    );

    std::vector<test_case> tests{
        {
            "Basic end-to-end indexing",
            testBasicIndexing
        },
        {
            "Multiple batches (101 pages)",
            testMultipleBatches
        }
    };

    int passed = 0;
    int failed = 0;

    for (const auto& test : tests)
    {
        assertionFailures = 0;

        std::cout << "\n[ RUN      ] "
                  << test.name << '\n';

        try
        {
            if (test.run())
            {
                std::cout << "[       OK ] "
                          << test.name << '\n';
                ++passed;
            }
            else
            {
                std::cout << "[  FAILED  ] "
                          << test.name << '\n';
                ++failed;
            }
        }
        catch (const std::exception& e)
        {
            std::cout << "[  EXCEPTION ] "
                      << test.name << ": "
                      << e.what() << '\n';
            ++failed;
        }
    }

    std::cout << "\n============================\n";
    std::cout << "Tests passed: " << passed << '\n';
    std::cout << "Tests failed: " << failed << '\n';
    std::cout << "============================\n";

    return failed == 0 ? 0 : 1;
}


/**
 * 
#include "indexer.hpp"
#include "database.hpp"

#include <zlib.h>

#include <iostream>
#include <string>
#include <vector>
#include <functional>
#include <stdexcept>
#include <algorithm>

// ============================================================
// ASSERTION HELPERS
// ============================================================

int assertionFailures = 0;

#define REQUIRE(condition)                                      \
    do {                                                        \
        if (!(condition)) {                                     \
            std::cerr << "\n[ASSERTION FAILED] Line "           \
                      << __LINE__ << ": "                       \
                      << #condition << '\n';                    \
            ++assertionFailures;                                \
            return false;                                       \
        }                                                       \
    } while (0)

#define REQUIRE_EQ(actual, expected)                            \
    do {                                                        \
        auto actualValue = (actual);                            \
        auto expectedValue = (expected);                        \
        if (actualValue != expectedValue) {                     \
            std::cerr << "\n[ASSERTION FAILED] Line "           \
                      << __LINE__ << '\n'                       \
                      << "  Expected: " << expectedValue << '\n'\
                      << "  Actual:   " << actualValue << '\n'; \
            ++assertionFailures;                                \
            return false;                                       \
        }                                                       \
    } while (0)

// ============================================================
// TEST STRUCTURE
// ============================================================

struct test_case
{
    std::string name;
    std::function<bool()> run;
};

// ============================================================
// INPUT HELPERS
// ============================================================

// Simulate the compressed HTML received from the crawler/database.
std::string compressHtml(const std::string& html)
{
    uLongf compressedSize =
        compressBound(static_cast<uLong>(html.size()));

    std::string compressed(compressedSize, '\0');

    int result = compress2(
        reinterpret_cast<Bytef*>(compressed.data()),
        &compressedSize,
        reinterpret_cast<const Bytef*>(html.data()),
        static_cast<uLong>(html.size()),
        Z_BEST_SPEED
    );

    if (result != Z_OK)
        throw std::runtime_error("HTML compression failed");

    compressed.resize(compressedSize);

    return compressed;
}

// Build a page_to_index exactly as the indexer would receive it.
page_to_index makePage(
    std::int64_t id,
    const std::string& url,
    const std::string& html,
    const std::string& hash)
{
    page_to_index page;

    page.id = id;
    page.url = url;
    page.html = compressHtml(html);
    page.contentHash = hash;

    return page;
}

// ============================================================
// OUTPUT HELPERS
// ============================================================

// Find a term in the inverted index vector.
const term_entry* findTerm(
    const std::vector<term_entry>& terms,
    const std::string& word)
{
    auto it = std::find_if(
        terms.begin(),
        terms.end(),
        [&](const term_entry& term)
        {
            return term.term == word;
        }
    );

    if (it == terms.end())
        return nullptr;

    return &(*it);
}

// Find a posting for a specific page inside a term.
const posting* findPosting(
    const term_entry& term,
    std::int64_t pageId)
{
    auto it = std::find_if(
        term.postings.begin(),
        term.postings.end(),
        [&](const posting& p)
        {
            return p.page_id == pageId;
        }
    );

    if (it == term.postings.end())
        return nullptr;

    return &(*it);
}

// ============================================================
// TEST 1: SINGLE PAGE PIPELINE
// ============================================================

bool testSinglePagePipeline()
{
    std::cout << "\n[STEP 1] Preparing one compressed HTML page...\n";

    std::vector<page_to_index> inputPages;

    inputPages.push_back(
        makePage(
            1,
            "https://example.com/page1",
            "<html><body><p>Alpha beta alpha</p></body></html>",
            "hash_page_1"
        )
    );

    std::vector<indexed_page> indexedPages;
    std::vector<term_entry> invertedIndex;

    std::cout << "[STEP 2] Running test_index_batch()...\n";

    indexer worker;

    worker.test_index_batch(
        inputPages,
        indexedPages,
        invertedIndex
    );

    std::cout << "[STEP 3] Checking indexed page output...\n";

    // One input page should produce one indexed page.
    REQUIRE_EQ(indexedPages.size(), 1);

    const indexed_page& page = indexedPages[0];

    // Metadata should be preserved.
    REQUIRE_EQ(page.id, 1);
    REQUIRE_EQ(page.url, std::string("https://example.com/page1"));
    REQUIRE_EQ(page.contentHash, std::string("hash_page_1"));

    // alpha, beta, alpha = 3 token occurrences.
    REQUIRE_EQ(page.token_count, 3);

    // Content should be extracted as text, not remain HTML.
    REQUIRE(!page.content.empty());
    REQUIRE(page.content.find("<html") == std::string::npos);
    REQUIRE(page.content.find("Alpha") != std::string::npos);

    std::cout << "[STEP 4] Checking inverted index...\n";

    // Only two unique terms should exist.
    REQUIRE_EQ(invertedIndex.size(), 2);

    const term_entry* alpha = findTerm(invertedIndex, "alpha");
    const term_entry* beta  = findTerm(invertedIndex, "beta");

    REQUIRE(alpha != nullptr);
    REQUIRE(beta != nullptr);

    // alpha occurs twice on page 1.
    REQUIRE_EQ(alpha->postings.size(), 1);

    const posting* alphaPosting = findPosting(*alpha, 1);

    REQUIRE(alphaPosting != nullptr);

    REQUIRE(
        alphaPosting->word_positions ==
        std::vector<std::size_t>({0, 2})
    );

    // beta occurs once on page 1.
    REQUIRE_EQ(beta->postings.size(), 1);

    const posting* betaPosting = findPosting(*beta, 1);

    REQUIRE(betaPosting != nullptr);

    REQUIRE(
        betaPosting->word_positions ==
        std::vector<std::size_t>({1})
    );

    // Character positions and word positions must correspond.
    REQUIRE(
        alphaPosting->char_positions.size() ==
        alphaPosting->word_positions.size()
    );

    REQUIRE(
        betaPosting->char_positions.size() ==
        betaPosting->word_positions.size()
    );

    std::cout << "[STEP 5] Single-page pipeline checks passed.\n";

    return true;
}

// ============================================================
// TEST 2: MULTIPLE PAGES AND POSTING MERGING
// ============================================================

bool testMultiplePagesPipeline()
{
    std::cout << "\n[STEP 1] Preparing two compressed HTML pages...\n";

    std::vector<page_to_index> inputPages{
        makePage(
            1,
            "https://example.com/page1",
            "<html><body><p>Alpha beta alpha</p></body></html>",
            "hash_page_1"
        ),

        makePage(
            2,
            "https://example.com/page2",
            "<html><body><p>Beta gamma</p></body></html>",
            "hash_page_2"
        )
    };

    std::vector<indexed_page> indexedPages;
    std::vector<term_entry> invertedIndex;

    std::cout << "[STEP 2] Running test_index_batch()...\n";

    indexer worker;

    worker.test_index_batch(
        inputPages,
        indexedPages,
        invertedIndex
    );

    std::cout << "[STEP 3] Checking indexed pages...\n";

    REQUIRE_EQ(indexedPages.size(), 2);

    REQUIRE_EQ(indexedPages[0].id, 1);
    REQUIRE_EQ(indexedPages[1].id, 2);

    REQUIRE_EQ(indexedPages[0].token_count, 3);
    REQUIRE_EQ(indexedPages[1].token_count, 2);

    std::cout << "[STEP 4] Checking merged inverted index...\n";

    // Unique terms across both pages:
    // alpha, beta, gamma
    REQUIRE_EQ(invertedIndex.size(), 3);

    const term_entry* alpha = findTerm(invertedIndex, "alpha");
    const term_entry* beta  = findTerm(invertedIndex, "beta");
    const term_entry* gamma = findTerm(invertedIndex, "gamma");

    REQUIRE(alpha != nullptr);
    REQUIRE(beta != nullptr);
    REQUIRE(gamma != nullptr);

    // alpha appears only on page 1.
    REQUIRE_EQ(alpha->postings.size(), 1);

    const posting* alphaPage1 = findPosting(*alpha, 1);

    REQUIRE(alphaPage1 != nullptr);

    REQUIRE(
        alphaPage1->word_positions ==
        std::vector<std::size_t>({0, 2})
    );

    // beta appears on both pages.
    // It should have one posting per page.
    REQUIRE_EQ(beta->postings.size(), 2);

    const posting* betaPage1 = findPosting(*beta, 1);
    const posting* betaPage2 = findPosting(*beta, 2);

    REQUIRE(betaPage1 != nullptr);
    REQUIRE(betaPage2 != nullptr);

    REQUIRE(
        betaPage1->word_positions ==
        std::vector<std::size_t>({1})
    );

    REQUIRE(
        betaPage2->word_positions ==
        std::vector<std::size_t>({0})
    );

    // gamma appears only on page 2.
    REQUIRE_EQ(gamma->postings.size(), 1);

    const posting* gammaPage2 = findPosting(*gamma, 2);

    REQUIRE(gammaPage2 != nullptr);

    REQUIRE(
        gammaPage2->word_positions ==
        std::vector<std::size_t>({1})
    );

    std::cout << "[STEP 5] Multiple-page merging checks passed.\n";

    return true;
}

// ============================================================
// TEST 3: DECOMPRESSION FAILURE
// ============================================================

bool testDecompressionFailure()
{
    std::cout << "\n[STEP 1] Preparing an invalid compressed page...\n";

    page_to_index invalidPage;

    invalidPage.id = 99;
    invalidPage.url = "https://example.com/invalid";
    invalidPage.html = "this is not valid compressed data";
    invalidPage.contentHash = "invalid_hash";

    std::vector<page_to_index> inputPages{
        invalidPage
    };

    std::vector<indexed_page> indexedPages;
    std::vector<term_entry> invertedIndex;

    std::cout << "[STEP 2] Running test_index_batch()...\n";

    indexer worker;

    worker.test_index_batch(
        inputPages,
        indexedPages,
        invertedIndex
    );

    std::cout << "[STEP 3] Checking failure handling...\n";

    // According to the current implementation,
    // failed pages are still added to indexed_pages_vector.
    REQUIRE_EQ(indexedPages.size(), 1);

    REQUIRE_EQ(indexedPages[0].id, 99);
    REQUIRE(indexedPages[0].content.empty());
    REQUIRE_EQ(indexedPages[0].token_count, 0);

    // Failed decompression should not produce any terms.
    REQUIRE(invertedIndex.empty());

    std::cout << "[STEP 4] Decompression failure checks passed.\n";

    return true;
}

// ============================================================
// MAIN
// ============================================================

int main()
{
    std::vector<test_case> tests{
        {
            "Single page pipeline",
            testSinglePagePipeline
        },
        {
            "Multiple pages and posting merging",
            testMultiplePagesPipeline
        },
        {
            "Decompression failure",
            testDecompressionFailure
        }
    };

    int passed = 0;
    int failed = 0;

    for (const auto& test : tests)
    {
        assertionFailures = 0;

        std::cout << "\n[ RUN      ] "
                  << test.name << '\n';

        try
        {
            if (test.run())
            {
                std::cout << "[       OK ] "
                          << test.name << '\n';
                ++passed;
            }
            else
            {
                std::cout << "[  FAILED  ] "
                          << test.name << '\n';
                ++failed;
            }
        }
        catch (const std::exception& e)
        {
            std::cout << "[ EXCEPTION ] "
                      << test.name << ": "
                      << e.what() << '\n';
            ++failed;
        }
    }

    std::cout << "\n================================\n";
    std::cout << "Tests passed: " << passed << '\n';
    std::cout << "Tests failed: " << failed << '\n';
    std::cout << "================================\n";

    return failed == 0 ? 0 : 1;
}

 */