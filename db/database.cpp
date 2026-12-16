#include "database.hpp"
#include "SQLiteCpp/Column.h"
#include "SQLiteCpp/Transaction.h"

#include <chrono>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <climits>
#include <cstdint>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>
#include <unordered_set>
#include <algorithm>
#include <utility>
#include <charconv>
#include <cmath>
#include <functional>
#include <limits>
#include <thread>
#include <chrono>
#include <random>
#include <iterator>

namespace 
{
		// "0,4,9" -> {0, 4, 9}
	void splitInts(const std::string& text, std::vector<unsigned int>& out)
	{
		out.clear();
		const char* p = text.data();
		const char* end = p + text.size();

		while (p < end)
		{
			unsigned int value = 0;
			const auto result = std::from_chars(p, end, value);
			if (result.ec != std::errc())
				break;

			out.push_back(value);
			p = result.ptr;
			if (p < end && *p == ',')
				++p;
		}
	}

	// read a blob column byte by byte and skip null blobs -> turn into string 
	std::string blobToString(const SQLite::Column& column)
	{
		if (column.isNull())
			return {};

		const void *data = column.getBlob();
		if (!data)
			return {};

		return std::string(
				static_cast<const char*> (data),
				static_cast<std::size_t>(column.getBytes())
				);

	}

	//turns the positons returned by the indexer from ints {0, 1, 5, 6} into string as "0,1,5,6"
	void joinInts(const std::vector<size_t>& values, std::string& out)
	{
		out.clear();

		// the longest int is "18446744073709551615" (20 chars), so 20 can never overflow
		char buffer[20];

		for (std::size_t i = 0; i < values.size(); ++i)
		{
			if (i != 0)
				out += ',';

			const auto result = std::to_chars(buffer, buffer + sizeof(buffer), values[i]);
			out.append(buffer, result.ptr);
		}
	}



	// why a posting can't be stored, or nullptr if it is fine.
	// these are the rules the schema enforces (counts >= 0, weight >= 0), found
	// here first so one bad posting skips ITS PAGE instead of failing the batch,
	// plus the one SQL can't check: both lists the same length.
	// the order of the positions is not checked, and a size_t can't be negative
	const char* postingProblem(const posting& p)
	{
		if (p.word_positions.empty())
			return "no positions";

		if (p.word_positions.size() != p.char_positions.size())
			return "word_positions and char_positions differ in length";

		if (p.title_count < 0 || p.h1_count < 0 || p.h2_count < 0)
			return "negative title/h1/h2 count";

		// isfinite rejects NaN and inf, which a plain "< 0" test would let through
		if (!std::isfinite(p.weight) || p.weight < 0)
			return "weight is negative or not a finite number";

		return nullptr;
	}
	// a page can only be saved if it has the id and hash the guarded update needs.
	// content may be empty (a page with zero tokens is legitimate)
	bool isUsablePage(const indexed_page& page)
	{
		return page.id > 0 &&
			!page.url.empty() &&
			!page.contentHash.empty() &&
			page.token_count >= 0 &&
			std::isfinite(page.l2_norm) &&
			page.l2_norm >= 0;
	}

		////////////////////////////////// RETRY BACKOFF ////////////////////////////////////

	// seconds since 1970, the same clock retryAfter is stored in
	std::int64_t nowSeconds()
	{
		return std::chrono::duration_cast<std::chrono::seconds>(
				std::chrono::system_clock::now().time_since_epoch()).count();
	}
	// milliseconds since 1970, the same clock hosts.nextAllowedAt is stored in
	std::int64_t nowMilliseconds()
	{
		return std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::system_clock::now().time_since_epoch()).count();
	}

	// a url handed out by claimUrlsToCrawl is not handed out again for this long.
	// longer than the 70 s download timeout plus the time a result waits for its batch
	constexpr std::int64_t CLAIM_LEASE_SECONDS = 120;

	// wait after the 1st, 2nd, 3rd ... failure: 1 min, 10 min, 1 h, 6 h, 1 day, 1 day
	// the 7th failure (MAX_CRAWL_FAILURES) retires the url, so it has no entry here
	constexpr std::int64_t NORMAL_LADDER[] = {60, 600, 3600, 21600, 86400, 86400};
	static_assert(std::size(NORMAL_LADDER) == MAX_CRAWL_FAILURES - 1,
			"one wait for every failure that is allowed to retry");

	// 403 gets fewer attempts: 5 min, 10 min, 1 h, 6 h, and the 5th failure retires it
	constexpr std::int64_t BLOCKED_LADDER[] = {300, 600, 3600, 21600};
	constexpr int MAX_BLOCKED_FAILURES = 5;
	static_assert(std::size(BLOCKED_LADDER) == MAX_BLOCKED_FAILURES - 1,
			"one wait for every failure that is allowed to retry");

	// a rate limited site is never retried sooner than this
	constexpr std::int64_t RATE_LIMIT_FLOOR = 300;

	struct retry_decision
	{
		bool retire = false;                 // true = never crawl this url again
		std::int64_t delaySeconds = 0;       // wait before the next attempt (ignored when retired)
	};

	// 'failures' counts THIS failure too (1 = it just failed for the first time)
	retry_decision decideRetry(fail_kind kind, int failures)
	{
		if (failures < 1)
			failures = 1;

		// retrying can never help, retire on the spot
		if (kind == fail_kind::permanent)
			return {true, 0};

		if (kind == fail_kind::blocked)
		{
			if (failures >= MAX_BLOCKED_FAILURES)
				return {true, 0};

			return {false, BLOCKED_LADDER[failures - 1]};
		}

		// normal and rate_limited share one ladder
		if (failures >= MAX_CRAWL_FAILURES)
			return {true, 0};

		std::int64_t delay = NORMAL_LADDER[failures - 1];

		// rate limited: the first waits are too short, lift them to the floor
		if (kind == fail_kind::rate_limited)
			delay = std::max(delay, RATE_LIMIT_FLOOR);

		return {false, delay};
	}

	// adds up to 20% random extra so urls that failed together do not all come back
	// in the same second. thread_local so no lock is needed
	std::int64_t withJitter(std::int64_t seconds)
	{
		thread_local std::mt19937_64 rng{std::random_device{}()};
		std::uniform_int_distribution<std::int64_t> extra(0, seconds / 5);
		return seconds + extra(rng);
	}
		// "https://User@WWW.Example.com:8080/a?b#c" -> "www.example.com"
	// a url with no scheme ("example.com/a") works too. returns "" if there is no host
	std::string hostOf(const std::string& url)
	{
		// skip "scheme://", but only if it comes before any / ? #
		// ("example.com/?u=http://x" has no scheme)
		std::size_t begin = 0;
		const std::size_t scheme = url.find("://");
		const std::size_t firstDelimiter = url.find_first_of("/?#");

		if (scheme != std::string::npos &&
			(firstDelimiter == std::string::npos || scheme < firstDelimiter))
			begin = scheme + 3;

		// the host part ends at the first / ? or #
		std::size_t end = url.find_first_of("/?#", begin);
		if (end == std::string::npos)
			end = url.size();

		std::string host = url.substr(begin, end - begin);

		// drop "user:password@"
		const std::size_t at = host.rfind('@');
		if (at != std::string::npos)
			host.erase(0, at + 1);

		// drop ":port". an ipv6 host like [::1] keeps its brackets and its colons
		if (!host.empty() && host.front() == '[')
		{
			const std::size_t close = host.find(']');
			if (close != std::string::npos)
				host.erase(close + 1);
		}
		else
		{
			const std::size_t colon = host.find(':');
			if (colon != std::string::npos)
				host.erase(colon);
		}

		// "example.com." is the same host as "example.com"
		while (!host.empty() && host.back() == '.')
			host.pop_back();

		for (char& c : host)
			if (c >= 'A' && c <= 'Z')
				c = static_cast<char>(c + 32);

		return host;
	}

}

				


database::database(const std::string& dbPath, const std::string& schemaPath, db_mode mode)
    : _db(dbPath,
          mode == db_mode::read_only
              ? SQLite::OPEN_READONLY
              : (SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE))
{

		_db.exec("PRAGMA busy_timeout = 180000;");
	// read-only connections stop here: no schema, no WAL switch, no writes
	if (mode == db_mode::read_only)
		return;

	_db.exec("PRAGMA foreign_keys = ON;");
	_db.exec("PRAGMA journal_mode = WAL;");
	_db.exec("PRAGMA synchronous = NORMAL;");

	_db.exec("PRAGMA journal_size_limit = 67108864;");

	std::ifstream schemaFile(schemaPath);

	if (!schemaFile.is_open())
	{
		throw std::runtime_error(
				"Failed to open database schema: " + schemaPath 
				);
	}

	std::stringstream buffer;
	buffer<<schemaFile.rdbuf();

	if (schemaFile.bad())
	{
		throw std::runtime_error(
				"Failed to read database schema: " + schemaPath 
				);
	}

	SQLite::Transaction transaction(_db);

	_db.exec(buffer.str());
	transaction.commit();
	// Add failCount column if it doesn't exist.
{
    SQLite::Statement query(_db,
        "PRAGMA table_info(frontier)");

    bool columnExists = false;

    while (query.executeStep())
    {
        if (query.getColumn("name").getString() == "failCount")
        {
            columnExists = true;
            break;
        }
    }

    if (!columnExists)
    {
        _db.exec(
            "ALTER TABLE frontier "
            "ADD COLUMN failCount INTEGER NOT NULL DEFAULT 0"
        );
    }
}
}

void database::checkpoint() noexcept
{
    // best effort: a blocked or failed checkpoint is harmless, the next one retries
    try { _db.exec("PRAGMA wal_checkpoint(TRUNCATE);"); }
    catch (...) {}
}

bool database::saveCrawledPages(
		const std::vector<html_url>& html_urls,
		const std::vector<page_links>& extracted_links
		)
{
	try 
	{
		SQLite::Transaction transaction(_db, SQLite::TransactionBehavior::IMMEDIATE);
		// One transaction for the entire batch

		// one clock reading for the whole batch, every failed url is timed from it
		const std::int64_t now = nowSeconds();
		const std::int64_t nowMs = nowMilliseconds();


		/* check if hash already exists if so drop row 
		 * 	if no match exist insert the url
		 * check if url exists if so update that url hash and content
		 * if insert or update succeeds rerturn the ID
		 * returns true if entire batch suceeded or some entires were dropped but everthing
		 * worked fine
		 *
		 */

		SQLite::Statement savePage(
    			_db,
    			"INSERT INTO frontier (url, html, contentHash, isCrawled, host_id) "
    			"SELECT ?1, ?2, ?3, 1, (SELECT id FROM hosts WHERE host = ?4) "
    			"WHERE NOT EXISTS ("
    			"    SELECT 1 FROM frontier "
    			"    WHERE contentHash = ?3 AND url != ?1"
    			") "
    			"ON CONFLICT(url) DO UPDATE SET "
    			"html = excluded.html, "
    			"contentHash = excluded.contentHash, "
    			"isCrawled = 1, "
    			"isIndexed = CASE WHEN contentHash IS excluded.contentHash "
    			"            THEN isIndexed ELSE 0 END, "
    			"failCount = 0, "
    			"retryAfter = 0, "
    			"host_id = COALESCE(host_id, excluded.host_id) "
    			"RETURNING id;"
		);
		// mark a url that had its content the same as another as crawled so we dont keep on crawling it over and over 
		//
		SQLite::Statement markCrawled(
    			_db,
    			"UPDATE frontier "
    			"SET isCrawled = 1, isIndexed = 1, failCount = 0 "
    			"WHERE url = ?;"
		);

				// reads how many times a url already failed, so the wait can be picked
		// from the ladder. a url with no row returns nothing
		SQLite::Statement getFailCount(
				_db,
				"SELECT failCount FROM frontier WHERE url = ?;"
		);

		// records one failed crawl: the new count, when the url may be tried again,
		// and retires it (marks it crawled + indexed so no queue picks it) when
		// ?3 = 1. every right-hand side sees the OLD row, so isCrawled = 0 is the
		// state from before this update
		SQLite::Statement markFailed(
				_db,
				"UPDATE frontier SET "
				"failCount = ?1, "
				"retryAfter = ?2, "
				"isCrawled = CASE "
				"    WHEN isCrawled = 0 AND ?3 = 1 THEN 1 "
				"    ELSE isCrawled "
				"END, "
				"isIndexed = CASE "
				"    WHEN isCrawled = 0 AND ?3 = 1 THEN 1 "
				"    ELSE isIndexed "
				"END "
				"WHERE url = ?4;"
		);
		// a host that said "slow down" (429/503) or "go away" (401/403) waits as a whole,
		// not just the url that failed. MAX so a wait that is already longer is never shortened
		SQLite::Statement penalizeHost(
				_db,
				"UPDATE hosts SET nextAllowedAt = MAX(nextAllowedAt, ?1) "
				"WHERE id = (SELECT host_id FROM frontier WHERE url = ?2);"
		);

        	// the stored page text and postings describe the OLD content: remove them
		// when this url comes back with a different hash. "IS NOT" also matches a
		// NULL hash, and nothing happens if the url is new or unchanged.
		// postings go with it (ON DELETE CASCADE)
		SQLite::Statement dropStalePage(
			_db,
			"DELETE FROM pages WHERE id = ("
			"    SELECT id FROM frontier WHERE url = ?1 AND contentHash IS NOT ?2"
			");"
		);


		// when inserting a url after it was discovered (not yet crawled) so we only insert urls that are unique`
		SQLite::Statement insertUrl(
        		_db,
            		"INSERT INTO frontier (url, host_id) "
            		"VALUES (?1, (SELECT id FROM hosts WHERE host = ?2)) "
            		"ON CONFLICT(url) DO NOTHING "
            		"RETURNING id;"
        	);

		// a host row has to exist before a frontier row can point to it. a host that
		// already exists is ignored
		SQLite::Statement insertHost(
				_db,
				"INSERT INTO hosts (host) VALUES (?) "
				"ON CONFLICT(host) DO NOTHING;"
		);

        	// fetches the id of a url that already existed
        	SQLite::Statement getId(
            		_db,
            		"SELECT id FROM frontier WHERE url = ?;"
        	);
		
		//record 1 source -> for multi target edges, do nothing for duplicates
		//exec() returns 1 for a new edge and zero for an old one
        	SQLite::Statement insertLink(
            		_db,
            		"INSERT INTO page_links (source_id, target_id) "
            		"VALUES (?, ?) "
            		"ON CONFLICT(source_id, target_id) DO NOTHING;"
        	);

        	// Adds a delta to a url's frequency (relative, not overwrite).
        	SQLite::Statement applyFrequency(
            		_db,
            		"UPDATE frontier "
            		"SET frequency = frequency + ? "
            		"WHERE id = ?;"
        	);

        	////////////////////////////////// URL TO ID ////////////////////////////////////
        	// get how many links we will see, to set the map size so that the map doesnt re-hash as it grows
        	std::size_t totalLinks = 0;
		for (const auto& page : extracted_links)
    		totalLinks += page.links.size() + 1;        // +1 for the source url itself
    							    
		// pages_links stores (source_id, targer_id), but crawler gets us ids as strings
		// this blocks transaltes the string-urls into the ids that are stored in db 
		// creates the db row if the urls is new
		// throws if theres a db error which could be by hardware

    		// reserving the map
    		std::unordered_map<std::string, std::int64_t> urlCache;
		urlCache.reserve(html_urls.size() + totalLinks);

		// makes sure the host of a url has a row in 'hosts' and returns the host name.
		// each host is inserted once per batch, then remembered
		std::unordered_set<std::string> knownHosts;
		auto hostOfUrl = [&](const std::string& url) -> std::string
		{
			std::string host = hostOf(url);

			if (knownHosts.insert(host).second)
			{
				insertHost.bind(1, host);
				insertHost.exec();
				insertHost.reset();
			}
			return host;
		};


		// Returns the id for a url, creating the frontier row if it doesn't exist.
		// 'inserted' is set to true only if THIS call created the row.
		auto getorcreateid = [&](const std::string& url, bool& inserted) -> std::int64_t
		{
			auto it = urlCache.find(url);
    			if (it != urlCache.end())
    			{
        			inserted = false;                       // cache hit: no database work
        			return it->second;
    			}
			std::int64_t id {0};
			
			insertUrl.bind(1, url);
			insertUrl.bind(2, hostOfUrl(url));
    			if (insertUrl.executeStep())
    			{
        			inserted = true;                        // a row came back: newly created
        			id = insertUrl.getColumn(0).getInt64();
        			insertUrl.reset();
    			}
    			else
    			{
        			inserted = false;                       // no row back: it already existed
        			insertUrl.reset();
        			getId.bind(1, url);
        			if (!getId.executeStep())
        			{
            				getId.reset();
            				throw std::runtime_error("Failed to retrieve URL ID: " + url);
        			}
        			id = getId.getColumn(0).getInt64();
        			getId.reset();
    			}
			urlCache.emplace(url, id);
			return id;
		};

////////////////////////////////// SAVE PAGES ////////////////////////////////////
    			// runs before the upsert overwrites the old hash. hash is bound as a BLOB
    			std::unordered_set<std::string> skippedUrls;

			for (const auto& page : html_urls)
			{
    				// A URL is required to identify which frontier entry failed.
    				if (page.url.empty())
    				{
        				//std::cerr << "Skipping page with empty URL\n";
        				continue;
    				}

    				// Empty HTML means the crawler failed to retrieve the document.
    				if (page.html.empty())
    				{
        				// failures so far + this one. a url with no row counts as the first
        				int failures = 1;

        				getFailCount.bind(1, page.url);
        				if (getFailCount.executeStep())
            				failures = getFailCount.getColumn(0).getInt() + 1;
        				getFailCount.reset();

        				// the worker told us why it failed, decideRetry turns that into a wait
        				const retry_decision decision = decideRetry(page.kind, failures);

        				// a retired url never comes back, so its retry time doesn't matter (0)
        				const std::int64_t retryAt = decision.retire
            				? 0
            				: now + withJitter(decision.delaySeconds);

        				markFailed.bind(1, failures);
        				markFailed.bind(2, retryAt);
        				markFailed.bind(3, decision.retire ? 1 : 0);
        				markFailed.bind(4, page.url);
        				markFailed.exec();
        				markFailed.reset();
        				        				if (page.kind == fail_kind::rate_limited ||
        				    page.kind == fail_kind::blocked)
        				{
        					// the url's own wait, or the 5 minute floor if the url was retired
        					const std::int64_t hostWaitSeconds = decision.retire
        						? RATE_LIMIT_FLOOR
        						: decision.delaySeconds;

        					penalizeHost.bind(1, nowMs + withJitter(hostWaitSeconds) * 1000);
        					penalizeHost.bind(2, page.url);
        					penalizeHost.exec();
        					penalizeHost.reset();
        				}

        				// Do not save links extracted from a failed document.
        				skippedUrls.insert(page.url);

        				continue;
    				}


    // Other invalid data is skipped, but does not count as a crawl failure.
    if (page.contentHash.empty() ||
        page.html.size() > static_cast<std::size_t>(INT_MAX))
    {
        //std::cerr << "Skipping invalid page: " << page.url << '\n';

        skippedUrls.insert(page.url);
        continue;
    }
			dropStalePage.bind(1, page.url);
			dropStalePage.bind(2, page.contentHash.data(),
					static_cast<int>(page.contentHash.size()));
			dropStalePage.exec();
			dropStalePage.reset();


    			savePage.bind(1, page.url);
    			savePage.bind(2, page.html.data(), static_cast<int>(page.html.size()));
    			savePage.bind(3, page.contentHash.data(),
                  	static_cast<int>(page.contentHash.size()));
                  	savePage.bind(4, hostOfUrl(page.url));

                  	if (savePage.executeStep())
    			{
        			// a row came back: the page was inserted or updated
        			// remember its id so the link step needs no lookup for it
        			urlCache[page.url] = savePage.getColumn(0).getInt64();
        			savePage.reset();
			}
			else 
    			{
        			// no row back: this content already exists under another
        			// don't store the content, just mark the url crawled
        			savePage.reset();

        			markCrawled.bind(1, page.url);
        			markCrawled.exec();
        			markCrawled.reset();

        			skippedUrls.insert(page.url);
    			}
		}

////////////////////////////////// SAVE LINKS //////////////////////////////////////////
///// how many new references each existing url gained during this batch
/// put every linked URL into frontier so crawler crawls it later, record each source->pair in page_links
/// calc how many refernces each existing url gained, not updated in database yet

		std::unordered_map<std::int64_t, std::int64_t> frequencyDelta;
		for (const auto& page : extracted_links)
		{
			// bad entry: no source url
    			if (page.url.empty())
    			{
        			//std::cerr << "Skipping link entry with empty source URL\n";
        			continue;
    			}
    			// invalid or duplicate-content page: don't save its links
    			if (skippedUrls.count(page.url))
        		continue;

        		// validate ALL links before touching the database,
    			// so a bad entry saves nothing at all
    			const bool hasEmptyLink = std::any_of(
        			page.links.begin(), page.links.end(),
        			[](const std::string& l) { return l.empty(); });

    			if (hasEmptyLink)
    			{
        			//std::cerr << "Skipping link entry with an empty link: "
                  		//	  << page.url << '\n';
        			continue;
    			}
    			bool sourceInserted = false;
    			const std::int64_t sourceId = getorcreateid(page.url, sourceInserted);

			for (const auto& link : page.links)
			{
        			// a page referencing itself isnt referenced by others
        			if (link == page.url)
            				continue;

        			bool targetInserted = false;
        			const std::int64_t targetId = getorcreateid(link, targetInserted);

        			insertLink.bind(1, sourceId);
        			insertLink.bind(2, targetId);
        			const int changed = insertLink.exec();      // 1 = new edge, 0 = already there
        			insertLink.reset();

				// a brand-new url already starts at frequency 1 (its first referrer),
        			// so only new edges to exisitng urls add to the count
        			if (changed > 0 && !targetInserted)
            				++frequencyDelta[targetId];
    			}
		}

////////////////////////////////// APPLY FREQUENCY ///////////////////////////////////////
// add each target's accumulated count to its row, one UPDATE per distinct target
		for (const auto& [id, delta] : frequencyDelta)
		{
    			applyFrequency.bind(1, delta);
    			applyFrequency.bind(2, id);
    			applyFrequency.exec();
    			applyFrequency.reset();
		}
		transaction.commit();
		return true;
	}
	catch (const SQLite::Exception& e)
	{
		std::cerr << "saveCrawledPages SQLite error " << e.getErrorCode()
		          << " (extended " << e.getExtendedErrorCode() << "): "
		          << e.what() << '\n';
		return false;
	}
	catch (const std::exception& e)
	{
		std::cerr<<"saveCrawledPages failed: "<<e.what()<<std::endl;
		std::this_thread::sleep_for(std::chrono::milliseconds(1000));
		return false;
	}
}

bool database::getUrlsToCrawl(
		int limit,
		std::vector<std::string>& urls
		)
{
	/* returns up to 'limit' urls that were discovered but not crawled yet
	 * 	most referenced urls come first (highest frequency)
	 * 	urls with the same frequency come in the order they were discovered
	 * returns true if the query worked (even if the queue is empty)
	 * returns false only if a db error happened, urls is empty in that case
	 * only reads, never changes the db, so it also works on a read_only connection
	 */

	// start from a clean output so old contents never leak into the result
	urls.clear();

	// nothing was asked for: a successful, empty answer
	if (limit <= 0)
		return true;

	try
	{
		// no transaction as it would it would take the writing when i dont need it

		////////////////////////////////// QUERY ////////////////////////////////////
		// "isCrawled = 0" matches the partial index idx_frontier_queue. retryAfter is
		// the third column of that index, so the "wait is over" check is done inside
		// the index and urls still cooling down are skipped without reading their rows.
		// ORDER BY frequency DESC, id follows the index order, so there is no sorting
		SQLite::Statement query(
				_db,
				"SELECT url FROM frontier "
				"WHERE isCrawled = 0 AND retryAfter <= ?1 "
				"ORDER BY frequency DESC, id "
				"LIMIT ?2;"
				);

		query.bind(1, nowSeconds());
		query.bind(2, limit);

		////////////////////////////////// READ ROWS ////////////////////////////////////

		// reserve so the vector doesn't regrow as rows come in, but cap it so a
		// huge 'limit' (e.g. INT_MAX) can't allocate a huge block up front
		urls.reserve(std::min<std::size_t>(static_cast<std::size_t>(limit), 4096));

		// each row is one url, rows already arrive in the order we want
		while (query.executeStep())
			urls.emplace_back(query.getColumn(0).getString());

		return true;
	}
	catch (const SQLite::Exception& e)
	{
		// partial results must not be handed out as if they were complete
		urls.clear();

		std::cerr << "getUrlsToCrawl SQLite error " << e.getErrorCode()
		          << " (extended " << e.getExtendedErrorCode() << "): "
		          << e.what() << '\n';
		return false;
	}
	catch (const std::exception& e)
	{
		urls.clear();

		std::cerr << "getUrlsToCrawl failed: " << e.what() << std::endl;
		return false;
	}
}

bool database::claimUrlsToCrawl(
		int limit,
		const std::unordered_set<std::int64_t>& busyHosts,
		std::int64_t hostDelayMs,
		std::vector<claimed_url>& claimed
		)
{
	/* hands out up to 'limit' urls to crawl, at most ONE per host
	 * 	only hosts whose wait is over (hosts.nextAllowedAt) are looked at
	 * 	of each host the best url whose own wait is over (retryAfter) is taken
	 * 	hosts in 'busyHosts' (the manager already has enough downloads running there) get nothing
	 * 	the best urls come first: highest frequency, then lowest id
	 *
	 * every url handed out is LEASED: its retryAfter moves CLAIM_LEASE_SECONDS ahead, so the
	 * next call cannot hand out the same url while it is still downloading. the result of the
	 * download replaces the lease (a success sets 0, a failure sets its own wait) and if the
	 * result never arrives the lease just runs out.
	 * every host that gave a url waits hostDelayMs before it is asked again
	 *
	 * returns true if it worked (even if nothing was handed out)
	 * returns false only if a db error happened, claimed is empty and nothing was changed
	 */

	claimed.clear();

	if (limit <= 0)
		return true;

	try
	{
		// IMMEDIATE: the write lock is taken first, so what is picked below cannot be
		// changed by anyone else before it is leased
		SQLite::Transaction transaction(_db, SQLite::TransactionBehavior::IMMEDIATE);

		const std::int64_t nowMs  = nowMilliseconds();
		const std::int64_t nowSec = nowMs / 1000;

		// busy hosts still show up in the result, so ask for that many extra rows,
		// otherwise they would use up the slots of the hosts that can really be served
		const std::size_t fetch = std::min<std::size_t>(
				static_cast<std::size_t>(limit) + busyHosts.size(),
				static_cast<std::size_t>(INT_MAX));

		// for every host whose wait is over: its best url whose own wait is over.
		// the inner SELECT uses idx_frontier_host_queue, the outer one idx_hosts_next
		SQLite::Statement pick(
				_db,
				"SELECT f.id, f.url, f.host_id "
				"FROM hosts h "
				"JOIN frontier f ON f.id = ("
				"    SELECT id FROM frontier "
				"    WHERE host_id = h.id AND isCrawled = 0 AND retryAfter <= ?1 "
				"    ORDER BY frequency DESC, id "
				"    LIMIT 1"
				") "
				"WHERE h.nextAllowedAt <= ?2 "
				"ORDER BY f.frequency DESC, f.id "
				"LIMIT ?3;"
				);

		pick.bind(1, nowSec);
		pick.bind(2, nowMs);
		pick.bind(3, static_cast<int>(fetch));

		struct picked_row
		{
			std::int64_t id;
			std::int64_t hostId;
			std::string url;
		};

		std::vector<picked_row> rows;
		rows.reserve(std::min<std::size_t>(static_cast<std::size_t>(limit), 4096));

		while (rows.size() < static_cast<std::size_t>(limit) && pick.executeStep())
		{
			const std::int64_t hostId = pick.getColumn(2).getInt64();

			if (busyHosts.count(hostId))
				continue;

			rows.push_back({
				pick.getColumn(0).getInt64(),
				hostId,
				pick.getColumn(1).getString()
			});
		}

		// everything is read before anything is written
		pick.reset();

		SQLite::Statement bumpHost(
				_db,
				"UPDATE hosts SET nextAllowedAt = ?1 WHERE id = ?2;"
				);

		SQLite::Statement leaseUrl(
				_db,
				"UPDATE frontier SET retryAfter = ?1 WHERE id = ?2;"
				);

		claimed.reserve(rows.size());

		for (const auto& row : rows)
		{
			bumpHost.bind(1, nowMs + hostDelayMs);
			bumpHost.bind(2, row.hostId);
			bumpHost.exec();
			bumpHost.reset();

			leaseUrl.bind(1, nowSec + CLAIM_LEASE_SECONDS);
			leaseUrl.bind(2, row.id);
			leaseUrl.exec();
			leaseUrl.reset();

			claimed.push_back({row.hostId, row.url});
		}

		transaction.commit();
		return true;
	}
	catch (const SQLite::Exception& e)
	{
		// the transaction dies without commit: nothing was leased
		claimed.clear();

		std::cerr << "claimUrlsToCrawl SQLite error " << e.getErrorCode()
		          << " (extended " << e.getExtendedErrorCode() << "): "
		          << e.what() << '\n';
		return false;
	}
	catch (const std::exception& e)
	{
		claimed.clear();

		std::cerr << "claimUrlsToCrawl failed: " << e.what() << '\n';
		return false;
	}
}

bool database::getPagesToIndex(int limit, std::vector<page_to_index>& pages)
{
	/* returns up to 'limit' pages that were crawled but not indexed yet
	 * 	oldest first (lowest id), so nothing waits forever
	 * returns true if the query worked (even if there is nothing to index)
	 * returns false only if a db error happened, pages is empty in that case
	 * only reads, never changes the db, so it also works on a read_only connection
	 */

	// start from a clean output so old contents never leak into the result
	pages.clear();

	if (limit <= 0)
		return true;

	try 
	{
		////////////////////////////////// QUERY ////////////////////////////////////
		// "isCrawled = 1 AND isIndexed = 0" matches the partial index
		// idx_frontier_index_queue, so sqlite walks only the pending rows and never
		// scans the whole table (html included). ORDER BY id follows the index
		// order, so there is no sort. duplicate-content urls are saved with
		// isIndexed = 1, so they never show up here

		SQLite::Statement query(
				_db,
				"SELECT id, url, html, contentHash FROM frontier "
				"WHERE isCrawled = 1 AND isIndexed = 0 "
				" AND html IS NOT NULL AND contentHash IS NOT NULL " 
				"ORDER BY id "
				"LIMIT ?;"
				);
		query.bind(1, limit);

		////////////////////////////////// READ-ROW ////////////////////////////////////
		/// perserve before to no re-grow vector

		pages.reserve(std::min<std::size_t>(static_cast<std::size_t>(limit), 256));
		while (query.executeStep())
		{
			page_to_index page;

			page.id 	 = query.getColumn(0).getInt64();
			page.url	 = query.getColumn(1).getString();
			page.html	 = blobToString(query.getColumn(2));
			page.contentHash = blobToString(query.getColumn(3));

			pages.push_back(std::move(page));
		}
		return true;
		

	}
	catch (const SQLite::Exception& e)
	{
		// partial results must not be handed out as if they were complete
		pages.clear();

		std::cerr << "getPagesToIndex SQLite error " << e.getErrorCode()
		          << " (extended " << e.getExtendedErrorCode() << "): "
		          << e.what() << '\n';
		return false;
	}
	catch (const std::exception& e)
	{
		pages.clear();

		std::cerr<<"getPagesToIndex failed: "<<e.what()<<std::endl;
		return false;
	}




}

bool database::saveIndexedPages(
		const std::vector<indexed_page>& pages,
		const std::vector<term_entry>& terms
		)
{
	/* saves what the indexer built for a batch of pages, in one transaction:
	 * 	pages    -> one row of 'pages' each, and the frontier row is marked indexed
	 * 	terms    -> 'tokens' (one row per distinct term, reused if it exists) // a duplicate pair is dropped and the firt 1 kept
	 * 	            and 'postings' (one row per term per page)
	 *
	 * returns true if the batch was committed, EVEN IF some pages were skipped
	 * returns false only if a db error happened, nothing from the batch is stored HOPEFULLY NEVER HAPPENS BRO
	 *
	 * a page is skipped (it stays queued, getPagesToIndex hands it out again) when
	 * 	- it was re-crawled while the indexer worked: the hash it was indexed with (doesnt really happen)
	 * 	- doesnt drop if the positions are not ascending but drops if they the char and words postions arent the same size
	 * 	- it, or one of its postings, is malformed: logged to stderr
	 *
	 * rules for the indexer 
	 * 	- a (term, page) pair appears once in the batch: words that stem to the
	 * 	  same term must be merged (positions and offsets sorted together) if a pair is duplicated it defaults to the first
	 * 	- keep batches around 100 pages, the write lock is held for all of it
	 * 	- if this returns false, retry the batch
	 */

	// nothing to save: a successful, empty answer
	if (pages.empty())
		return true;

	try
	{
		////////////////////////////////// CHECK THE INPUT ////////////////////////////////////
		// everything that can be wrong with the input is found here, before the
		// write lock is taken, so a bad entry never costs the batch or the lock
		// usablePages holds the ids of every page that is fine so far
		std::unordered_set<std::int64_t> usablePages;
		usablePages.reserve(pages.size());

		for (const auto& page : pages)
		{
			if (!isUsablePage(page))
			{
				std::cerr << "Skipping invalid indexed page: "
				          << (page.url.empty() ? "<empty url>" : page.url) << '\n';
				continue;
			}

			usablePages.insert(page.id);
		}

		// one bad posting condemns its whole page: a page saved without all of its, terms would be marked indexed and never fixed
		// ids of the pages with any bad posting:
		std::unordered_set<std::int64_t> brokenPages;
		std::size_t strayPostings = 0;

		for (const auto& entry : terms)
		{
			for (const auto& p : entry.postings)
			{
				if (!usablePages.count(p.page_id))
				{
					++strayPostings;    // its page is not in this batch, or was skipped above
					continue;
				}

				const char* problem = entry.term.empty()
					? "empty term"
					: postingProblem(p);

				// insert() is true only the first time, so each page is logged once
				if (problem && brokenPages.insert(p.page_id).second)
				{
					std::cerr << "Skipping page " << p.page_id << ": bad posting for term \""
					          << entry.term << "\" (" << problem << ")\n";
				}
			}
		}

		if (strayPostings > 0)
		{
			std::cerr << "Ignored " << strayPostings
			          << " postings of pages that are not in this batch or were skipped\n";
		}

		// erased only now: doing it inside the loop would make the rest of a broken
		// page's postings look like strays and be counted wrong
		for (const auto id : brokenPages)
			usablePages.erase(id);

				////////////////////////////////// PREPARE ////////////////////////////////////
		// BEGIN IMMEDIATE, never a plain BEGIN (it can fail with SQLITE_BUSY_SNAPSHOT
		// when the crawler commits in between). waits up to busy_timeout for the lock
		// the statements are prepared once and reused for every row
		SQLite::Transaction transaction(_db, SQLite::TransactionBehavior::IMMEDIATE);

		// THE GUARD: marks the page indexed ONLY if it is still the version the
		// indexer read (same hash) and still waiting 0 changed rows = it was
		// re-crawled meanwhile (or already saved) so the postings built from the
		// old content must not be stored. the html is not needed any more, drop it
		// the hash is bound as a BLOB, the column is a BLOB (text wouldnt match)
		SQLite::Statement markIndexed(
				_db,
				"UPDATE frontier SET isIndexed = 1, html = NULL "
				"WHERE id = ?1 AND contentHash = ?2 AND isCrawled = 1 AND isIndexed = 0;"
				);

		// if a page is already in Pages, just delete it, this is the new content
		// on every retry. its postings go with it (ON DELETE CASCADE)
		SQLite::Statement dropOldPage(
				_db,
				"DELETE FROM pages WHERE id = ?;"
				);

		SQLite::Statement insertPage(
				_db,
				"INSERT INTO pages (id, url, title, token_count, l2_norm, content) "
				"VALUES (?, ?, ?, ?, ?, ?);"
				);

		SQLite::Statement findToken(
				_db,
				"SELECT id FROM tokens WHERE term = ?;"
				);

		// only for a new term. nobody else can insert it between the SELECT above
		// and this INSERT because this transaction already holds the write lock
		SQLite::Statement insertToken(
				_db,
				"INSERT INTO tokens (term) VALUES (?) "
				"RETURNING id;"
				);

		// a (term, page) pair twice must not fail the batch: the first one written
		// stays, the later ones are ignored (exec() returns 0 for them, counted below).
		// ON CONFLICT names the primary key on purpose: "INSERT OR IGNORE" would also
		// swallow a broken CHECK or NOT NULL, and those must still fail loudly
		SQLite::Statement insertPosting(
				_db,
				"INSERT INTO postings "
				"(token_id, page_id, weight, title_count, h1_count, h2_count, "
				" word_positions, char_positions) "
				"VALUES (?, ?, ?, ?, ?, ?, ?, ?) "
				"ON CONFLICT(token_id, page_id) DO NOTHING;"
				);

		// id of a term, creating the row if it is new. most terms already exist after
		// the first batches, so look first: a SELECT only reads, an upsert would
		// rewrite the row typeshii
		auto tokenIdOf = [&](const std::string& term) -> std::int64_t
		{
			findToken.bind(1, term);

			if (findToken.executeStep())
			{
				const std::int64_t id = findToken.getColumn(0).getInt64();
				findToken.reset();
				return id;
			}
			findToken.reset();

			insertToken.bind(1, term);

			if (!insertToken.executeStep())
			{
				insertToken.reset();
				throw std::runtime_error("Failed to create token: " + term);
			}

			const std::int64_t id = insertToken.getColumn(0).getInt64();
			insertToken.reset();
			return id;
		};

				////////////////////////////////// SAVE PAGES ////////////////////////////////////
		// pages go first: a posting's page_id is a foreign key to pages(id).
		// savedPages holds the ids of the pages that REALLY got saved, it is what
		// decides which postings are written below. it can be smaller than
		// usablePages: a page can be valid and still be stale
		std::unordered_set<std::int64_t> savedPages;
		savedPages.reserve(usablePages.size());

		for (const auto& page : pages)
		{
			// invalid, or condemned by one of its postings: stays queued.
			// isUsablePage is asked again because usablePages only holds ids: an
			// invalid entry that shares its id with a valid one would slip through
			if (!isUsablePage(page) || !usablePages.count(page.id))
				continue;

			markIndexed.bind(1, page.id);
			markIndexed.bind(2, page.contentHash.data(),
					static_cast<int>(page.contentHash.size()));
			const int changed = markIndexed.exec();
			markIndexed.reset();

			// re-crawled meanwhile (or already saved): leave it queued, its postings
			// are skipped below because it never enters savedPages
			if (changed == 0)
				continue;

			dropOldPage.bind(1, page.id);
			dropOldPage.exec();
			dropOldPage.reset();

			// content can be large: bindNoCopy hands sqlite the string itself instead
			// of a copy. safe because 'page' outlives the exec() right below

			insertPage.bind(1, page.id);                 
			insertPage.bind(2, page.url);                
			insertPage.bind(3, page.title);              
			insertPage.bind(4, page.token_count);        
			insertPage.bind(5, page.l2_norm);            
			insertPage.bindNoCopy(6, page.content);      
			insertPage.exec();                           
			insertPage.reset();                          

			savedPages.insert(page.id);
		}

		////////////////////////////////// SAVE TERMS AND POSTINGS ////////////////////////////////////
		// the two texts are reused for every posting, they keep their capacity
		std::string wordText;
		std::string charText;
		std::size_t duplicatePosting = 0;

		// every page was skipped: no term needs to be touched
		if (!savedPages.empty())
		{
			for (const auto& entry : terms)
			{
				// the token row is created at the FIRST posting that is really written,
				// so a term whose pages were all skipped leaves no empty token behind.
				// ids start at 1, so 0 means "not looked up yet"
				std::int64_t tokenId = 0;

				for (const auto& p : entry.postings)
				{
					// the page was skipped (stale, invalid or condemned)
					if (!savedPages.count(p.page_id))
						continue;

					if (tokenId == 0)
						tokenId = tokenIdOf(entry.term);

					joinInts(p.word_positions, wordText);
					joinInts(p.char_positions, charText);

					insertPosting.bind(1, tokenId);
					insertPosting.bind(2, p.page_id);
					insertPosting.bind(3, p.weight);
					insertPosting.bind(4, p.title_count);
					insertPosting.bind(5, p.h1_count);
					insertPosting.bind(6, p.h2_count);
					insertPosting.bindNoCopy(7, wordText);
					insertPosting.bindNoCopy(8, charText);
					// 0 changed rows = this (term, page) pair was already written
					if (insertPosting.exec() == 0)
						duplicatePosting++;

					insertPosting.reset();
				}
			}
		}
		if (duplicatePosting > 0)
		{
			std::cerr << "Ignored " << duplicatePosting
			          << " duplicate (term, page) postings, the first one was kept\n";
		}

		transaction.commit();
		return true;


	}
	catch (const SQLite::Exception& e)
	{
		// the transaction object dies without commit: the whole batch is rolled back
		std::cerr << "saveIndexedPages SQLite error " << e.getErrorCode()
		          << " (extended " << e.getExtendedErrorCode() << "): "
		          << e.what() << '\n';
		return false;
	}
	catch (const std::exception& e)
	{
		std::cerr << "saveIndexedPages failed: " << e.what() << std::endl;
		std::this_thread::sleep_for(std::chrono::milliseconds(1000));
		return false;
	}
}

bool database::addSeedUrls(const std::vector<std::string>& urls)
{
    if (urls.empty())
        return true;

    try
    {
        SQLite::Transaction transaction(_db);

        SQLite::Statement insertHost(
            _db,
            "INSERT INTO hosts (host) VALUES (?) "
            "ON CONFLICT(host) DO NOTHING;"
        );

        SQLite::Statement query(
            _db,
            "INSERT OR IGNORE INTO frontier (url, host_id) "
            "VALUES (?1, (SELECT id FROM hosts WHERE host = ?2));"
        );

        for (const auto& url : urls)
        {
            if (url.empty())
                continue;

            const std::string host = hostOf(url);

            insertHost.bind(1, host);
            insertHost.exec();
            insertHost.reset();

            query.bind(1, url);
            query.bind(2, host);
            query.exec();
            query.reset();
        }

        transaction.commit();
        return true;
    }
    catch (const std::exception& e)
    {
        std::cerr << "Failed to insert seed URLs: "
                  << e.what() << '\n';
        return false;
    }
}

bool database::getLinkGraph(link_graph& graph)
{
    // Clear the output in case it contains data from a previous call.
    graph = {};

    try
    {
        link_graph result;

        // A consistent snapshot is important because we read nodes and
        // edges using separate SQL queries.
        SQLite::Transaction transaction(_db);

        ////////////////////////////////// LOAD NODES //////////////////////////////////

        SQLite::Statement countQuery(
            _db,
            "SELECT COUNT(*) FROM frontier;"
        );

        if (!countQuery.executeStep())
            throw std::runtime_error("Failed to count frontier entries");

        const std::int64_t nodeCount =
            countQuery.getColumn(0).getInt64();

        // adjacency stores indexes as unsigned int.
        // Valid indexes range from 0 through UINT_MAX.
        if (static_cast<std::uint64_t>(nodeCount) >
            static_cast<std::uint64_t>(
                std::numeric_limits<unsigned int>::max()
            ) + 1ULL)
        {
            throw std::runtime_error(
                "Frontier is too large for unsigned int graph indexes"
            );
        }

        result.ids.reserve(static_cast<std::size_t>(nodeCount));
        result.adjacency.reserve(static_cast<std::size_t>(nodeCount));

        // Translate database IDs into compact graph indexes.
        std::unordered_map<std::int64_t, unsigned int> idToIndex;
        idToIndex.reserve(static_cast<std::size_t>(nodeCount));

        SQLite::Statement nodesQuery(
            _db,
            "SELECT id "
            "FROM frontier "
            "ORDER BY id;"
        );

        while (nodesQuery.executeStep())
        {
            const std::int64_t id =
                nodesQuery.getColumn(0).getInt64();

            const auto index =
                static_cast<unsigned int>(result.ids.size());

            result.ids.push_back(id);
            result.adjacency.emplace_back();

            idToIndex.emplace(id, index);
        }

        ////////////////////////////////// LOAD EDGES //////////////////////////////////

        SQLite::Statement edgesQuery(
            _db,
            "SELECT source_id, target_id "
            "FROM page_links "
            "ORDER BY source_id, target_id;"
        );

        while (edgesQuery.executeStep())
        {
            const std::int64_t sourceId =
                edgesQuery.getColumn(0).getInt64();

            const std::int64_t targetId =
                edgesQuery.getColumn(1).getInt64();

            const auto source = idToIndex.find(sourceId);
            const auto target = idToIndex.find(targetId);

            // Every edge must reference existing frontier entries.
            if (source == idToIndex.end() ||
                target == idToIndex.end())
            {
                throw std::runtime_error(
                    "page_links contains an ID missing from frontier"
                );
            }

            result.adjacency[source->second].push_back(target->second);
        }

        transaction.commit();

        // Only expose the graph after successfully loading everything.
        graph = std::move(result);

        return true;
    }
    catch (const SQLite::Exception& e)
    {
        graph = {};

        std::cerr << "getLinkGraph SQLite error "
                  << e.getErrorCode()
                  << " (extended " << e.getExtendedErrorCode() << "): "
                  << e.what() << '\n';

        return false;
    }
    catch (const std::exception& e)
    {
        graph = {};

        std::cerr << "getLinkGraph failed: "
                  << e.what() << '\n';

        return false;
    }
}


bool database::savePageRanks(
    const std::vector<std::int64_t>& ids,
    const std::vector<double>& ranks)
{
    // Both vectors must describe the same number of nodes.
    if (ids.size() != ranks.size())
    {
        std::cerr << "savePageRanks: IDs and ranks have different sizes\n";
        return false;
    }

    if (ids.empty())
        return true;

    try
    {
        // Validate everything before starting the transaction.
        std::unordered_set<std::int64_t> uniqueIds;
        uniqueIds.reserve(ids.size());

        for (std::size_t i = 0; i < ids.size(); ++i)
        {
            if (ids[i] <= 0)
            {
                std::cerr << "savePageRanks: Invalid database ID\n";
                return false;
            }

            if (!uniqueIds.insert(ids[i]).second)
            {
                std::cerr << "savePageRanks: Duplicate database ID\n";
                return false;
            }

            if (!std::isfinite(ranks[i]) || ranks[i] < 0.0)
            {
                std::cerr << "savePageRanks: Invalid PageRank value\n";
                return false;
            }
        }

        SQLite::Transaction transaction(
            _db,
            SQLite::TransactionBehavior::IMMEDIATE
        );

        SQLite::Statement updateRank(
            _db,
            "UPDATE pages "
            "SET pageRank = ? "
            "WHERE id = ?;"
        );

        for (std::size_t i = 0; i < ids.size(); ++i)
        {
            updateRank.bind(1, ranks[i]);
            updateRank.bind(2, ids[i]);

            updateRank.exec();
            updateRank.reset();
        }

        transaction.commit();

        return true;
    }
    catch (const SQLite::Exception& e)
    {
        std::cerr << "savePageRanks SQLite error "
                  << e.getErrorCode()
                  << " (extended " << e.getExtendedErrorCode() << "): "
                  << e.what() << '\n';

        return false;
    }
    catch (const std::exception& e)
    {
        std::cerr << "savePageRanks failed: "
                  << e.what() << '\n';

        return false;
    }
}



bool database::getDocumentMeta(
		std::vector<DocumentMeta>& docs,
		std::unordered_map<std::int64_t, unsigned int>& idToDoc)
{
	docs.clear();
	idToDoc.clear();

	try
	{
		SQLite::Statement query(
				_db,
				"SELECT id, url, title, l2_norm, pageRank "
				"FROM pages ORDER BY id;"
				);

		while (query.executeStep())
		{
			DocumentMeta doc;
			doc.doc_id    = static_cast<unsigned int>(docs.size());
			doc.url       = query.getColumn(1).getString();
			doc.title     = query.getColumn(2).getString();
			doc.l2_norm   = query.getColumn(3).isNull() ? 0.0 : query.getColumn(3).getDouble();
			doc.page_rank = query.getColumn(4).isNull() ? 0.0 : query.getColumn(4).getDouble();

			idToDoc.emplace(query.getColumn(0).getInt64(), doc.doc_id);
			docs.push_back(std::move(doc));
		}
		return true;
	}
	catch (const SQLite::Exception& e)
	{
		docs.clear();
		idToDoc.clear();
		std::cerr << "getDocumentMeta SQLite error " << e.getErrorCode()
		          << " (extended " << e.getExtendedErrorCode() << "): "
		          << e.what() << '\n';
		return false;
	}
	catch (const std::exception& e)
	{
		docs.clear();
		idToDoc.clear();
		std::cerr << "getDocumentMeta failed: " << e.what() << '\n';
		return false;
	}
}

bool database::getPostingLists(
		const std::vector<std::string>& terms,
		const std::unordered_map<std::int64_t, unsigned int>& idToDoc,
		std::vector<PostingList>& lists)
{
	lists.clear();

	try
	{
		SQLite::Statement query(
				_db,
				"SELECT p.page_id, p.weight, p.word_positions "
				"FROM tokens t JOIN postings p ON p.token_id = t.id "
				"WHERE t.term = ?;"
				);

		std::unordered_set<std::string> seen;   // duplicate query terms count once

		for (const auto& term : terms)
		{
			if (term.empty() || !seen.insert(term).second)
				continue;

			PostingList list;
			list.term = term;

			query.bind(1, term);

			while (query.executeStep())
			{
				// a page written after docs were loaded is not in the map: skip it,
				// the ranker indexes documentMeta by doc_id and would read out of bounds
				const auto it = idToDoc.find(query.getColumn(0).getInt64());
				if (it == idToDoc.end())
					continue;

				Posting posting;
				posting.doc_id = it->second;
				posting.weight = query.getColumn(1).getDouble();
				splitInts(query.getColumn(2).getString(), posting.positions);

				list.postings.push_back(std::move(posting));
			}
			query.reset();

			// a term that is not indexed gets no list
			if (!list.postings.empty())
				lists.push_back(std::move(list));
		}
		return true;
	}
	catch (const SQLite::Exception& e)
	{
		lists.clear();
		std::cerr << "getPostingLists SQLite error " << e.getErrorCode()
		          << " (extended " << e.getExtendedErrorCode() << "): "
		          << e.what() << '\n';
		return false;
	}
	catch (const std::exception& e)
	{
		lists.clear();
		std::cerr << "getPostingLists failed: " << e.what() << '\n';
		return false;
	}
}
