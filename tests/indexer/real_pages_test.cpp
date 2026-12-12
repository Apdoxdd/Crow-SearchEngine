// ============================================================================
// real_pages_test.cpp  -  writes the INPUT / OUTPUT of extract_html_sections()
//                         for a batch of real crawled pages into ONE text file.
//
//   database::getPagesToIndex()        -> a batch of pages (compressed html blob)
//   indexer::decompress_html()         -> the html the parser really receives
//   extract_html_sections()            -> title / h1 / h2 / body
//   everything is saved to  <folder of the db>/parser_io.txt
//
// Only reads. Pages are never marked as indexed. getPagesToIndex() returns only
// pages with isIndexed = 0, and the indexer object opens the db the way the real
// indexer does, so use a temp COPY of the db, never the main one.
//
// USAGE (from the folder where your other tests run)
//   real_pages_test                      first 20 pages
//   real_pages_test --limit 50           first 50 pages
//   real_pages_test --offset 20 --limit 20   the next batch
//   real_pages_test --id 42              one page
//   real_pages_test --url wikipedia      pages whose url contains this text
//   real_pages_test --tidy               saved title/h1/h2/body without blank lines and
//                                        repeated spaces (easier to read; parser output unchanged)
//   real_pages_test --max-html 200000    cut the saved html of big pages (0 = never)
//   real_pages_test --db X --schema Y --out Z --help
// ============================================================================

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif

#include "HTML_Parser.hpp"
#include "indexer.hpp"
#include "database.hpp"
#include "Normalizer.hpp"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace
{

    // ============================================================
    // OPTIONS
    // ============================================================

    struct options
    {
        std::string db_path = "../tests/indexer/temp/search_engine.db";
        std::string schema_path = "db/schema.sql";
        std::string out_path;     // empty = <folder of the db>/parser_io.txt
        std::string url_filter;   // empty = all urls
        std::int64_t id = -1;     // -1 = all pages
        std::int64_t limit = 100; // batch size, -1 = every page
        std::int64_t offset = 0;  // skip the first N pages of the batch source
        std::size_t max_html = 0; // 0 = save the whole html
        bool tidy = false;
        bool help = false;
    };

    void printUsage()
    {
        std::cout
            << "real_pages_test - saves html + parser output of real pages to one text file\n\n"
            << "  --db PATH       db file          (default ../tests/indexer/temp/search_engine.db)\n"
            << "  --schema PATH   schema file      (default db/schema.sql)\n"
            << "  --out PATH      output file      (default <folder of the db>/parser_io.txt)\n"
            << "  --limit N       pages in the batch (default 20, -1 = all)\n"
            << "  --offset N      skip the first N pages\n"
            << "  --id N          only the page with this frontier id\n"
            << "  --url TEXT      only pages whose url contains TEXT\n"
            << "  --max-html N    cut the saved html of a page after N bytes (default 0 = never)\n"
            << "  --tidy          saved title/h1/h2/body: no empty lines, no repeated spaces\n"
            << "  --help          this text\n";
    }

    bool parseArgs(int argc, char **argv, options &o)
    {
        try
        {
            for (int i = 1; i < argc; ++i)
            {
                const std::string a = argv[i];

                auto value = [&]() -> std::string
                {
                    if (i + 1 >= argc)
                        throw std::invalid_argument("missing value after " + a);
                    return argv[++i];
                };

                if (a == "--help" || a == "-h")
                    o.help = true;
                else if (a == "--db")
                    o.db_path = value();
                else if (a == "--schema")
                    o.schema_path = value();
                else if (a == "--out")
                    o.out_path = value();
                else if (a == "--url")
                    o.url_filter = value();
                else if (a == "--id")
                    o.id = std::stoll(value());
                else if (a == "--limit")
                    o.limit = std::stoll(value());
                else if (a == "--offset")
                    o.offset = std::max<std::int64_t>(0, std::stoll(value()));
                else if (a == "--max-html")
                    o.max_html = static_cast<std::size_t>(std::max<long long>(0, std::stoll(value())));
                else if (a == "--tidy")
                    o.tidy = true;
                else
                    throw std::invalid_argument("unknown option " + a);
            }
        }
        catch (const std::exception &e)
        {
            std::cerr << "Argument error: " << e.what() << "\n\n";
            return false;
        }
        return true;
    }

    // ============================================================
    // FILE WRITING
    // ============================================================

    // Keeps the line structure the parser made, removes only what hides it:
    // repeated spaces and empty lines. Used only for the SAVED COPY with --tidy.
    std::string tidyLines(const std::string &s)
    {
        std::string out, line;

        auto flush = [&]()
        {
            std::string t;
            bool pending = false;
            for (unsigned char c : line)
            {
                if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v')
                    pending = !t.empty();
                else
                {
                    if (pending)
                        t += ' ';
                    pending = false;
                    t += static_cast<char>(c);
                }
            }
            if (!t.empty())
            {
                out += t;
                out += '\n';
            }
            line.clear();
        };

        for (char c : s)
        {
            if (c == '\n')
                flush();
            else
                line += c;
        }
        flush();
        return out;
    }

    // One section = a header line with the exact byte count, then the bytes, then one newline.
    void writeSection(std::ostream &f, const std::string &name, const std::string &data,
                      const std::string &note = "")
    {
        f << "@@@ " << name << " (" << data.size() << " bytes" << note << ") @@@\n";
        f.write(data.data(), static_cast<std::streamsize>(data.size()));
        f << "\n";
    }

    void writeFileHeader(std::ostream &f, const options &opt, const std::filesystem::path &out_path)
    {
        f << "PARSER INPUT / OUTPUT SAMPLE\n"
          << "function : extract_html_sections(html, body, title, h1, h2)\n"
          << "db       : " << opt.db_path << "\n"
          << "file     : " << out_path.string() << "\n"
          << "batch    : limit " << opt.limit << ", offset " << opt.offset
          << (opt.id >= 0 ? ", id " + std::to_string(opt.id) : std::string())
          << (opt.url_filter.empty() ? std::string() : ", url contains \"" + opt.url_filter + "\"") << "\n"
          << "saved    : " << (opt.tidy ? "title/h1/h2/body TIDIED (no empty lines, no repeated spaces)" : "title/h1/h2/body EXACTLY as returned by the parser") << "\n\n"
          << "HOW TO READ THIS FILE\n"
          << "  Every page starts with  @@@@@@@@ PAGE <id> @@@@@@@@  and ends with  @@@@@@@@ END PAGE <id> @@@@@@@@\n"
          << "  Inside a page every section starts with a line  @@@ NAME (N bytes) @@@\n"
          << "  followed by exactly N bytes of data and one extra newline (so a script can read it by length).\n"
          << "  INPUT html          = the uncompressed html the parser received\n"
          << "  OUTPUT title/h1/h2/body = what the parser returned for it\n"
          << "  Compare INPUT html with OUTPUT body: what is missing, what is extra, how words are joined or split.\n\n";
    }

    // ============================================================
    // RUN
    // ============================================================

    int run(const options &opt)
    {
        Normalizer Normalizer;
        if (!std::filesystem::exists(opt.db_path))
        {
            std::cerr << "Database not found: " << opt.db_path << "\n"
                      << "Run the crawler on a temp copy of the db first, or pass --db PATH.\n";
            return 2;
        }

        std::filesystem::path out_path = opt.out_path;
        if (out_path.empty())
            out_path = std::filesystem::path(opt.db_path).parent_path() / "parser_io.txt";

        try
        {
            // ---- 1. a batch of pages ------------------------------------------------
            // getPagesToIndex(limit, pages) has no offset and no filter, so with --offset,
            // --id or --url the extra pages are fetched and skipped here.
            database reader(opt.db_path, opt.schema_path, db_mode::read_only);

            int fetch = INT_MAX;
            if (opt.id < 0 && opt.url_filter.empty() && opt.limit >= 0)
                fetch = static_cast<int>(std::min<std::int64_t>(INT_MAX, opt.offset + opt.limit));

            std::vector<page_to_index> pages;
            if (!reader.getPagesToIndex(fetch, pages))
            {
                std::cerr << "getPagesToIndex() failed (see the message above)\n";
                return 2;
            }
            std::cout << "getPagesToIndex() returned " << pages.size() << " pages\n";

            // same decompress function, same 5 MB limit as the real indexer
            indexer worker(opt.db_path, opt.schema_path);

            // ---- 2. the output file ------------------------------------------------
            if (!out_path.parent_path().empty())
                std::filesystem::create_directories(out_path.parent_path());

            std::ofstream file(out_path, std::ios::binary);
            if (!file)
            {
                std::cerr << "Cannot write " << out_path.string() << "\n";
                return 2;
            }
            writeFileHeader(file, opt, out_path);

            // ---- 3. every page: decompress -> parse -> save -------------------------
            std::int64_t skipped = 0, written = 0, failed = 0;

            for (page_to_index &page : pages)
            {
                if (opt.id >= 0 && page.id != opt.id)
                    continue;
                if (!opt.url_filter.empty() && page.url.find(opt.url_filter) == std::string::npos)
                    continue;
                if (skipped < opt.offset)
                {
                    ++skipped;
                    continue;
                }
                if (opt.limit >= 0 && written >= opt.limit)
                    break;
                ++written;

                std::string html = std::move(page.html); // the compressed blob
                const std::size_t stored_bytes = html.size();
                const bool ok = worker.decompress_html(html); // now the real html

                file << "@@@@@@@@ PAGE " << page.id << " @@@@@@@@\n"
                     << "id  : " << page.id << "\n"
                     << "url : " << page.url << "\n";

                if (!ok)
                {
                    ++failed;
                    file << "DECOMPRESS FAILED (stored blob " << stored_bytes << " bytes): "
                                                                                 "not zlib data, corrupted, or more than 5 MB\n"
                         << "@@@@@@@@ END PAGE " << page.id << " @@@@@@@@\n\n";
                    //std::cout << "id " << page.id << "  DECOMPRESS FAILED  " << page.url << "\n";
                    continue;
                }

                std::string body, title, h1, h2;
                const auto t0 = std::chrono::steady_clock::now();
                extract_html_sections(html, body, title, h1, h2);
                Normalizer.clean_whitespace(body);

                const double ms = std::chrono::duration<double, std::milli>(
                                      std::chrono::steady_clock::now() - t0)
                                      .count();

                file << "html_bytes : " << html.size() << " (stored " << stored_bytes << " compressed)\n"
                     << "body_bytes : " << body.size() << "\n"
                     << "parse_ms   : " << ms << "\n\n";

                // the INPUT (optionally cut, the real size is in html_bytes above)
                if (opt.max_html > 0 && html.size() > opt.max_html)
                    writeSection(file, "INPUT html", html.substr(0, opt.max_html),
                                 ", CUT from " + std::to_string(html.size()));
                else
                    writeSection(file, "INPUT html", html);

                // the OUTPUT
                writeSection(file, "OUTPUT title", opt.tidy ? tidyLines(title) : title);
                writeSection(file, "OUTPUT h1", opt.tidy ? tidyLines(h1) : h1);
                writeSection(file, "OUTPUT h2", opt.tidy ? tidyLines(h2) : h2);
                writeSection(file, "OUTPUT body", opt.tidy ? tidyLines(body) : body);

                file << "@@@@@@@@ END PAGE " << page.id << " @@@@@@@@\n\n";

                //std::cout << "id " << page.id << "  html " << html.size() << " B -> body " << body.size()
                         // << " B  " << ms << " ms  " << page.url << "\n";
            }

            file.close();

            std::cout << "\nPages written : " << written << "  (" << failed << " could not be decompressed)\n"
                      << "File          : " << out_path.string() << "  ("
                      << std::filesystem::file_size(out_path) / 1024 << " KB)\n";

            if (written == 0)
                std::cout << "No page matched. Did the indexer already run on this db (isIndexed = 1), "
                             "or is --id / --url / --offset too strict?\n";

            return 0;
        }
        catch (const std::exception &e)
        {
            std::cerr << "\n[EXCEPTION] " << e.what() << "\n"
                      << "If the schema file was not found, pass --schema ../db/schema.sql\n";
            return 2;
        }
    }

} // namespace

#include "indexer.hpp"
#include <SQLiteCpp/SQLiteCpp.h>

#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

struct DbStats
{
    std::uintmax_t file_bytes = 0;
    std::int64_t terms = 0;
    std::int64_t indexed_pages = 0;
    std::int64_t crawled_pages = 0;
    std::int64_t empty_body_pages = 0;
    std::int64_t freelist_bytes = 0;
    std::int64_t html_bytes = 0;
    std::uintmax_t wal_bytes = 0;
};

static DbStats get_db_stats(const std::string &db_path)
{
    DbStats stats;
    std::error_code ec;
    stats.file_bytes = fs::file_size(db_path, ec);

    SQLite::Database db(db_path, SQLite::OPEN_READONLY);
    stats.terms = db.execAndGet("SELECT COUNT(*) FROM tokens;").getInt64();
    stats.indexed_pages = db.execAndGet("SELECT COUNT(*) FROM pages;").getInt64();
    stats.crawled_pages = db.execAndGet("SELECT COUNT(*) FROM frontier WHERE isCrawled = 1;").getInt64();
    stats.empty_body_pages = db.execAndGet(
                                   "SELECT COUNT(*) FROM pages WHERE TRIM(content) = '';")
                                 .getInt64();

    // space freed by indexing but not returned to the OS
    stats.freelist_bytes =
        db.execAndGet("PRAGMA freelist_count;").getInt64() *
        db.execAndGet("PRAGMA page_size;").getInt64();

    // html still waiting to be indexed
    stats.html_bytes = db.execAndGet(
                             "SELECT COALESCE(SUM(LENGTH(html)), 0) FROM frontier;")
                           .getInt64();

    // WAL file size, stays 0 if there is no WAL file
    const auto wal = fs::file_size(db_path + "-wal", ec);
    if (!ec)
        stats.wal_bytes = wal;

    return stats;
}

static void print_db_stats(const std::string &label, const DbStats &s)
{
    std::cout << "=== " << label << " ===\n"
              << "  db_size_bytes    : " << s.file_bytes << "\n"
              << "  terms            : " << s.terms << "\n"
              << "  indexed_pages    : " << s.indexed_pages << "\n"
              << "  crawled_pages    : " << s.crawled_pages << "\n"
              << "  empty_body_pages : " << s.empty_body_pages << "\n"
              << "  freelist_bytes   : " << s.freelist_bytes << "\n"
              << "  html_bytes       : " << s.html_bytes << "\n"
              << "  wal_bytes        : " << s.wal_bytes << "\n";
}

int main(int argc, char **argv)
{
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif

    // parse once, so run(), idx and the stats all use the same db
    options opt;
    if (!parseArgs(argc, argv, opt))
    {
        printUsage();
        return 2;
    }
    if (opt.help)
    {
        printUsage();
        return 0;
    }

    const std::string db_path = opt.db_path;

    if (!fs::exists(db_path))
    {
        std::cerr << "DB file not found: " << db_path << "\n";
        return 1;
    }

    // base name of the output files (--out, or parser_io.txt next to the db)
    const fs::path out_base = opt.out_path.empty()
                                  ? fs::path(db_path).parent_path() / "parser_io.txt"
                                  : fs::path(opt.out_path);

    indexer idx(db_path, opt.schema_path);

    print_db_stats("BEFORE index(1)", get_db_stats(db_path));

    for (int i = 0; i < 12; i++)
    {
        // one file per batch: parser_io_1.txt, parser_io_2.txt, ...
        fs::path out = out_base;
        out.replace_filename(out_base.stem().string() + "_" + std::to_string(i + 1) +
                             out_base.extension().string());
        opt.out_path = out.string();

        // do not index a batch that was not saved
        if (run(opt) != 0)
        {
            std::cerr << "Parser test failed on batch " << i + 1 << ", stopping.\n";
            return 2;
        }

        idx.index(1);
        print_db_stats("AFTER index(1)", get_db_stats(db_path));
    }
    return 0;
}