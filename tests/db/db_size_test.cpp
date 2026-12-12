// db_size_test - prints how many bytes every table and index of the db takes.
// Read only. Needs SQLite built with SQLITE_ENABLE_DBSTAT_VTAB.
//
// usage: db_size_test <path to db>

#include <SQLiteCpp/SQLiteCpp.h>

#include <cstdint>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

static std::int64_t number(SQLite::Database &db, const std::string &sql)
{
    return db.execAndGet(sql).getInt64();
}

static std::uintmax_t fileSize(const std::string &path)
{
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    return ec ? 0 : size;
}

static void row(const std::string &name, std::int64_t bytes)
{
    std::cout << "  " << std::left << std::setw(36) << name
              << std::right << std::setw(14) << bytes << " B"
              << std::setw(10) << std::fixed << std::setprecision(2)
              << bytes / (1024.0 * 1024.0) << " MB\n";
}

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        std::cerr << "usage: db_size_test <path to db>\n";
        return 2;
    }
    const std::string path = argv[1];

    try
    {
        SQLite::Database db(path, SQLite::OPEN_READONLY);
        SQLite::Transaction snapshot(db); // all numbers come from the same state

        const auto page_size = number(db, "PRAGMA page_size;");
        const auto total = number(db, "PRAGMA page_count;") * page_size;
        const auto free_bytes = number(db, "PRAGMA freelist_count;") * page_size;

        // 1. whole pages owned by each table and index
        std::cout << "=== tables and indexes (bytes on disk) ===\n";
        std::int64_t used = 0;
        SQLite::Statement objects(db,
            "SELECT d.name, COALESCE(s.type, 'table'), SUM(d.pgsize) "
            "FROM dbstat AS d LEFT JOIN sqlite_schema AS s ON s.name = d.name "
            "GROUP BY d.name ORDER BY SUM(d.pgsize) DESC;");
        while (objects.executeStep())
        {
            const auto bytes = objects.getColumn(2).getInt64();
            used += bytes;
            row(objects.getColumn(0).getString() + " (" + objects.getColumn(1).getString() + ")", bytes);
        }

        // 2. data inside the TEXT / BLOB columns (no page overhead)
        std::cout << "\n=== text and blob columns (data only) ===\n";
        SQLite::Statement columns(db,
            "SELECT m.name, c.name FROM sqlite_schema AS m, pragma_table_info(m.name) AS c "
            "WHERE m.type = 'table' AND UPPER(c.type) IN ('TEXT', 'BLOB');");
        while (columns.executeStep())
        {
            const std::string table = columns.getColumn(0).getString();
            const std::string column = columns.getColumn(1).getString();
            row(table + "." + column,
                number(db, "SELECT COALESCE(SUM(LENGTH(CAST(\"" + column +
                           "\" AS BLOB))), 0) FROM \"" + table + "\";"));
        }

        // 3. totals
        std::cout << "\n=== totals ===\n";
        row("tables + indexes", used);
        row("free pages", free_bytes);
        row("other (SQLite bookkeeping)", total - used - free_bytes);
        row("database (page_count * page_size)", total);
        row("main file on disk", static_cast<std::int64_t>(fileSize(path)));
        row("WAL file on disk", static_cast<std::int64_t>(fileSize(path + "-wal")));
        return 0;
    }
    catch (const std::exception &e)
    {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
}