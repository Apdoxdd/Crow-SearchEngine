#include "database.hpp"
#include <SQLiteCpp/SQLiteCpp.h>

#include <iostream>
#include <string>
#include <functional>
#include <vector>
#include <set>
#include <filesystem>
#include <exception>
#include <chrono>
#include <climits>
#include <cstdint>
#include <limits>
#include <utility>

const std::filesystem::path INDEXER_DB_PATH {"tests/db/temp/indexer_tests.db"};
const std::filesystem::path SCHEMA_PATH {"db/schema.sql"};

///////////////////////INDEXER-TESTS HELPERS/////////////////////////////

// Three crawled pages, saved in this order, so their ids are 1, 2, 3.
// IDX_P1 also links to a never-crawled placeholder (id 4).
const html_url IDX_P1 { "https://example.com/idx-p1", "<html>p1</html>", "idx_hash_1" };
const html_url IDX_P2 { "https://example.com/idx-p2", "<html>p2</html>", "idx_hash_2" };
const html_url IDX_P3 { "https://example.com/idx-p3", "<html>p3</html>", "idx_hash_3" };
const std::string IDX_PLACEHOLDER = "https://example.com/idx-placeholder";

///////////////////////SAVE-INDEXED-PAGES HELPERS/////////////////////////////

// The first column of the first row as text, or "" if there is no row.
std::string textScalar(const std::string& sql)
{
    SQLite::Database inspect(INDEXER_DB_PATH.string(), SQLite::OPEN_READONLY);
    SQLite::Statement query(inspect, sql);

    if (!query.executeStep())
        return "";

    return query.getColumn(0).getString();
}

// The first column of the first row as a double.
double realScalar(const std::string& sql)
{
    SQLite::Database inspect(INDEXER_DB_PATH.string(), SQLite::OPEN_READONLY);
    SQLite::Statement query(inspect, sql);
    query.executeStep();
    return query.getColumn(0).getDouble();
}

// One column of the posting of (term, page), e.g. postingField("word_positions", "cat", 1).
std::string postingField(const std::string& column, const std::string& term, std::int64_t pageId)
{
    return textScalar(
        "SELECT p." + column + " FROM postings p JOIN tokens t ON t.id = p.token_id "
        "WHERE t.term = '" + term + "' AND p.page_id = " + std::to_string(pageId) + ";"
    );
}

double postingWeight(const std::string& term, std::int64_t pageId)
{
    return realScalar(
        "SELECT p.weight FROM postings p JOIN tokens t ON t.id = p.token_id "
        "WHERE t.term = '" + term + "' AND p.page_id = " + std::to_string(pageId) + ";"
    );
}

// What the indexer hands to saveIndexedPages for a page it read with the hash of 'source'.
indexed_page makeIndexed(
    std::int64_t id,
    const html_url& source,
    const std::string& content = "alpha beta gamma",
    int tokenCount = 3,
    double l2Norm = 1.0)
{
    indexed_page page;
    page.id = id;
    page.url = source.url;
    page.contentHash = source.contentHash;
    page.token_count = tokenCount;
    page.l2_norm = l2Norm;
    page.content = content;
    return page;
}

posting makePosting(
    std::int64_t pageId,
    double weight,
    std::vector<size_t> words,
    std::vector<size_t> chars,
    int title = 0, int h1 = 0, int h2 = 0)
{
    posting p;
    p.page_id = pageId;
    p.weight = weight;
    p.word_positions = std::move(words);
    p.char_positions = std::move(chars);
    p.title_count = title;
    p.h1_count = h1;
    p.h2_count = h2;
    return p;
}

term_entry makeTerm(const std::string& term, std::vector<posting> postings)
{
    term_entry entry;
    entry.term = term;
    entry.postings = std::move(postings);
    return entry;
}

// Returns the query plan text of a statement saveIndexedPages runs.
std::string planOf(const std::string& sql)
{
    SQLite::Database inspect(INDEXER_DB_PATH.string(), SQLite::OPEN_READONLY);
    SQLite::Statement plan(inspect, "EXPLAIN QUERY PLAN " + sql);

    std::string text;

    while (plan.executeStep())
        text += plan.getColumn(3).getString() + "\n";

    return text;
}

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

// Saves P1, P2, P3 (pending for indexing) and one never-crawled placeholder.
bool seedPages(database& d)
{
    const page_links links { IDX_P1.url, { IDX_PLACEHOLDER } };

    return d.saveCrawledPages({IDX_P1, IDX_P2, IDX_P3}, {links});
}

// The urls of a result, in order.
std::vector<std::string> urlsOf(const std::vector<page_to_index>& pages)
{
    std::vector<std::string> urls;

    for (const auto& page : pages)
        urls.push_back(page.url);

    return urls;
}

// Runs raw SQL on the indexer test database through a separate connection.
void execIndexerSql(const std::string& sql)
{
    SQLite::Database other(INDEXER_DB_PATH.string(), SQLite::OPEN_READWRITE);
    other.exec(sql);
}

// Reads one integer from the indexer test database.
int scalar(const std::string& sql)
{
    SQLite::Database inspect(INDEXER_DB_PATH.string(), SQLite::OPEN_READONLY);
    SQLite::Statement query(inspect, sql);
    query.executeStep();
    return query.getColumn(0).getInt();
}

// frontier id of a url, or -1 if the url doesn't exist.
std::int64_t getFrontierId(const std::string& url)
{
    SQLite::Database inspect(INDEXER_DB_PATH.string(), SQLite::OPEN_READONLY);
    SQLite::Statement query(inspect, "SELECT id FROM frontier WHERE url = ?;");
    query.bind(1, url);

    if (!query.executeStep())
        return -1;

    return query.getColumn(0).getInt64();
}

// Simulates the indexer marking a page without any check.
void setIndexed(const std::string& url, int value)
{
    SQLite::Database writer(INDEXER_DB_PATH.string(), SQLite::OPEN_READWRITE);
    SQLite::Statement update(writer, "UPDATE frontier SET isIndexed = ? WHERE url = ?;");
    update.bind(1, value);
    update.bind(2, url);
    update.exec();
}

// The indexer's stale-checked update: it only marks the page if the content is
// still the version that was read. Returns 1 if marked, 0 if the page changed.
int markIndexedIfUnchanged(SQLite::Database& idx, const std::string& url, const std::string& hash)
{
    SQLite::Statement guarded(
        idx,
        "UPDATE frontier SET isIndexed = 1 "
        "WHERE url = ?1 AND contentHash = ?2 AND isCrawled = 1;"
    );

    guarded.bind(1, url);
    guarded.bind(2, hash.data(), static_cast<int>(hash.size()));   // BLOB, like the column

    return guarded.exec();
}

// Returns the query plan text of the exact query getPagesToIndex() runs.
std::string getIndexerPlan()
{
    SQLite::Database inspect(INDEXER_DB_PATH.string(), SQLite::OPEN_READONLY);

    // must match the SQL inside getPagesToIndex()
        SQLite::Statement plan(
        inspect,
        "EXPLAIN QUERY PLAN "
        "SELECT id, url, html, contentHash FROM frontier "
        "WHERE isCrawled = 1 AND isIndexed = 0 "
        " AND html IS NOT NULL AND contentHash IS NOT NULL "
        "ORDER BY id "
        "LIMIT 100;"
    );

    std::string text;

    while (plan.executeStep())
        text += plan.getColumn(3).getString() + "\n";

    return text;
}

////////////////////////////MAIN////////////////////////////////////

int main()
{
    // Create the temporary database directory if necessary.
    std::filesystem::create_directories(
        INDEXER_DB_PATH.parent_path()
    );

    std::vector<test_case> tests;

    int passed = 0;
    int failed = 0;

    // ========================================================
// saveIndexedPages
// ========================================================

// The normal case: every table gets exactly what the indexer sent.
// pages (url, token_count, l2_norm, content), tokens (one row per term), postings
// (weight, the three counts, both position lists as comma separated text) and
// the frontier rows (indexed, html dropped, hash kept). Page 3 is untouched.
tests.push_back({
    "saveIndexedPages: saves pages, tokens and postings",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        const std::vector<indexed_page> pages {
            makeIndexed(1, IDX_P1, "the cat sat", 3, 2.5),
            makeIndexed(2, IDX_P2, "cat cat", 2, 0.0)
        };

        const std::vector<term_entry> terms {
            makeTerm("cat", {
                makePosting(1, 0.5, {1}, {4}, 1, 0, 2),
                makePosting(2, 1.0, {0, 1}, {0, 4})
            }),
            makeTerm("sat", { makePosting(1, 0.25, {2}, {8}) })
        };

        if (!q.saveIndexedPages(pages, terms))
            return false;

        return
            scalar("SELECT COUNT(*) FROM pages;") == 2 &&
            scalar("SELECT COUNT(*) FROM tokens;") == 2 &&
            scalar("SELECT COUNT(*) FROM postings;") == 3 &&

            textScalar("SELECT url FROM pages WHERE id = 1;") == IDX_P1.url &&
            textScalar("SELECT content FROM pages WHERE id = 1;") == "the cat sat" &&
            scalar("SELECT token_count FROM pages WHERE id = 1;") == 3 &&
            scalar("SELECT token_count FROM pages WHERE id = 2;") == 2 &&
            realScalar("SELECT l2_norm FROM pages WHERE id = 1;") == 2.5 &&
            realScalar("SELECT l2_norm FROM pages WHERE id = 2;") == 0.0 &&

            postingField("word_positions", "cat", 1) == "1" &&
            postingField("char_positions", "cat", 1) == "4" &&
            postingField("word_positions", "cat", 2) == "0,1" &&
            postingField("char_positions", "cat", 2) == "0,4" &&
            postingField("word_positions", "sat", 1) == "2" &&

            postingField("title_count", "cat", 1) == "1" &&
            postingField("h1_count", "cat", 1) == "0" &&
            postingField("h2_count", "cat", 1) == "2" &&
            postingWeight("cat", 1) == 0.5 &&
            postingWeight("cat", 2) == 1.0 &&
            postingWeight("sat", 1) == 0.25 &&

            // frontier: indexed, html gone, hash kept (dedup and the guard need it)
            scalar("SELECT COUNT(*) FROM frontier WHERE id IN (1, 2) AND isIndexed = 1;") == 2 &&
            scalar("SELECT COUNT(*) FROM frontier WHERE id IN (1, 2) AND html IS NULL;") == 2 &&
            textScalar("SELECT contentHash FROM frontier WHERE id = 1;") == IDX_P1.contentHash &&

            // page 3 was not part of the batch: still waiting, html still there
            scalar("SELECT isIndexed FROM frontier WHERE id = 3;") == 0 &&
            scalar("SELECT html IS NULL FROM frontier WHERE id = 3;") == 0;
    }
});

// After a save the saved pages are out of the queue and only the rest comes back.
tests.push_back({
    "saveIndexedPages: saved pages leave the index queue",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        if (!q.saveIndexedPages({ makeIndexed(1, IDX_P1), makeIndexed(2, IDX_P2) },
                                { makeTerm("cat", { makePosting(1, 0.5, {0}, {0}) }) }))
            return false;

        std::vector<page_to_index> pages;

        return
            q.getPagesToIndex(10, pages) &&
            urlsOf(pages) == std::vector<std::string>{IDX_P3.url};
    }
});

// An empty batch is a successful no-op.
tests.push_back({
    "saveIndexedPages: empty batch returns true",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        return
            q.saveIndexedPages({}, {}) &&
            q.saveIndexedPages({}, { makeTerm("cat", { makePosting(1, 0.5, {0}, {0}) }) }) &&
            scalar("SELECT COUNT(*) FROM pages;") == 0 &&
            scalar("SELECT COUNT(*) FROM tokens;") == 0;
    }
});

// weight is stored exactly as the indexer gave it: 0, a fraction and a value
// above 1 are all fine (the schema only asks for weight >= 0).
tests.push_back({
    "saveIndexedPages: weight is stored as given (0, fraction, above 1)",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        const std::vector<term_entry> terms {
            makeTerm("zero",  { makePosting(1, 0.0,  {0}, {0}) }),
            makeTerm("small", { makePosting(1, 0.001, {1}, {5}) }),
            makeTerm("big",   { makePosting(1, 7.5,  {2}, {9}) })
        };

        return
            q.saveIndexedPages({ makeIndexed(1, IDX_P1) }, terms) &&
            postingWeight("zero", 1) == 0.0 &&
            postingWeight("small", 1) == 0.001 &&
            postingWeight("big", 1) == 7.5;
    }
});

// Positions are saved in the order the indexer gave them: the db no longer
// demands ascending lists, and repeated numbers are kept as they are.
tests.push_back({
    "saveIndexedPages: positions are saved as given, order is not checked",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        const std::vector<term_entry> terms {
            makeTerm("cat", { makePosting(1, 0.5, {5, 2, 9, 2}, {30, 10, 60, 10}) })
        };

        return
            q.saveIndexedPages({ makeIndexed(1, IDX_P1) }, terms) &&
            postingField("word_positions", "cat", 1) == "5,2,9,2" &&
            postingField("char_positions", "cat", 1) == "30,10,60,10";
    }
});

// size_t positions: 0 and the biggest possible value (20 digits) are written
// without being cut (this guards the size of the to_chars buffer in joinInts).
tests.push_back({
    "saveIndexedPages: extreme size_t positions round trip",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        const size_t biggest = std::numeric_limits<size_t>::max();

        const std::vector<term_entry> terms {
            makeTerm("cat", { makePosting(1, 0.5, {0, biggest}, {7, biggest}) })
        };

        return
            q.saveIndexedPages({ makeIndexed(1, IDX_P1) }, terms) &&
            postingField("word_positions", "cat", 1) == "0,18446744073709551615" &&
            postingField("char_positions", "cat", 1) == "7,18446744073709551615";
    }
});

// A page that was re-crawled while the indexer worked: its old hash no longer
// matches, so nothing of it is saved (no page row, no postings, and no empty
// token left behind), the page stays queued with its NEW content, and the call
// still returns true. The other page of the batch is saved normally.
tests.push_back({
    "saveIndexedPages: stale page is skipped silently, others are saved",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        // the crawler re-crawls page 2 after the indexer read it
        const html_url v2 { IDX_P2.url, "<html>p2 v2</html>", "idx_hash_2_v2" };

        if (!q.saveCrawledPages({v2}, {}))
            return false;

        const std::vector<term_entry> terms {
            makeTerm("shared",  { makePosting(1, 0.5, {0}, {0}), makePosting(2, 0.5, {0}, {0}) }),
            makeTerm("onlystale", { makePosting(2, 0.5, {1}, {3}) })
        };

        // page 2 still carries the OLD hash
        if (!q.saveIndexedPages({ makeIndexed(1, IDX_P1), makeIndexed(2, IDX_P2) }, terms))
            return false;

        return
            scalar("SELECT COUNT(*) FROM pages;") == 1 &&
            scalar("SELECT COUNT(*) FROM pages WHERE id = 2;") == 0 &&
            scalar("SELECT COUNT(*) FROM postings WHERE page_id = 2;") == 0 &&
            scalar("SELECT COUNT(*) FROM postings;") == 1 &&

            // "onlystale" had no saved posting, so it must not create a token
            scalar("SELECT COUNT(*) FROM tokens;") == 1 &&
            scalar("SELECT COUNT(*) FROM tokens WHERE term = 'onlystale';") == 0 &&

            // page 2 is still waiting, with the new content and hash
            scalar("SELECT isIndexed FROM frontier WHERE id = 2;") == 0 &&
            textScalar("SELECT html FROM frontier WHERE id = 2;") == v2.html &&
            textScalar("SELECT contentHash FROM frontier WHERE id = 2;") == v2.contentHash;
    }
});
// One bad posting (the two position lists differ in length) skips ITS page only.
// The page stays queued, nothing of it is written, and no token is created for
// a term whose only saved page would have been the bad one.
tests.push_back({
    "saveIndexedPages: one malformed posting skips only its page",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        const std::vector<term_entry> terms {
            makeTerm("cat", {
                makePosting(1, 0.5, {1, 2}, {3}),     // lengths differ: page 1 is condemned
                makePosting(2, 0.5, {0}, {0})
            }),
            makeTerm("onlybad", { makePosting(1, 0.5, {4}, {9}) })
        };

        if (!q.saveIndexedPages({ makeIndexed(1, IDX_P1), makeIndexed(2, IDX_P2) }, terms))
            return false;

        return
            scalar("SELECT COUNT(*) FROM pages;") == 1 &&
            scalar("SELECT COUNT(*) FROM pages WHERE id = 2;") == 1 &&
            scalar("SELECT isIndexed FROM frontier WHERE id = 1;") == 0 &&
            scalar("SELECT html IS NULL FROM frontier WHERE id = 1;") == 0 &&
            scalar("SELECT isIndexed FROM frontier WHERE id = 2;") == 1 &&
            scalar("SELECT COUNT(*) FROM postings;") == 1 &&
            scalar("SELECT COUNT(*) FROM tokens;") == 1;
    }
});

// A posting with no positions, a negative / NaN / infinite weight, a negative
// count, or an empty term is malformed too: each condemns its page.
tests.push_back({
    "saveIndexedPages: bad weight, counts, empty positions or empty term skip the page",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        constexpr int COUNT = 6;

        std::vector<html_url> crawled;

        for (int i = 0; i < COUNT; ++i)
        {
            crawled.push_back({
                "https://example.com/idx-bad-" + std::to_string(i),
                "<html>bad " + std::to_string(i) + "</html>",
                "idx_bad_hash_" + std::to_string(i)
            });
        }

        if (!q.saveCrawledPages(crawled, {}))
            return false;

        const double nan = std::numeric_limits<double>::quiet_NaN();
        const double inf = std::numeric_limits<double>::infinity();

        std::vector<indexed_page> pages;

        for (int i = 0; i < COUNT; ++i)
            pages.push_back(makeIndexed(i + 1, crawled[i]));

        const std::vector<term_entry> terms {
            makeTerm("nan",      { makePosting(1, nan,  {0}, {0}) }),
            makeTerm("inf",      { makePosting(2, inf,  {0}, {0}) }),
            makeTerm("negative", { makePosting(3, -0.5, {0}, {0}) }),
            makeTerm("nopos",    { makePosting(4, 0.5,  {},  {}) }),
            makeTerm("negcount", { makePosting(5, 0.5,  {0}, {0}, -1) }),
            makeTerm("",         { makePosting(6, 0.5,  {0}, {0}) })
        };

        return
            q.saveIndexedPages(pages, terms) &&
            scalar("SELECT COUNT(*) FROM pages;") == 0 &&
            scalar("SELECT COUNT(*) FROM tokens;") == 0 &&
            scalar("SELECT COUNT(*) FROM postings;") == 0 &&
            scalar("SELECT COUNT(*) FROM frontier WHERE isIndexed = 0;") == COUNT;
    }
});

// l2_norm must be a real number >= 0. NaN would be stored as NULL by sqlite
// without any error, inf and negative values would poison the query engine, so
// each of them skips its page (it stays queued). 0 is fine: a page with no
// tokens has no weights.
tests.push_back({
    "saveIndexedPages: NaN, inf and negative l2_norm skip the page, 0 is accepted",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        constexpr int COUNT = 4;

        std::vector<html_url> crawled;

        for (int i = 0; i < COUNT; ++i)
        {
            crawled.push_back({
                "https://example.com/idx-l2-" + std::to_string(i),
                "<html>l2 " + std::to_string(i) + "</html>",
                "idx_l2_hash_" + std::to_string(i)
            });
        }

        if (!q.saveCrawledPages(crawled, {}))
            return false;

        const double nan = std::numeric_limits<double>::quiet_NaN();
        const double inf = std::numeric_limits<double>::infinity();

        const std::vector<indexed_page> pages {
            makeIndexed(1, crawled[0], "x", 1, nan),
            makeIndexed(2, crawled[1], "x", 1, inf),
            makeIndexed(3, crawled[2], "x", 1, -0.5),
            makeIndexed(4, crawled[3], "x", 1, 0.0)
        };

        const std::vector<term_entry> terms {
            makeTerm("x", {
                makePosting(1, 0.5, {0}, {0}),
                makePosting(2, 0.5, {0}, {0}),
                makePosting(3, 0.5, {0}, {0}),
                makePosting(4, 0.5, {0}, {0})
            })
        };

        return
            q.saveIndexedPages(pages, terms) &&
            scalar("SELECT COUNT(*) FROM pages;") == 1 &&
            scalar("SELECT COUNT(*) FROM pages WHERE id = 4 AND l2_norm = 0;") == 1 &&
            scalar("SELECT COUNT(*) FROM pages WHERE l2_norm IS NULL;") == 0 &&
            scalar("SELECT COUNT(*) FROM postings;") == 1 &&
            scalar("SELECT COUNT(*) FROM frontier WHERE id IN (1, 2, 3) AND isIndexed = 0;") == 3 &&
            scalar("SELECT isIndexed FROM frontier WHERE id = 4;") == 1;
    }
});

// A page without an id, url or hash can't be saved (the guard needs them):
// it is skipped, the rest of the batch is saved. The negativeCount entry shares
// its id with the good one: it must be skipped too, not slip through (this is the
// test that found the missing isUsablePage check in the save loop).
tests.push_back({
    "saveIndexedPages: invalid pages are skipped, valid ones saved",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        indexed_page noHash = makeIndexed(1, IDX_P1);
        noHash.contentHash.clear();

        indexed_page noUrl = makeIndexed(2, IDX_P2);
        noUrl.url.clear();

        indexed_page noId = makeIndexed(0, IDX_P3);

        indexed_page negativeCount = makeIndexed(3, IDX_P3);
        negativeCount.token_count = -1;

        const indexed_page good = makeIndexed(3, IDX_P3);

        const std::vector<term_entry> terms {
            makeTerm("cat", {
                makePosting(1, 0.5, {0}, {0}),
                makePosting(2, 0.5, {0}, {0}),
                makePosting(3, 0.5, {0}, {0})
            })
        };

        return
            q.saveIndexedPages({ noHash, noUrl, noId, negativeCount, good }, terms) &&
            scalar("SELECT COUNT(*) FROM pages;") == 1 &&
            scalar("SELECT COUNT(*) FROM pages WHERE id = 3;") == 1 &&
            scalar("SELECT COUNT(*) FROM postings;") == 1 &&
            scalar("SELECT COUNT(*) FROM frontier WHERE isIndexed = 1;") == 1;
    }
});

// A posting of a page that is not in the batch is ignored; if that was the only
// posting of its term, no token row is created for it.
tests.push_back({
    "saveIndexedPages: postings of pages outside the batch are ignored",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        const std::vector<term_entry> terms {
            makeTerm("cat",   { makePosting(1, 0.5, {0}, {0}), makePosting(99, 0.5, {0}, {0}) }),
            makeTerm("stray", { makePosting(99, 0.5, {0}, {0}) })
        };

        return
            q.saveIndexedPages({ makeIndexed(1, IDX_P1) }, terms) &&
            scalar("SELECT COUNT(*) FROM pages;") == 1 &&
            scalar("SELECT COUNT(*) FROM postings;") == 1 &&
            scalar("SELECT COUNT(*) FROM tokens;") == 1 &&
            scalar("SELECT COUNT(*) FROM tokens WHERE term = 'stray';") == 0;
    }
});

// A term that already exists is reused by later batches: same id, one row.
tests.push_back({
    "saveIndexedPages: existing tokens are reused across batches",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        if (!q.saveIndexedPages({ makeIndexed(1, IDX_P1) },
                                { makeTerm("cat", { makePosting(1, 0.5, {0}, {0}) }) }))
            return false;

        const int firstId = scalar("SELECT id FROM tokens WHERE term = 'cat';");

        if (!q.saveIndexedPages({ makeIndexed(2, IDX_P2) },
                                { makeTerm("cat", { makePosting(2, 0.5, {3}, {9}) }),
                                  makeTerm("dog", { makePosting(2, 0.5, {4}, {14}) }) }))
            return false;

        return
            scalar("SELECT COUNT(*) FROM tokens WHERE term = 'cat';") == 1 &&
            scalar("SELECT id FROM tokens WHERE term = 'cat';") == firstId &&
            scalar("SELECT COUNT(*) FROM tokens;") == 2 &&
            scalar("SELECT COUNT(*) FROM postings WHERE token_id = " + std::to_string(firstId) + ";") == 2;
    }
});

// The same (term, page) pair twice in ONE term_entry must not fail the batch:
// the first posting is kept, the second is ignored, everything else is saved.
tests.push_back({
    "saveIndexedPages: duplicate (term, page) in one entry is ignored, first kept",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        const std::vector<term_entry> terms {
            makeTerm("cat", {
                makePosting(1, 0.9, {0}, {0}),
                makePosting(1, 0.1, {7}, {9})      // same pair again
            }),
            makeTerm("dog", { makePosting(1, 0.5, {1}, {4}) })
        };

        return
            q.saveIndexedPages({ makeIndexed(1, IDX_P1), makeIndexed(2, IDX_P2) }, terms) &&
            scalar("SELECT COUNT(*) FROM postings;") == 2 &&
            postingWeight("cat", 1) == 0.9 &&
            postingField("word_positions", "cat", 1) == "0" &&
            postingField("char_positions", "cat", 1) == "0" &&
            postingField("word_positions", "dog", 1) == "1" &&
            scalar("SELECT COUNT(*) FROM pages;") == 2 &&
            scalar("SELECT COUNT(*) FROM frontier WHERE isIndexed = 1;") == 2;
    }
});

// The same term sent in two entries gives the same pair twice as well: the
// second entry's posting for that page is ignored, its other pages are kept.
tests.push_back({
    "saveIndexedPages: same term in two entries is merged, duplicates ignored",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        const std::vector<term_entry> terms {
            makeTerm("cat", { makePosting(1, 0.9, {0}, {0}) }),
            makeTerm("cat", { makePosting(1, 0.1, {7}, {9}), makePosting(2, 0.4, {2}, {6}) })
        };

        return
            q.saveIndexedPages({ makeIndexed(1, IDX_P1), makeIndexed(2, IDX_P2) }, terms) &&
            scalar("SELECT COUNT(*) FROM tokens;") == 1 &&
            scalar("SELECT COUNT(*) FROM postings;") == 2 &&
            postingWeight("cat", 1) == 0.9 &&
            postingWeight("cat", 2) == 0.4;
    }
});

// Saving the same batch twice: the second call finds the pages already indexed
// (the guard matches nothing), writes nothing and still returns true.
tests.push_back({
    "saveIndexedPages: saving the same batch twice changes nothing",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        const std::vector<indexed_page> pages { makeIndexed(1, IDX_P1) };
        const std::vector<term_entry> terms {
            makeTerm("cat", { makePosting(1, 0.5, {0}, {0}) })
        };

        return
            q.saveIndexedPages(pages, terms) &&
            q.saveIndexedPages(pages, terms) &&
            scalar("SELECT COUNT(*) FROM pages;") == 1 &&
            scalar("SELECT COUNT(*) FROM tokens;") == 1 &&
            scalar("SELECT COUNT(*) FROM postings;") == 1;
    }
});

// A leftover pages row for the same id (only from manual edits) is replaced,
// and its old postings go with it. Without that the insert would hit the
// primary key and the same batch would fail on every retry.
tests.push_back({
    "saveIndexedPages: a leftover pages row and its postings are replaced",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        execIndexerSql(
            "INSERT INTO pages (id, url, token_count, content) VALUES (1, 'old', 9, 'old text');"
            "INSERT INTO tokens (term) VALUES ('old');"
            "INSERT INTO postings (token_id, page_id, weight, word_positions, char_positions) "
            "VALUES (1, 1, 0.5, '0', '0');"
        );

        return
            q.saveIndexedPages({ makeIndexed(1, IDX_P1, "new text", 2) },
                               { makeTerm("new", { makePosting(1, 0.5, {0}, {0}) }) }) &&
            textScalar("SELECT content FROM pages WHERE id = 1;") == "new text" &&
            scalar("SELECT token_count FROM pages WHERE id = 1;") == 2 &&
            scalar("SELECT COUNT(*) FROM postings;") == 1 &&
            postingField("word_positions", "new", 1) == "0";
    }
});

// content is bound without a copy and may hold NUL bytes: all of it must be
// stored. A page with zero tokens (empty content, no terms) is legitimate too.
tests.push_back({
    "saveIndexedPages: NUL bytes in content and a zero-token page",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        std::string content = "before";
        content.push_back('\0');
        content += "after";

        return
            q.saveIndexedPages({ makeIndexed(1, IDX_P1, content, 2),
                                 makeIndexed(2, IDX_P2, "", 0) }, {}) &&
            scalar("SELECT length(CAST(content AS BLOB)) FROM pages WHERE id = 1;")
                == static_cast<int>(content.size()) &&
            textScalar("SELECT content FROM pages WHERE id = 1;") == content &&
            scalar("SELECT COUNT(*) FROM pages WHERE id = 2 AND content = '' AND token_count = 0;") == 1 &&
            scalar("SELECT COUNT(*) FROM frontier WHERE isIndexed = 1;") == 2 &&
            scalar("SELECT COUNT(*) FROM tokens;") == 0;
    }
});

// A real database error rolls the WHOLE batch back and returns false. A trigger
// makes the posting insert fail AFTER the page row was written and the frontier
// row was marked, so this proves those two are undone as well. Afterwards the
// connection still works: with the trigger gone the same batch goes through.
tests.push_back({
    "saveIndexedPages: database error rolls the whole batch back",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        execIndexerSql(
            "CREATE TRIGGER boom BEFORE INSERT ON postings "
            "BEGIN SELECT RAISE(ABORT, 'boom'); END;"
        );

        const std::vector<indexed_page> pages { makeIndexed(1, IDX_P1), makeIndexed(2, IDX_P2) };
        const std::vector<term_entry> terms {
            makeTerm("cat", { makePosting(1, 0.5, {0}, {0}), makePosting(2, 0.5, {0}, {0}) })
        };

        if (q.saveIndexedPages(pages, terms))
            return false;

        const bool rolledBack =
            scalar("SELECT COUNT(*) FROM pages;") == 0 &&
            scalar("SELECT COUNT(*) FROM tokens;") == 0 &&
            scalar("SELECT COUNT(*) FROM postings;") == 0 &&
            scalar("SELECT COUNT(*) FROM frontier WHERE isIndexed = 1;") == 0 &&
            scalar("SELECT COUNT(*) FROM frontier WHERE html IS NULL;") == 1;   // only the placeholder

        if (!rolledBack)
            return false;

        execIndexerSql("DROP TRIGGER boom;");

        return
            q.saveIndexedPages(pages, terms) &&
            scalar("SELECT COUNT(*) FROM pages;") == 2 &&
            scalar("SELECT COUNT(*) FROM postings;") == 2;
    }
});

// The whole life of a page: indexed, re-crawled with new content (the old page
// row and postings are removed by saveCrawledPages), handed out again by
// getPagesToIndex with the new hash, and indexed again with new postings.
tests.push_back({
    "saveIndexedPages: a re-crawled page can be indexed again",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        if (!q.saveIndexedPages({ makeIndexed(1, IDX_P1, "old words", 2) },
                                { makeTerm("old", { makePosting(1, 0.5, {0}, {0}) }) }))
            return false;

        const html_url v2 { IDX_P1.url, "<html>p1 v2</html>", "idx_hash_1_v2" };

        if (!q.saveCrawledPages({v2}, {}))
            return false;

        if (scalar("SELECT COUNT(*) FROM pages;") != 0 ||
            scalar("SELECT COUNT(*) FROM postings;") != 0)
            return false;

        std::vector<page_to_index> pages;

        if (!q.getPagesToIndex(10, pages) || pages.empty() || pages[0].id != 1)
            return false;

        if (pages[0].contentHash != v2.contentHash)
            return false;

        return
            q.saveIndexedPages({ makeIndexed(1, v2, "new words", 2) },
                               { makeTerm("new", { makePosting(1, 0.5, {0}, {0}) }) }) &&
            textScalar("SELECT content FROM pages WHERE id = 1;") == "new words" &&
            scalar("SELECT COUNT(*) FROM postings;") == 1 &&
            postingField("word_positions", "new", 1) == "0" &&
            scalar("SELECT isIndexed FROM frontier WHERE id = 1;") == 1;
    }
});

// The crawler commits a new page between the indexer's read and its save. The
// save still works and the new page just waits for the next round.
tests.push_back({
    "saveIndexedPages: a crawler commit in between does not matter",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database crawler(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());
        database indexer(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(crawler))
            return false;

        std::vector<page_to_index> pages;

        if (!indexer.getPagesToIndex(10, pages) || pages.size() != 3)
            return false;

        const html_url later { "https://example.com/idx-later", "<html>later</html>", "idx_hash_later" };

        if (!crawler.saveCrawledPages({later}, {}))
            return false;

        std::vector<indexed_page> done;

        for (const auto& page : pages)
        {
            indexed_page p;
            p.id = page.id;
            p.url = page.url;
            p.contentHash = page.contentHash;
            p.token_count = 1;
            p.content = "word";
            done.push_back(p);
        }

        if (!indexer.saveIndexedPages(done,
                { makeTerm("word", { makePosting(1, 0.5, {0}, {0}),
                                     makePosting(2, 0.5, {0}, {0}),
                                     makePosting(3, 0.5, {0}, {0}) }) }))
            return false;

        std::vector<page_to_index> next;

        return
            indexer.getPagesToIndex(10, next) &&
            urlsOf(next) == std::vector<std::string>{later.url};
    }
});

// Guards the optimization: the frontier guard goes straight to the row (by its
// primary key or the unique hash index), and a token lookup uses the unique
// index on term (no scan). These are copies of the SQL in saveIndexedPages,
// keep them in sync.
tests.push_back({
    "saveIndexedPages: query plans use the primary key and the term index",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        const std::string guard = planOf(
            "UPDATE frontier SET isIndexed = 1, html = NULL "
            "WHERE id = ?1 AND contentHash = ?2 AND isCrawled = 1 AND isIndexed = 0;"
        );

        const std::string token = planOf("SELECT id FROM tokens WHERE term = ?;");

        // sqlite prints "USING COVERING INDEX" for the token lookup, so only the
        // index name is looked for
        return
            (guard.find("PRIMARY KEY") != std::string::npos ||
             guard.find("idx_frontier_contenthash") != std::string::npos) &&
            guard.find("SCAN") == std::string::npos &&
            token.find("SEARCH") != std::string::npos &&
            token.find("sqlite_autoindex_tokens") != std::string::npos &&
            token.find("SCAN") == std::string::npos;
    }
});

// Scale: 100 pages with 1,500 distinct terms each (150,000 postings, 20,000-term
// vocabulary) in ONE call. The time is how long the crawler's writes would wait
// on the lock, so it is printed.
tests.push_back({
    "saveIndexedPages: 100 pages and 150000 postings in one batch",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        constexpr int PAGES = 100;
        constexpr int TERMS_PER_PAGE = 1500;
        constexpr int VOCABULARY = 20'000;

        std::vector<html_url> crawled;

        for (int i = 0; i < PAGES; ++i)
        {
            crawled.push_back({
                "https://example.com/idx-scale-" + std::to_string(i),
                "<html>scale " + std::to_string(i) + "</html>",
                "idx_scale_hash_" + std::to_string(i)
            });
        }

        if (!q.saveCrawledPages(crawled, {}))
            return false;

        std::vector<indexed_page> pages;

        for (int i = 0; i < PAGES; ++i)
            pages.push_back(makeIndexed(i + 1, crawled[i], std::string(5000, 'x'), TERMS_PER_PAGE));

        // term t of the vocabulary gets a posting from every page that picks it;
        // 13 and 20000 share no factor, so a page never picks the same term twice
        std::vector<term_entry> terms(VOCABULARY);

        for (int t = 0; t < VOCABULARY; ++t)
            terms[t].term = "term" + std::to_string(t);

        std::set<int> used;

        for (int i = 0; i < PAGES; ++i)
        {
            for (int k = 0; k < TERMS_PER_PAGE; ++k)
            {
                const int t = (i * 37 + k * 13) % VOCABULARY;
                const size_t k2 = static_cast<size_t>(k);

                terms[t].postings.push_back(
                    makePosting(i + 1, 0.001 * (k + 1), {k2, k2 + 1500}, {k2 * 6, k2 * 6 + 9000}));

                used.insert(t);
            }
        }

        const auto start = std::chrono::steady_clock::now();

        if (!q.saveIndexedPages(pages, terms))
            return false;

        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start
            ).count();

        std::cout << "    Saved " << PAGES << " pages and "
                  << PAGES * TERMS_PER_PAGE << " postings in " << elapsed << " ms\n";

        return
            scalar("SELECT COUNT(*) FROM pages;") == PAGES &&
            scalar("SELECT COUNT(*) FROM postings;") == PAGES * TERMS_PER_PAGE &&
            scalar("SELECT COUNT(*) FROM tokens;") == static_cast<int>(used.size()) &&
            scalar("SELECT COUNT(*) FROM frontier WHERE isIndexed = 1;") == PAGES &&
            elapsed < 10'000;
    }
});


// Only crawled, not-yet-indexed pages come back, lowest id first.
// The never-crawled placeholder is not among them.
tests.push_back({
    "getPagesToIndex: returns pending pages in id order",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        std::vector<page_to_index> pages;

        return
            q.getPagesToIndex(10, pages) &&
            urlsOf(pages) == std::vector<std::string>{IDX_P1.url, IDX_P2.url, IDX_P3.url};
    }
});

// Every field of a returned page matches what is stored in frontier:
// id, url, html and contentHash (this catches a wrong column index).
tests.push_back({
    "getPagesToIndex: fields match the stored rows",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        std::vector<page_to_index> pages;

        if (!q.getPagesToIndex(10, pages) || pages.size() != 3)
            return false;

        const html_url expected[3] = { IDX_P1, IDX_P2, IDX_P3 };

        for (int i = 0; i < 3; ++i)
        {
            if (pages[i].id != getFrontierId(expected[i].url) ||
                pages[i].url != expected[i].url ||
                pages[i].html != expected[i].html ||
                pages[i].contentHash != expected[i].contentHash)
                return false;
        }

        // ids are 1, 2, 3 because the pages were saved in that order
        return pages[0].id == 1 && pages[1].id == 2 && pages[2].id == 3;
    }
});

// Only 'limit' pages come back, and they are the oldest ones.
tests.push_back({
    "getPagesToIndex: respects limit",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        std::vector<page_to_index> pages;

        return
            q.getPagesToIndex(2, pages) &&
            urlsOf(pages) == std::vector<std::string>{IDX_P1.url, IDX_P2.url};
    }
});

// limit of 1 returns exactly the oldest pending page.
tests.push_back({
    "getPagesToIndex: limit of one",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        std::vector<page_to_index> pages;

        return
            q.getPagesToIndex(1, pages) &&
            urlsOf(pages) == std::vector<std::string>{IDX_P1.url};
    }
});

// A limit bigger than the queue returns the whole queue, not an error.
// INT_MAX also proves the capped reserve() doesn't allocate for the limit.
tests.push_back({
    "getPagesToIndex: limit larger than the queue",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        std::vector<page_to_index> pages;

        if (!q.getPagesToIndex(1000, pages) || pages.size() != 3)
            return false;

        return
            q.getPagesToIndex(INT_MAX, pages) &&
            urlsOf(pages) == std::vector<std::string>{IDX_P1.url, IDX_P2.url, IDX_P3.url};
    }
});

// Pages that are already indexed are not handed out again.
tests.push_back({
    "getPagesToIndex: skips already-indexed pages",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        setIndexed(IDX_P2.url, 1);

        std::vector<page_to_index> pages;

        return
            q.getPagesToIndex(10, pages) &&
            urlsOf(pages) == std::vector<std::string>{IDX_P1.url, IDX_P3.url};
    }
});

// A url that was only discovered (never crawled) has no html yet, so it must
// not come back even though isIndexed = 0.
tests.push_back({
    "getPagesToIndex: skips never-crawled placeholders",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        // the placeholder really is in frontier: 3 pages + 1 placeholder
        if (scalar("SELECT COUNT(*) FROM frontier;") != 4 ||
            scalar("SELECT COUNT(*) FROM frontier WHERE isCrawled = 0;") != 1)
            return false;

        std::vector<page_to_index> pages;

        if (!q.getPagesToIndex(10, pages))
            return false;

        for (const auto& page : pages)
            if (page.url == IDX_PLACEHOLDER)
                return false;

        return pages.size() == 3;
    }
});

// A placeholder found to have duplicate content is marked crawled AND indexed,
// so it never reaches the indexer (its content is already indexed elsewhere).
tests.push_back({
    "getPagesToIndex: skips duplicate-content urls",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        // fetching the placeholder returns the same body as p1
        const html_url duplicate { IDX_PLACEHOLDER, "<html>p1</html>", "idx_hash_1" };

        if (!q.saveCrawledPages({duplicate}, {}))
            return false;

        std::vector<page_to_index> pages;

        return
            q.getPagesToIndex(10, pages) &&
            urlsOf(pages) == std::vector<std::string>{IDX_P1.url, IDX_P2.url, IDX_P3.url};
    }
});

// Nothing to index is a successful, empty answer.
tests.push_back({
    "getPagesToIndex: empty database",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        std::vector<page_to_index> pages;

        return q.getPagesToIndex(10, pages) && pages.empty();
    }
});

// Once everything is indexed the queue is empty, which is not an error.
tests.push_back({
    "getPagesToIndex: everything indexed returns nothing",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        execIndexerSql("UPDATE frontier SET isIndexed = 1;");

        std::vector<page_to_index> pages;

        return q.getPagesToIndex(10, pages) && pages.empty();
    }
});

// limit <= 0 returns true and an empty result; stale contents are cleared.
tests.push_back({
    "getPagesToIndex: zero and negative limit",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        std::vector<page_to_index> pages(1);
        pages[0].url = "stale";

        if (!q.getPagesToIndex(0, pages) || !pages.empty())
            return false;

        pages.assign(1, page_to_index{});
        pages[0].url = "stale";

        return q.getPagesToIndex(-5, pages) && pages.empty();
    }
});

// The output vector is replaced, not appended to.
tests.push_back({
    "getPagesToIndex: clears previous contents of the output vector",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        std::vector<page_to_index> pages(1);
        pages[0].url = "stale";

        return
            q.getPagesToIndex(10, pages) &&
            urlsOf(pages) == std::vector<std::string>{IDX_P1.url, IDX_P2.url, IDX_P3.url};
    }
});

// The function only reads: calling it repeatedly gives the same answer and
// nothing is marked indexed behind the caller's back.
tests.push_back({
    "getPagesToIndex: is read-only and repeatable",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        std::vector<page_to_index> first;
        std::vector<page_to_index> second;

        if (!q.getPagesToIndex(10, first) || !q.getPagesToIndex(10, second))
            return false;

        return
            first.size() == 3 &&
            urlsOf(first) == urlsOf(second) &&
            scalar("SELECT COUNT(*) FROM frontier WHERE isIndexed = 1;") == 0;
    }
});

// The query engine opens the database read-only; the same function must still
// work on such a connection while the crawler's connection is open.
tests.push_back({
    "getPagesToIndex: works on a read-only connection",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database writer(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(writer))
            return false;

        database reader(
            INDEXER_DB_PATH.string(),
            SCHEMA_PATH.string(),
            db_mode::read_only
        );

        std::vector<page_to_index> pages;

        return
            reader.getPagesToIndex(10, pages) &&
            urlsOf(pages) == std::vector<std::string>{IDX_P1.url, IDX_P2.url, IDX_P3.url};
    }
});

// A real database error returns false and leaves the output empty, never a
// stale or partial list. The table is dropped through a second connection.
tests.push_back({
    "getPagesToIndex: database error returns false and empty output",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        execIndexerSql("DROP TABLE page_links; DROP TABLE frontier;");

        std::vector<page_to_index> pages(1);
        pages[0].url = "stale";

        return !q.getPagesToIndex(10, pages) && pages.empty();
    }
});

// Guards the optimization: the plan must use the partial index and must not
// need a temporary sort. If someone edits the query or the index, this fails.
tests.push_back({
    "getPagesToIndex: query plan uses idx_frontier_index_queue",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        const std::string plan = getIndexerPlan();

        return
            plan.find("idx_frontier_index_queue") != std::string::npos &&
            plan.find("TEMP B-TREE") == std::string::npos;
    }
});

// html and contentHash are BLOB columns: NUL bytes and non-UTF-8 bytes must
// survive the trip back unchanged (a string read would cut at the first NUL).
tests.push_back({
    "getPagesToIndex: binary html and hash round trip",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        std::string html = "<html>";
        html.push_back('\0');
        html.push_back('\xff');
        html.push_back('\x01');
        html += "</html>";

        const std::string hash("\x00\x01\x02\xfe", 4);

        const html_url page { "https://example.com/idx-binary", html, hash };

        if (!q.saveCrawledPages({page}, {}))
            return false;

        std::vector<page_to_index> pages;

        if (!q.getPagesToIndex(10, pages) || pages.size() != 1)
            return false;

        return
            pages[0].html.size() == html.size() &&
            pages[0].html == html &&
            pages[0].contentHash.size() == hash.size() &&
            pages[0].contentHash == hash;
    }
});

// A crawled row with NULL html and/or NULL hash can only come from manual edits.
// It can't be indexed (and its hash can't guard the update), so the query never
// returns it, and it must not use up a slot of 'limit' either.
tests.push_back({
    "getPagesToIndex: rows with NULL html or hash are skipped",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        // ids 1, 2, 3: both NULL, only html, only hash
        execIndexerSql(
            "INSERT INTO frontier (url, isCrawled) "
            "VALUES ('https://example.com/idx-null-both', 1);"
            "INSERT INTO frontier (url, isCrawled, html) "
            "VALUES ('https://example.com/idx-null-hash', 1, x'3C703E');"
            "INSERT INTO frontier (url, isCrawled, contentHash) "
            "VALUES ('https://example.com/idx-null-html', 1, x'01');"
        );

        // id 4: a healthy page saved after them
        if (!q.saveCrawledPages({IDX_P1}, {}))
            return false;

        std::vector<page_to_index> pages;

        // limit 1: if a broken row took the slot, this would come back empty
        if (!q.getPagesToIndex(1, pages) || pages.size() != 1)
            return false;

        return
            pages[0].url == IDX_P1.url &&
            pages[0].html == IDX_P1.html &&
            pages[0].contentHash == IDX_P1.contentHash;
    }
});

// A big page comes back whole: 2 MB of html, byte for byte.
tests.push_back({
    "getPagesToIndex: large html round trip",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        std::string html = "<html>";
        html.append(2 * 1024 * 1024, 'x');
        html += "</html>";

        const html_url page { "https://example.com/idx-large", html, "idx_large_hash" };

        if (!q.saveCrawledPages({page}, {}))
            return false;

        std::vector<page_to_index> pages;

        if (!q.getPagesToIndex(10, pages) || pages.size() != 1)
            return false;

        return pages[0].html.size() == html.size() && pages[0].html == html;
    }
});

// The indexer and the crawler run on their own connections: pages the crawler
// commits later must show up on the indexer's next call.
tests.push_back({
    "getPagesToIndex: sees pages saved after an earlier call",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database crawler(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());
        database indexer(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(crawler))
            return false;

        std::vector<page_to_index> pages;

        if (!indexer.getPagesToIndex(10, pages) || pages.size() != 3)
            return false;

        const html_url later { "https://example.com/idx-later", "<html>later</html>", "idx_hash_later" };

        if (!crawler.saveCrawledPages({later}, {}))
            return false;

        return
            indexer.getPagesToIndex(10, pages) &&
            urlsOf(pages) == std::vector<std::string>{
                IDX_P1.url, IDX_P2.url, IDX_P3.url, later.url
            };
    }
});

// While the crawler has a write transaction open, the indexer's read must not
// fail or block (WAL), and it must not see the uncommitted page.
// After the commit the page shows up.
tests.push_back({
    "getPagesToIndex: ignores uncommitted writes and does not block",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        SQLite::Database writer(INDEXER_DB_PATH.string(), SQLite::OPEN_READWRITE);
        writer.exec("PRAGMA busy_timeout = 30000;");

        SQLite::Transaction transaction(writer, SQLite::TransactionBehavior::IMMEDIATE);

        writer.exec(
            "INSERT INTO frontier (url, html, contentHash, isCrawled) "
            "VALUES ('https://example.com/idx-uncommitted', x'3c703e', x'aa01', 1);"
        );

        std::vector<page_to_index> pages;

        if (!q.getPagesToIndex(10, pages) || pages.size() != 3)
            return false;

        transaction.commit();

        return
            q.getPagesToIndex(10, pages) &&
            pages.size() == 4 &&
            pages.back().url == "https://example.com/idx-uncommitted";
    }
});

// A page that was indexed and then re-crawled with DIFFERENT content comes
// back for indexing: same id, new html and new hash.
tests.push_back({
    "getPagesToIndex: re-crawl with changed content comes back",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        execIndexerSql("UPDATE frontier SET isIndexed = 1;");

        std::vector<page_to_index> pages;

        if (!q.getPagesToIndex(10, pages) || !pages.empty())
            return false;

        const html_url changed { IDX_P2.url, "<html>p2 changed</html>", "idx_hash_2_v2" };

        if (!q.saveCrawledPages({changed}, {}))
            return false;

        if (!q.getPagesToIndex(10, pages) || pages.size() != 1)
            return false;

        return
            pages[0].id == 2 &&
            pages[0].url == IDX_P2.url &&
            pages[0].html == changed.html &&
            pages[0].contentHash == changed.contentHash;
    }
});

// Re-crawling a page with IDENTICAL content keeps it indexed, so it does not
// come back (nothing new to index).
tests.push_back({
    "getPagesToIndex: re-crawl with identical content stays out",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        execIndexerSql("UPDATE frontier SET isIndexed = 1;");

        if (!q.saveCrawledPages({IDX_P2}, {}))
            return false;

        std::vector<page_to_index> pages;

        return q.getPagesToIndex(10, pages) && pages.empty();
    }
});

// Order is by id (oldest page first), NOT by when a page was re-crawled:
// p3 is re-crawled before p1, but p1 still comes first.
tests.push_back({
    "getPagesToIndex: order follows id, not re-crawl time",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        execIndexerSql("UPDATE frontier SET isIndexed = 1;");

        const html_url p3v2 { IDX_P3.url, "<html>p3 v2</html>", "idx_hash_3_v2" };
        const html_url p1v2 { IDX_P1.url, "<html>p1 v2</html>", "idx_hash_1_v2" };

        if (!q.saveCrawledPages({p3v2}, {}) || !q.saveCrawledPages({p1v2}, {}))
            return false;

        std::vector<page_to_index> pages;

        return
            q.getPagesToIndex(10, pages) &&
            urlsOf(pages) == std::vector<std::string>{IDX_P1.url, IDX_P3.url};
    }
});

// The hash a page is handed out with is the version the indexer must guard
// with. If the page is re-crawled meanwhile, the guarded update changes
// nothing and the page stays queued with its NEW content.
tests.push_back({
    "getPagesToIndex: handed-out hash works as a stale-check guard",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        std::vector<page_to_index> pages;

        if (!q.getPagesToIndex(1, pages) || pages.size() != 1)
            return false;

        const page_to_index handedOut = pages[0];

        // the crawler re-crawls the page while the indexer is working on it
        const html_url v2 { IDX_P1.url, "<html>p1 v2</html>", "idx_hash_1_v2" };

        if (!q.saveCrawledPages({v2}, {}))
            return false;

        SQLite::Database idx(INDEXER_DB_PATH.string(), SQLite::OPEN_READWRITE);

        // the old version must NOT be marked indexed
        if (markIndexedIfUnchanged(idx, handedOut.url, handedOut.contentHash) != 0)
            return false;

        if (!q.getPagesToIndex(10, pages) || pages.empty())
            return false;

        return
            pages[0].id == handedOut.id &&
            pages[0].contentHash == v2.contentHash &&
            pages[0].contentHash != handedOut.contentHash;
    }
});

// The real consumer loop: take 100, mark them indexed, repeat. 250 pages come
// out as 100 + 100 + 50, each exactly once, in id order, then the queue is empty.
tests.push_back({
    "getPagesToIndex: draining the queue in batches of 100",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        constexpr int TOTAL = 250;

        std::vector<html_url> batchToSave;

        for (int i = 0; i < TOTAL; ++i)
        {
            batchToSave.push_back({
                "https://example.com/idx-drain-" + std::to_string(i),
                "<html>drain " + std::to_string(i) + "</html>",
                "idx_drain_hash_" + std::to_string(i)
            });
        }

        if (!q.saveCrawledPages(batchToSave, {}))
            return false;

        SQLite::Database idx(INDEXER_DB_PATH.string(), SQLite::OPEN_READWRITE);

        std::vector<std::size_t> sizes;
        std::set<std::int64_t> seen;
        std::int64_t lastId = 0;

        while (true)
        {
            std::vector<page_to_index> batch;

            if (!q.getPagesToIndex(100, batch))
                return false;

            if (batch.empty())
                break;

            sizes.push_back(batch.size());

            for (const auto& page : batch)
            {
                if (page.id <= lastId)
                    return false;       // never repeated, always ascending

                lastId = page.id;
                seen.insert(page.id);

                if (markIndexedIfUnchanged(idx, page.url, page.contentHash) != 1)
                    return false;
            }

            if (sizes.size() > 10)
                return false;           // safety: the loop must end
        }

        return
            sizes == std::vector<std::size_t>{100, 100, 50} &&
            seen.size() == TOTAL &&
            scalar("SELECT COUNT(*) FROM frontier WHERE isCrawled = 1 AND isIndexed = 0;") == 0;
    }
});

// The oldest 100 of 20,000 crawled pages (2 KB of html each) where every even
// id is already indexed. The partial index lets sqlite skip all of that.
tests.push_back({
    "getPagesToIndex: first 100 of 20000 with half already indexed",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        constexpr int PAGE_COUNT = 20'000;

        std::vector<html_url> bigBatch;
        bigBatch.reserve(PAGE_COUNT);

        for (int i = 0; i < PAGE_COUNT; ++i)
        {
            bigBatch.push_back({
                "https://example.com/idx-big-" + std::to_string(i),
                "<html><body>" + std::to_string(i) + std::string(2000, 'x') + "</body></html>",
                "idx_big_hash_" + std::to_string(i)
            });
        }

        if (!q.saveCrawledPages(bigBatch, {}))
            return false;

        // page i has id i + 1, so this indexes pages 1, 3, 5, ...
        execIndexerSql("UPDATE frontier SET isIndexed = 1 WHERE id % 2 = 0;");

        std::vector<page_to_index> pages;

        const auto start = std::chrono::steady_clock::now();

        if (!q.getPagesToIndex(100, pages) || pages.size() != 100)
            return false;

        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start
            ).count();

        std::cout << "    Read the oldest 100 of " << PAGE_COUNT / 2
                  << " pending pages in " << elapsed << " ms\n";

        // pending pages are 0, 2, 4, ... in discovery order
        for (int k = 0; k < 100; ++k)
        {
            if (pages[k].url != "https://example.com/idx-big-" + std::to_string(2 * k) ||
                pages[k].id != 2 * k + 1 ||
                pages[k].html.size() < 2000)
                return false;
        }

        return elapsed < 1000;
    }
});

// Negative h1_count and h2_count are invalid, just like negative title_count.
// Both pages must be skipped and neither term should be created.
tests.push_back({
    "saveIndexedPages: negative h1_count and h2_count skip their pages",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        const std::vector<term_entry> terms {
            makeTerm("bad_h1", { makePosting(1, 0.5, {0}, {0}, 0, -1, 0) }),
            makeTerm("bad_h2", { makePosting(2, 0.5, {0}, {0}, 0, 0, -1) })
        };

        return
            q.saveIndexedPages({
                makeIndexed(1, IDX_P1),
                makeIndexed(2, IDX_P2)
            }, terms) &&
            scalar("SELECT COUNT(*) FROM pages;") == 0 &&
            scalar("SELECT COUNT(*) FROM tokens;") == 0 &&
            scalar("SELECT COUNT(*) FROM postings;") == 0 &&
            scalar("SELECT COUNT(*) FROM frontier WHERE isIndexed = 0;") == 4;
    }
});


// Multiple malformed postings for the same page must condemn that page only
// once. A valid page sharing one of the terms must still be saved normally.
tests.push_back({
    "saveIndexedPages: multiple malformed postings condemn a page once",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        const std::vector<term_entry> terms {
            makeTerm("shared", {
                makePosting(1, 0.5, {0, 1}, {0}),  // malformed page 1
                makePosting(2, 0.8, {0}, {0})      // valid page 2
            }),
            makeTerm("bad_only", {
                makePosting(1, 0.5, {}, {})        // another malformed posting for page 1
            })
        };

        if (!q.saveIndexedPages({
                makeIndexed(1, IDX_P1),
                makeIndexed(2, IDX_P2)
            }, terms))
            return false;

        return
            scalar("SELECT COUNT(*) FROM pages;") == 1 &&
            scalar("SELECT COUNT(*) FROM pages WHERE id = 2;") == 1 &&
            scalar("SELECT COUNT(*) FROM postings;") == 1 &&
            scalar("SELECT COUNT(*) FROM tokens;") == 1 &&
            scalar("SELECT COUNT(*) FROM tokens WHERE term = 'shared';") == 1 &&
            scalar("SELECT COUNT(*) FROM tokens WHERE term = 'bad_only';") == 0 &&
            postingWeight("shared", 2) == 0.8 &&
            scalar("SELECT isIndexed FROM frontier WHERE id = 1;") == 0 &&
            scalar("SELECT isIndexed FROM frontier WHERE id = 2;") == 1;
    }
});


// Duplicate page IDs in one batch must not create duplicate database rows or
// cause a failure. The first valid occurrence is the one that gets saved.
tests.push_back({
    "saveIndexedPages: duplicate page IDs in one batch are handled safely",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        const indexed_page first =
            makeIndexed(1, IDX_P1, "first version", 2, 1.5);

        const indexed_page duplicate =
            makeIndexed(1, IDX_P1, "duplicate version", 5, 9.0);

        const std::vector<term_entry> terms {
            makeTerm("cat", { makePosting(1, 0.5, {0}, {0}) })
        };

        if (!q.saveIndexedPages({first, duplicate}, terms))
            return false;

        return
            scalar("SELECT COUNT(*) FROM pages;") == 1 &&
            textScalar("SELECT content FROM pages WHERE id = 1;") == "first version" &&
            scalar("SELECT token_count FROM pages WHERE id = 1;") == 2 &&
            realScalar("SELECT l2_norm FROM pages WHERE id = 1;") == 1.5 &&
            scalar("SELECT COUNT(*) FROM postings;") == 1 &&
            scalar("SELECT COUNT(*) FROM tokens;") == 1 &&
            scalar("SELECT isIndexed FROM frontier WHERE id = 1;") == 1;
    }
});


// A large indexed content string must survive the bindNoCopy/database write
// and read back without truncation or modification.
tests.push_back({
    "saveIndexedPages: large indexed content round trip",
    [&]()
    {
        removeDbFiles(INDEXER_DB_PATH);
        database q(INDEXER_DB_PATH.string(), SCHEMA_PATH.string());

        if (!seedPages(q))
            return false;

        std::string content;
        content.reserve(4 * 1024 * 1024);

        for (int i = 0; i < 4 * 1024; ++i)
            content += std::string(1024, static_cast<char>('a' + (i % 26)));

        if (!q.saveIndexedPages({
                makeIndexed(1, IDX_P1, content, 1000, 25.5)
            }, {}))
            return false;

        return
            scalar("SELECT COUNT(*) FROM pages WHERE id = 1;") == 1 &&
            scalar("SELECT length(CAST(content AS BLOB)) FROM pages WHERE id = 1;")
                == static_cast<int>(content.size()) &&
            textScalar("SELECT content FROM pages WHERE id = 1;") == content &&
            scalar("SELECT token_count FROM pages WHERE id = 1;") == 1000 &&
            realScalar("SELECT l2_norm FROM pages WHERE id = 1;") == 25.5 &&
            scalar("SELECT isIndexed FROM frontier WHERE id = 1;") == 1;
    }
});

    // ========================================================
    // RUN TESTS
    // ========================================================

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

    // ========================================================
    // SUMMARY
    // ========================================================

    std::cout << "\n========== TEST SUMMARY ==========\n";
    std::cout << "Passed: " << passed << '\n';
    std::cout << "Failed: " << failed << '\n';
    std::cout << "Total:  " << passed + failed << '\n';

    std::cout << "\nTest database preserved at: "
              << INDEXER_DB_PATH << '\n';

    return failed == 0 ? 0 : 1;
}
