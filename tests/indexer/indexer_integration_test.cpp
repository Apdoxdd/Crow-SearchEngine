// ============================================================================
// indexer_integration_test.cpp
//
// Integration tests for indexer::index() with the REAL database.
//
//   test (acts as the crawler) -> saveCrawledPages() -> SQLite file
//   indexer::index(1)          -> getPagesToIndex() / saveIndexedPages()
//   test                       -> reads the tables back with SQL and checks them
//
// Link with db/database.cpp. index() sleeps 10 s after an empty answer, so the
// tests only ask for batches that have work, except where the wait is the test.
//
// Not covered here (needs a fake database): getPagesToIndex() returning false,
// and proving that the default index() never returns.
//
// Result types:
//   [       OK ]  works
//   [  FAILED  ]  a real bug, makes the exit code 1
//   [   TODO   ]  not implemented yet, does NOT change the exit code
// ============================================================================

#include "indexer.hpp"
#include "database.hpp"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <cmath>

// ============================================================
// ASSERTION HELPERS
// ============================================================

#define REQUIRE(condition)                                      \
    do {                                                        \
        if (!(condition)) {                                     \
            std::cerr << "\n[ASSERTION FAILED] Line "           \
                      << __LINE__ << ": "                       \
                      << #condition << '\n';                    \
            return false;                                       \
        }                                                       \
    } while (0)

#define REQUIRE_EQ(actual, expected)                            \
    do {                                                        \
        auto actualValue = (actual);                            \
        auto expectedValue = (expected);                        \
        if (actualValue != expectedValue) {                     \
            std::cerr << "\n[ASSERTION FAILED] Line "           \
                      << __LINE__ << ": " << #actual << '\n'    \
                      << "  Expected: " << expectedValue << '\n'\
                      << "  Actual:   " << actualValue << '\n'; \
            return false;                                       \
        }                                                       \
    } while (0)

struct test_case
{
    std::string name;
    std::function<bool()> run;
    bool todo = false;
};

// ============================================================
// REAL DATABASE HARNESS
// ============================================================

const std::string DB_PATH     = "tests/indexer/temp/indexer_integration.db";
const std::string SCHEMA_PATH = "db/schema.sql";

// what one index(1) call wrote, read back from the tables
struct save_call
{
    std::vector<indexed_page> pages;
    std::vector<term_entry> terms;
};

std::unique_ptr<database> crawler;     // the test plays the crawler
std::vector<save_call> saves;          // one entry per batch that saved pages
std::set<std::int64_t> seenPages;

void resetDb()
{
    crawler.reset();                   // close first: Windows cannot delete open files
    for (const char* suffix : {"", "-wal", "-shm"})
        std::filesystem::remove(DB_PATH + suffix);
    std::filesystem::create_directories("tests/indexer/temp");
    crawler = std::make_unique<database>(DB_PATH, SCHEMA_PATH);
    saves.clear();
    seenPages.clear();
}

void execSql(const std::string& sql)
{
    SQLite::Database db(DB_PATH, SQLite::OPEN_READWRITE);
    db.setBusyTimeout(5000);
    db.exec(sql);
}

long long count(const std::string& sql)
{
    SQLite::Database db(DB_PATH, SQLite::OPEN_READONLY);
    db.setBusyTimeout(5000);
    SQLite::Statement query(db, sql);
    return query.executeStep() ? query.getColumn(0).getInt64() : -1;
}

long long pendingPages()
{
    return count("SELECT COUNT(*) FROM frontier WHERE isCrawled = 1 AND isIndexed = 0;");
}

std::vector<std::size_t> splitInts(const std::string& text)
{
    std::vector<std::size_t> out;
    std::size_t start = 0;
    while (start < text.size())
    {
        std::size_t comma = text.find(',', start);
        if (comma == std::string::npos) comma = text.size();
        out.push_back(std::stoull(text.substr(start, comma - start)));
        start = comma + 1;
    }
    return out;
}

// the pages (and their postings) that were not there before
save_call readNewPages()
{
    save_call call;
    SQLite::Database db(DB_PATH, SQLite::OPEN_READONLY);

    SQLite::Statement pages(db,
        "SELECT p.id, p.url, p.token_count, p.l2_norm, p.content, f.contentHash "
        "FROM pages p JOIN frontier f ON f.id = p.id ORDER BY p.id;");
    while (pages.executeStep())
    {
        indexed_page page;
        page.id = pages.getColumn(0).getInt64();
        if (!seenPages.insert(page.id).second)
            continue;
        page.url = pages.getColumn(1).getString();
        page.token_count = pages.getColumn(2).getInt();
        page.l2_norm = pages.getColumn(3).getDouble();
        page.content = pages.getColumn(4).getString();
        page.contentHash = pages.getColumn(5).getString();
        call.pages.push_back(page);
    }

    std::set<std::int64_t> ids;
    for (const auto& p : call.pages)
        ids.insert(p.id);

    SQLite::Statement rows(db,
        "SELECT t.term, p.page_id, p.weight, p.title_count, p.h1_count, p.h2_count, "
        "       p.word_positions, p.char_positions "
        "FROM postings p JOIN tokens t ON t.id = p.token_id ORDER BY t.term, p.page_id;");
    while (rows.executeStep())
    {
        posting p;
        p.page_id = rows.getColumn(1).getInt64();
        if (!ids.count(p.page_id))
            continue;
        p.weight = rows.getColumn(2).getDouble();
        p.title_count = rows.getColumn(3).getInt();
        p.h1_count = rows.getColumn(4).getInt();
        p.h2_count = rows.getColumn(5).getInt();
        p.word_positions = splitInts(rows.getColumn(6).getString());
        p.char_positions = splitInts(rows.getColumn(7).getString());

        const std::string term = rows.getColumn(0).getString();
        if (call.terms.empty() || call.terms.back().term != term)
            call.terms.push_back({term, {}});
        call.terms.back().postings.push_back(p);
    }
    return call;
}

// ============================================================
// INPUT HELPERS
// ============================================================

std::string compressHtml(const std::string& html)
{
    uLongf size = compressBound(static_cast<uLong>(html.size()));
    std::string out(size, '\0');

    if (compress2(reinterpret_cast<Bytef*>(out.data()), &size,
                  reinterpret_cast<const Bytef*>(html.data()),
                  static_cast<uLong>(html.size()), Z_BEST_SPEED) != Z_OK)
        throw std::runtime_error("compression failed");

    out.resize(size);
    return out;
}

std::string wrap(const std::string& body)
{
    return "<html><body>" + body + "</body></html>";
}

std::string urlOf(std::int64_t id)
{
    return "https://example.com/" + std::to_string(id);
}

void crawl(const std::string& url, const std::string& bytes, const std::string& hash)
{
    if (!crawler->saveCrawledPages({{url, bytes, hash}}, {}))
        throw std::runtime_error("saveCrawledPages failed");
}

// queue pages in id order: 1, 2, 3 ... (the db gives out the ids)
void queueRaw(std::int64_t id, const std::string& bytes)
{
    crawl(urlOf(id), bytes, "hash_" + std::to_string(id));
}

void queuePage(std::int64_t id, const std::string& html)
{
    queueRaw(id, compressHtml(html));
}

// run the real index() one batch at a time and record what each batch wrote
void runIndex(int batches = 1)
{
    indexer worker(DB_PATH, SCHEMA_PATH);
    for (int i = 0; i < batches; ++i)
    {
        worker.index(1);
        save_call call = readNewPages();
        if (!call.pages.empty())
            saves.push_back(std::move(call));
    }
}

// ============================================================
// OUTPUT HELPERS
// ============================================================

const indexed_page* findPage(const save_call& call, std::int64_t id)
{
    for (const auto& p : call.pages)
        if (p.id == id) return &p;
    return nullptr;
}

const posting* findPosting(const save_call& call, const std::string& term, std::int64_t id)
{
    for (const auto& entry : call.terms)
        if (entry.term == term)
            for (const auto& p : entry.postings)
                if (p.page_id == id) return &p;
    return nullptr;
}

// all terms of a batch, sorted, space separated
std::string termsOf(const save_call& call)
{
    std::set<std::string> sorted;
    for (const auto& e : call.terms)
        sorted.insert(e.term);

    std::string out;
    for (const auto& t : sorted)
        out += (out.empty() ? "" : " ") + t;
    return out;
}

std::string join(const std::vector<std::size_t>& v)
{
    std::string out;
    for (auto x : v)
        out += (out.empty() ? "" : ",") + std::to_string(x);
    return out;
}

std::string positionsOf(const save_call& call, const std::string& term, std::int64_t id)
{
    const posting* p = findPosting(call, term, id);
    return p ? join(p->word_positions) : "<missing>";
}

// Rules every batch sent to the db must follow.
bool checkInvariants(const save_call& call)
{
    std::map<std::int64_t, std::size_t> occurrences;
    std::set<std::string> seenTerms;

    for (const auto& entry : call.terms)
    {
        REQUIRE(!entry.term.empty());
        REQUIRE(seenTerms.insert(entry.term).second);        // one entry per term
        REQUIRE(!entry.postings.empty());

        std::set<std::int64_t> seenPages;
        for (const auto& p : entry.postings)
        {
            REQUIRE(seenPages.insert(p.page_id).second);     // one posting per page
            const indexed_page* page = findPage(call, p.page_id);
            REQUIRE(page != nullptr);                        // no stray postings
            REQUIRE(!p.word_positions.empty());
            REQUIRE_EQ(p.word_positions.size(), p.char_positions.size());

            for (std::size_t i = 0; i < p.word_positions.size(); ++i)
            {
                if (i > 0)
                {
                    REQUIRE(p.word_positions[i] > p.word_positions[i - 1]);
                    REQUIRE(p.char_positions[i] > p.char_positions[i - 1]);
                }
                const std::size_t o = p.char_positions[i];
                REQUIRE(o < page->content.size());
                // Porter stemming keeps the first letter
                REQUIRE_EQ(static_cast<char>(std::tolower(static_cast<unsigned char>(page->content[o]))),
                           entry.term[0]);
            }
            occurrences[p.page_id] += p.word_positions.size();
        }
    }

    for (const auto& page : call.pages)
        REQUIRE_EQ(static_cast<std::size_t>(page.token_count), occurrences[page.id]);

    return true;
}

// index one html page and hand back the save call
bool indexOne(const std::string& html, save_call& out)
{
    resetDb();
    queuePage(1, html);
    runIndex();
    REQUIRE_EQ(saves.size(), 1u);
    REQUIRE_EQ(saves[0].pages.size(), 1u);
    REQUIRE(checkInvariants(saves[0]));
    out = saves[0];
    return true;
}

// ============================================================
// A. THE LOOP
// ============================================================

bool testEmptyDbSavesNothing()
{
    resetDb();
    runIndex(1);                       // waits 10 s
    REQUIRE(saves.empty());
    REQUIRE_EQ(count("SELECT COUNT(*) FROM tokens;"), 0LL);
    return true;
}

// the crawler adds a page while index() is waiting
bool testWorkArrivingLateIsIndexed()
{
    resetDb();
    std::thread lateCrawler([] {
        std::this_thread::sleep_for(std::chrono::seconds(2));
        queuePage(1, wrap("<p>late arrival</p>"));
    });
    {
        indexer worker(DB_PATH, SCHEMA_PATH);
        worker.index(2);               // 1st batch is empty, 2nd has the page
    }
    lateCrawler.join();

    REQUIRE_EQ(count("SELECT COUNT(*) FROM pages;"), 1LL);
    REQUIRE_EQ(pendingPages(), 0LL);
    return true;
}

// ============================================================
// B. BATCHES AND STATE BETWEEN THEM
// ============================================================

bool runBatchSizes(int pageCount, const std::vector<std::size_t>& expected)
{
    resetDb();
    for (int i = 1; i <= pageCount; ++i)
        queuePage(i, wrap("<p>alpha</p>"));

    runIndex(static_cast<long>(expected.size()));

    REQUIRE_EQ(saves.size(), expected.size());
    std::set<std::int64_t> ids;
    for (std::size_t b = 0; b < expected.size(); ++b)
    {
        REQUIRE_EQ(saves[b].pages.size(), expected[b]);
        REQUIRE_EQ(saves[b].terms.size(), 1u);
        REQUIRE_EQ(saves[b].terms[0].postings.size(), expected[b]);
        REQUIRE(checkInvariants(saves[b]));
        for (const auto& p : saves[b].pages)
            REQUIRE(ids.insert(p.id).second);   // each page saved once
    }
    REQUIRE_EQ(ids.size(), static_cast<std::size_t>(pageCount));
    REQUIRE(pendingPages() == 0);
    return true;
}

bool testBatchOfOne()       { return runBatchSizes(1, {1}); }
bool testBatchOneLess()     { return runBatchSizes(99, {99}); }
bool testBatchExactly()     { return runBatchSizes(100, {100}); }
bool testBatchOneMore()     { return runBatchSizes(101, {100, 1}); }
bool testManyBatches()      { return runBatchSizes(350, {100, 100, 100, 50}); }

// two batches in ONE index() call
bool testTwoBatchesInOneCall()
{
    resetDb();
    for (int i = 1; i <= 100; ++i)
        queuePage(i, wrap("<p>alpha</p>"));
    queuePage(101, wrap("<p>bravo alpha</p>"));
    {
        indexer worker(DB_PATH, SCHEMA_PATH);
        worker.index(2);
    }
    const save_call call = readNewPages();
    REQUIRE_EQ(call.pages.size(), 101u);
    REQUIRE_EQ(count("SELECT COUNT(*) FROM tokens;"), 2LL);       // alpha is reused
    REQUIRE_EQ(count("SELECT COUNT(*) FROM postings;"), 102LL);
    REQUIRE_EQ(positionsOf(call, "alpha", 101), std::string("1"));
    REQUIRE(checkInvariants(call));
    return true;
}

bool testFrontierStateAfterIndexing()
{
    resetDb();
    queuePage(1, wrap("<p>alpha</p>"));
    queueRaw(2, "not zlib");
    runIndex(1);
    REQUIRE_EQ(count("SELECT COUNT(*) FROM frontier WHERE isIndexed = 1;"), 2LL);
    REQUIRE_EQ(count("SELECT COUNT(*) FROM frontier WHERE html IS NULL;"), 2LL);
    return true;
}

bool testRecrawlReplacesOldIndex()
{
    resetDb();
    crawl(urlOf(1), compressHtml(wrap("<p>alpha</p>")), "old_hash");
    runIndex(1);
    crawl(urlOf(1), compressHtml(wrap("<p>bravo</p>")), "new_hash");
    seenPages.clear();
    runIndex(1);

    REQUIRE_EQ(saves.size(), 2u);
    REQUIRE_EQ(termsOf(saves[1]), std::string("bravo"));          // alpha posting is gone
    REQUIRE_EQ(count("SELECT COUNT(*) FROM pages;"), 1LL);
    REQUIRE_EQ(count("SELECT COUNT(*) FROM postings;"), 1LL);
    return true;
}

bool testDuplicateContentIndexedOnce()
{
    resetDb();
    const std::string bytes = compressHtml(wrap("<p>alpha</p>"));
    crawl(urlOf(1), bytes, "same_hash");
    crawl(urlOf(2), bytes, "same_hash");
    runIndex(1);
    REQUIRE_EQ(count("SELECT COUNT(*) FROM pages;"), 1LL);
    REQUIRE_EQ(count("SELECT COUNT(*) FROM postings;"), 1LL);
    return true;
}

// ============================================================
// C. SAVE FAILURES (a trigger makes the real saveIndexedPages fail)
// ============================================================

const char* BLOCK_SAVES =
    "CREATE TRIGGER block_saves BEFORE INSERT ON pages "
    "BEGIN SELECT RAISE(ABORT, 'blocked by test'); END;";

// the save fails, the trigger is removed during the retries
bool testSaveRetrySucceeds()
{
    resetDb();
    queuePage(1, wrap("<p>alpha bravo</p>"));
    execSql(BLOCK_SAVES);
    {
        indexer worker(DB_PATH, SCHEMA_PATH);
        std::thread unblock([] {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            execSql("DROP TRIGGER block_saves;");
        });
        worker.index(1);
        unblock.join();
    }
    REQUIRE_EQ(count("SELECT COUNT(*) FROM pages;"), 1LL);
    REQUIRE_EQ(count("SELECT COUNT(*) FROM postings;"), 2LL);
    return true;
}

bool testSaveGivesUpThenRecovers()
{
    resetDb();
    queuePage(1, wrap("<p>alpha bravo alpha</p>"));
    execSql(BLOCK_SAVES);
    runIndex(1);                       // 3 attempts, all fail

    REQUIRE(saves.empty());
    REQUIRE_EQ(pendingPages(), 1LL);   // still queued, html kept
    REQUIRE_EQ(count("SELECT COUNT(*) FROM tokens;"), 0LL);       // full rollback
    REQUIRE_EQ(count("SELECT COUNT(*) FROM frontier WHERE html IS NOT NULL;"), 1LL);

    execSql("DROP TRIGGER block_saves;");
    runIndex(1);
    REQUIRE_EQ(saves.size(), 1u);
    REQUIRE_EQ(positionsOf(saves[0], "alpha", 1), std::string("0,2"));
    REQUIRE_EQ(pendingPages(), 0LL);
    return true;
}

// ============================================================
// D. BAD COMPRESSED DATA
// ============================================================

bool runBadBytes(const std::string& bytes)
{
    resetDb();
    queueRaw(1, bytes);
    queuePage(2, wrap("<p>alpha</p>"));
    runIndex(1);

    REQUIRE_EQ(saves.size(), 1u);
    const save_call& call = saves[0];
    REQUIRE_EQ(call.pages.size(), 2u);

    const indexed_page* bad = findPage(call, 1);
    REQUIRE(bad != nullptr);
    REQUIRE(bad->content.empty());
    REQUIRE_EQ(bad->token_count, 0);
    REQUIRE_EQ(bad->contentHash, std::string("hash_1"));
    REQUIRE_EQ(bad->url, std::string("https://example.com/1"));

    REQUIRE_EQ(findPage(call, 2)->token_count, 1);   // the good page is not hurt
    REQUIRE(checkInvariants(call));
    return true;
}

bool testGarbageBytes()   { return runBadBytes("this is not zlib data"); }
bool testPlainHtmlBytes() { return runBadBytes("<html>not compressed</html>"); }

bool testTruncatedStream()
{
    std::string z = compressHtml(wrap("<p>alpha bravo delta echo</p>"));
    return runBadBytes(z.substr(0, z.size() / 2));
}

bool testCorruptedChecksum()
{
    std::string z = compressHtml(wrap("<p>alpha</p>"));
    z.back() = static_cast<char>(z.back() ^ 0xFF);
    return runBadBytes(z);
}

// ============================================================
// E. DOCUMENT SIZE (decision 1)
// ============================================================

constexpr std::size_t FIVE_MB = 5 * 1024 * 1024;

// a page of exactly 'size' bytes: padding is inside a comment, so it stays fast
std::string sizedPage(std::size_t size)
{
    const std::string head = "<html><body><p>alpha</p><!--";
    const std::string tail = "--><p>omega</p></body></html>";
    return head + std::string(size - head.size() - tail.size(), 'x') + tail;
}

bool testExactlyFiveMb()
{
    const std::string html = sizedPage(FIVE_MB);
    REQUIRE_EQ(html.size(), FIVE_MB);

    save_call call;
    REQUIRE(indexOne(html, call));
    REQUIRE_EQ(termsOf(call), std::string("alpha omega"));
    return true;
}

bool testOverFiveMbIsRejected()
{
    save_call call;
    REQUIRE(indexOne(sizedPage(FIVE_MB + 1), call));
    REQUIRE(call.pages[0].content.empty());
    REQUIRE(call.terms.empty());
    return true;
}

bool testFiveMbOfText()
{
    std::string body = "<p>";
    while (body.size() < FIVE_MB - 200)
        body += "alpha bravo delta ";
    body += "</p>";
    const std::string html = wrap(body);
    REQUIRE(html.size() <= FIVE_MB);

    auto t0 = std::chrono::steady_clock::now();
    save_call call;
    REQUIRE(indexOne(html, call));
    std::chrono::duration<double> s = std::chrono::steady_clock::now() - t0;

    std::cout << "    " << call.pages[0].token_count << " tokens in " << s.count() << " s\n";
    REQUIRE_EQ(call.terms.size(), 3u);
    REQUIRE(call.pages[0].token_count > 800000);
    return true;
}

double secondsToIndex(int repeats)
{
    std::string body = "<p>";
    for (int i = 0; i < repeats; ++i)
        body += "the cat and the dog ";   // 3 stopwords of 5
    body += "</p>";

    resetDb();
    queuePage(1, wrap(body));
    auto t0 = std::chrono::steady_clock::now();
    runIndex(1);
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

// real English is full of stopwords: time must grow about linearly with size
bool testStopwordHeavyTextScalesLinearly()
{
    const double small = secondsToIndex(5000);    // ~100 KB
    const double big   = secondsToIndex(20000);   // ~400 KB
    std::cout << "    100 KB: " << small << " s, 400 KB: " << big
              << " s (x" << big / small << " for x4 the size)\n";
    REQUIRE(big < small * 8 || big < 0.2);
    return true;
}

// ============================================================
// F. WHAT GETS INDEXED
// ============================================================

bool testMetadataAndCleanContent()
{
    save_call call;
    REQUIRE(indexOne("<html><head><title>Cats</title></head>"
                     "<body><div class=\"box\"><a href=\"x.html\">hello</a></div></body></html>", call));

    const indexed_page& page = call.pages[0];
    REQUIRE_EQ(page.id, static_cast<std::int64_t>(1));
    REQUIRE_EQ(page.url, std::string("https://example.com/1"));
    REQUIRE_EQ(page.contentHash, std::string("hash_1"));
    REQUIRE_EQ(page.content, std::string("Cats\nhello"));
    REQUIRE_EQ(termsOf(call), std::string("cat hello"));   // no div, class, href
    return true;
}

bool testExactOffsets()
{
    save_call call;
    REQUIRE(indexOne(wrap("<p>Alpha   bravo\n\n\t alpha</p>"), call));
    REQUIRE_EQ(call.pages[0].content, std::string("Alpha bravo\nalpha"));
    REQUIRE_EQ(join(findPosting(call, "alpha", 1)->char_positions), std::string("0,12"));
    REQUIRE_EQ(join(findPosting(call, "bravo", 1)->char_positions), std::string("6"));
    return true;
}

bool testStopwordsKeepPositions()
{
    save_call call;
    REQUIRE(indexOne(wrap("<p>THE cat And the dog</p>"), call));
    REQUIRE_EQ(termsOf(call), std::string("cat dog"));
    REQUIRE_EQ(positionsOf(call, "cat", 1), std::string("1"));
    REQUIRE_EQ(positionsOf(call, "dog", 1), std::string("4"));
    return true;
}

bool testStemmingMergesForms()
{
    save_call call;
    REQUIRE(indexOne(wrap("<p>cat Cats CAT running runs run</p>"), call));
    REQUIRE_EQ(termsOf(call), std::string("cat run"));
    REQUIRE_EQ(positionsOf(call, "cat", 1), std::string("0,1,2"));
    REQUIRE_EQ(positionsOf(call, "run", 1), std::string("3,4,5"));
    return true;
}

bool testNumbers()
{
    save_call call;
    REQUIRE(indexOne(wrap("<p>alpha 2026 bravo python3</p>"), call));
    REQUIRE_EQ(termsOf(call), std::string("alpha bravo python"));
    REQUIRE_EQ(positionsOf(call, "bravo", 1), std::string("2"));
    return true;
}

bool testPagesWithNoTokens()
{
    const std::string pages[] = {
        "",
        "   \n\t  ",
        wrap(""),
        wrap("<div><span></span></div>"),
        wrap("<script>var secret = 1;</script><style>.secret{}</style>"),
        wrap("<p>the and a is</p>"),
        wrap("<p>123 456 !!! ...</p>"),
        wrap("<!-- secret comment -->"),
    };

    for (const auto& html : pages)
    {
        save_call call;
        if (!indexOne(html, call) || call.pages[0].token_count != 0 || !call.terms.empty()
            || !call.pages[0].content.empty())
        {
            std::cout << "    input: [" << html << "] terms: [" << termsOf(call) << "]\n";
            return false;
        }
    }
    return true;
}

bool testBoilerplateAndHiddenSkipped()
{
    save_call call;
    REQUIRE(indexOne(wrap("<nav>menuword</nav><aside>sideword</aside>"
                          "<div hidden>hiddenword</div><p>alpha</p>"
                          "<script>scriptword()</script><!-- commentword -->"
                          "<footer>footword</footer>"), call));
    REQUIRE_EQ(termsOf(call), std::string("alpha"));
    return true;
}

bool testSeparators()
{
    save_call call;
    REQUIRE(indexOne(wrap("<p>al<b>ph</b>a</p><p>bravo</p><p>delta</p>"
                          "<a>echo</a><a>golf</a>"), call));
    REQUIRE_EQ(termsOf(call), std::string("alpha bravo delta echo golf"));
    return true;
}

bool testGlueTagAfterBlockSibling()
{
    save_call call;
    REQUIRE(indexOne(wrap("<div><br>al<b>ph</b>a</div>"), call));
    REQUIRE_EQ(termsOf(call), std::string("alpha"));
    return true;
}

bool testEntitiesAndMalformedHtml()
{
    save_call call;
    REQUIRE(indexOne("<p>alpha &amp; bravo&nbsp;delta<p>echo<div>golf", call));
    REQUIRE_EQ(termsOf(call), std::string("alpha bravo delta echo golf"));
    return true;
}

// decision 2
bool testUtf8Punctuation()
{
    save_call call;
    // curly apostrophe, em dash, soft hyphen, zero width space
    REQUIRE(indexOne(wrap("<p>don\xE2\x80\x99t alpha\xE2\x80\x94""bravo "
                          "del\xC2\xAD""ta ec\xE2\x80\x8B""ho</p>"), call));
    REQUIRE_EQ(termsOf(call), std::string("alpha bravo delta dont echo"));
    return true;
}

// decision 3
bool testNonEnglishIsIgnoredSafely()
{
    save_call call;
    REQUIRE(indexOne(wrap("<p>alpha مرحبا بالعالم 中文 bravo</p>"), call));
    REQUIRE_EQ(termsOf(call), std::string("alpha bravo"));
    return true;
}

bool testBrokenBytesDoNotCrash()
{
    resetDb();
    queuePage(1, std::string("<p>alpha\0bravo \xFF\xFE\xC3 delta</p>", 30));
    queuePage(2, wrap("<p>echo</p>"));
    runIndex(1);
    REQUIRE_EQ(saves.size(), 1u);
    REQUIRE_EQ(saves[0].pages.size(), 2u);
    REQUIRE(findPosting(saves[0], "echo", 2) != nullptr);
    return true;
}

// decision 4
std::string nested(int depth)
{
    std::string html;
    for (int i = 0; i < depth; ++i) html += "<div>";
    html += "alpha";
    for (int i = 0; i < depth; ++i) html += "</div>";
    return wrap(html);
}

bool testNormalNesting()
{
    save_call call;
    REQUIRE(indexOne(nested(100), call));
    REQUIRE_EQ(termsOf(call), std::string("alpha"));
    return true;
}

bool testExtremeNestingDoesNotCrash()
{
    resetDb();
    queuePage(1, nested(20000));
    queuePage(2, wrap("<p>bravo</p>"));
    runIndex(1);
    REQUIRE_EQ(saves.size(), 1u);
    REQUIRE_EQ(saves[0].pages.size(), 2u);
    REQUIRE(findPosting(saves[0], "bravo", 2) != nullptr);
    return true;
}

// ============================================================
// G. MANY PAGES, CHECKED AGAINST AN INDEPENDENT MODEL
// ============================================================

bool testRandomPagesAgainstModel()
{
    // words that are not stopwords and that stemming leaves unchanged
    const std::vector<std::string> vocab = {
        "alpha", "bravo", "delta", "echo", "golf", "hotel", "kilo", "lima", "tango", "zulu"};
    const std::vector<std::string> stops = {"the", "and", "a"};

    std::mt19937 rng(12345);   // fixed seed: same pages every run
    std::map<std::int64_t, std::map<std::string, std::vector<std::size_t>>> model;

    resetDb();
    for (int id = 1; id <= 250; ++id)
    {
        std::string body = "<p>";
        const int words = static_cast<int>(rng() % 60);
        for (int pos = 0; pos < words; ++pos)
        {
            if (rng() % 4 == 0)
                body += stops[rng() % stops.size()];
            else
            {
                const std::string& w = vocab[rng() % vocab.size()];
                model[id][w].push_back(static_cast<std::size_t>(pos));
                body += w;
            }
            body += (rng() % 8 == 0) ? "</p><p>" : " ";
        }
        queuePage(id, wrap(body + "</p>"));
    }
    runIndex(3);

    REQUIRE_EQ(saves.size(), 3u);
    std::size_t pages = 0, postings = 0, expected = 0;
    for (const auto& call : saves)
    {
        REQUIRE(checkInvariants(call));
        pages += call.pages.size();
        for (const auto& entry : call.terms)
            for (const auto& p : entry.postings)
            {
                REQUIRE_EQ(join(p.word_positions), join(model[p.page_id][entry.term]));
                ++postings;
            }
    }
    for (const auto& [id, terms] : model)
        expected += terms.size();

    REQUIRE_EQ(pages, 250u);
    REQUIRE_EQ(postings, expected);
    return true;
}

// ============================================================
// H. NOT IMPLEMENTED YET (ranking data)
// ============================================================

bool testFieldCounts()
{
    save_call call;
    REQUIRE(indexOne("<html><head><title>alpha</title></head><body>"
                     "<h1>alpha</h1><h2>alpha alpha</h2></body></html>", call));
    const posting* p = findPosting(call, "alpha", 1);
    REQUIRE(p != nullptr);
    REQUIRE_EQ(p->title_count, 1);
    REQUIRE_EQ(p->h1_count, 1);
    REQUIRE_EQ(p->h2_count, 2);
    return true;
}

bool testWeightAndNorm()
{
    save_call call;
    REQUIRE(indexOne(wrap("<p>alpha alpha bravo</p>"), call));   // 1) index first

    // 2) then check
    const double alpha = 1.0 + std::log(2.0);                    // alpha appears twice

    const posting* a = findPosting(call, "alpha", 1);
    const posting* b = findPosting(call, "bravo", 1);
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);

    REQUIRE(std::abs(a->weight - alpha) < 1e-6);
    REQUIRE(std::abs(b->weight - 1.0) < 1e-6);                   // 1 + log(1)
    REQUIRE(std::abs(call.pages[0].l2_norm - std::sqrt(alpha * alpha + 1.0)) < 1e-6);
    return true;
}

// ============================================================
// MAIN
// ============================================================

int main()
{
    const std::vector<test_case> tests{
        {"Loop: empty db saves nothing (~10 s)", testEmptyDbSavesNothing},
        {"Loop: work arriving late is indexed (~10 s)", testWorkArrivingLateIsIndexed},

        {"Batch: 1 page", testBatchOfOne},
        {"Batch: 99 pages", testBatchOneLess},
        {"Batch: 100 pages", testBatchExactly},
        {"Batch: 101 pages", testBatchOneMore},
        {"Batch: 350 pages", testManyBatches},
        {"Batch: two batches in one call", testTwoBatchesInOneCall},
        {"Db: pages marked indexed, html dropped", testFrontierStateAfterIndexing},
        {"Db: re-crawl replaces the old index", testRecrawlReplacesOldIndex},
        {"Db: duplicate content indexed once", testDuplicateContentIndexedOnce},

        {"Save: fails, retry succeeds", testSaveRetrySucceeds},
        {"Save: 3 failures, page indexed later", testSaveGivesUpThenRecovers},

        {"Zlib: garbage", testGarbageBytes},
        {"Zlib: uncompressed html", testPlainHtmlBytes},
        {"Zlib: truncated", testTruncatedStream},
        {"Zlib: bad checksum", testCorruptedChecksum},

        {"Size: exactly 5 MB", testExactlyFiveMb},
        {"Size: 5 MB + 1 is rejected", testOverFiveMbIsRejected},
        {"Size: 5 MB of real tokens", testFiveMbOfText},
        {"Size: stopword-heavy text scales linearly", testStopwordHeavyTextScalesLinearly},

        {"Text: metadata and clean content", testMetadataAndCleanContent},
        {"Text: exact char offsets", testExactOffsets},
        {"Text: stopwords keep positions", testStopwordsKeepPositions},
        {"Text: stemming merges forms", testStemmingMergesForms},
        {"Text: numbers", testNumbers},
        {"Text: pages with no tokens", testPagesWithNoTokens},
        {"Text: nav/aside/footer/hidden/script skipped", testBoilerplateAndHiddenSkipped},
        {"Text: separators between tags", testSeparators},
        {"Text: glue tag after a block sibling", testGlueTagAfterBlockSibling},
        {"Text: entities and malformed html", testEntitiesAndMalformedHtml},
        {"UTF-8: punctuation and invisible chars", testUtf8Punctuation},
        {"English only: other scripts ignored", testNonEnglishIsIgnoredSafely},
        {"UTF-8: broken bytes do not crash", testBrokenBytesDoNotCrash},
        {"Nesting: 100 levels", testNormalNesting},
        {"Nesting: 20000 levels does not crash", testExtremeNestingDoesNotCrash},

        {"Model: 250 random pages", testRandomPagesAgainstModel},

        {"Ranking: title/h1/h2 counts", testFieldCounts, true},
        {"Ranking: weight and l2_norm", testWeightAndNorm, true},
    };

    int passed = 0, failed = 0, todo = 0;

    for (const auto& test : tests)
    {
        std::cout << "\n[ RUN      ] " << test.name << std::endl;

        bool ok = false;
        try
        {
            ok = test.run();
        }
        catch (const std::exception& e)
        {
            std::cout << "    exception: " << e.what() << '\n';
        }

        if (ok)             { std::cout << "[       OK ] "; ++passed; }
        else if (test.todo) { std::cout << "[   TODO   ] "; ++todo; }
        else                { std::cout << "[  FAILED  ] "; ++failed; }
        std::cout << test.name << std::endl;
    }

    std::cout << "\n================================\n"
              << "Tests passed: " << passed << '\n'
              << "Tests failed: " << failed << '\n'
              << "TODO:         " << todo << '\n'
              << "================================\n";

    return failed == 0 ? 0 : 1;
}

/*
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

    return failed == 0 ? 0 : 1; ;
}
*/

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