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

const std::filesystem::path INDEXER_DB_PATH {"tests/db/temp/indexer_tests.db"};
const std::filesystem::path SCHEMA_PATH {"db/schema.sql"};

///////////////////////INDEXER-TESTS HELPERS/////////////////////////////

// Three crawled pages, saved in this order, so their ids are 1, 2, 3.
// IDX_P1 also links to a never-crawled placeholder (id 4).
const html_url IDX_P1 { "https://example.com/idx-p1", "<html>p1</html>", "idx_hash_1" };
const html_url IDX_P2 { "https://example.com/idx-p2", "<html>p2</html>", "idx_hash_2" };
const html_url IDX_P3 { "https://example.com/idx-p3", "<html>p3</html>", "idx_hash_3" };
const std::string IDX_PLACEHOLDER = "https://example.com/idx-placeholder";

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
