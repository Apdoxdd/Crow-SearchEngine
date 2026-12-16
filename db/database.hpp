#pragma once
#include <SQLiteCpp/SQLiteCpp.h>

#include <string>
#include <cstdint>
#include <vector>
#include "ranker.hpp"
#include <unordered_map>
#include <unordered_set>

enum class db_mode
{
	read_write,   // crawler, indexer
	read_only     // query engine
};

//////////////////////////////////INDEXER STRUCTS/////////////////////////////////////
// what the indexer reads: a crawled page that still needs indexing
struct page_to_index
{
	std::int64_t id = 0;            // frontier id, becomes pages.id
	std::string url;
	std::string html;
	std::string contentHash;    // the version the indexer was handed in page_to_index, used for guardUpdate
};

struct posting // a term holds a vector of those to build the inverted tree
{
	std::int64_t page_id = 0; // same is the page_to_index id 

	int title_count = 0; // how many times the token was mentioned in the title
	int h1_count = 0;
	int h2_count = 0;
	
	double weight = 0;

	std::vector<size_t> word_positions;
	std::vector<size_t> char_positions;
	// both of the same size
};

// the db gets a vector of these entries those build the indexed tree
struct term_entry // a token added to the inverted tree, must only appear once per hash  // 
                  // one stemmed term; a (term, page) pair may appear only once per batch (merge words that stem to the same term)
{
	std::string term;
	std::vector<posting> postings;
};

struct indexed_page // returns which pages got indexed to save in the pages table with their content (for snippet generation)
                    // and tokens size
{
	std::int64_t id = 0; // same as page_to_index id

	std::string url;
	std::string contentHash;
	int token_count = 0;
	double l2_norm = 0.0;
	std::string content; // body of the pargrah with h1, h2 headings, / the cleaned text the offsets were measured against; used for snippets
	std::string title;

};

////////////////////////////////END:INDEXERR STRUCTS/////////////////////////////////

////////////////////////////////CRAWLER STRUCTS//////////////////////////////////////

// why a download failed, picked by the worker, used by the database to choose the wait
enum class fail_kind
{
	normal,        // timeout, connection reset, 5xx, anything unclear: climb the normal ladder
	rate_limited,  // 429 / 503: the site asked us to slow down, wait at least 5 minutes
	blocked,       // 401 / 403: bot blocking, few attempts with growing waits
	permanent      // 404 / 410 / page too big / redirect loop: retrying can never work
};

struct html_url 
{
	std::string url;
	std::string html;
	std::string contentHash;

	// only read when html is empty (a failed crawl).
	fail_kind kind = fail_kind::normal;
};

struct page_links 
{
	std::string url;
	std::vector<std::string> links;
};
// one url handed out by claimUrlsToCrawl, with the host it belongs to
struct claimed_url
{
	std::int64_t host_id = 0;
	std::string url;
};
//////////////////////////////END: CRAWLER STRUCTS/////////////////////////////////////



//////////////////////////////// PAGERANK STRUCTS //////////////////////////////////

struct link_graph
{
    // Database ID corresponding to each graph node.
    std::vector<std::int64_t> ids;

    // Outgoing edges, represented using graph indexes rather than database IDs.
    std::vector<std::vector<unsigned int>> adjacency;
};

//////////////////////////// END: PAGERANK STRUCTS ////////////////////////////////

constexpr int MAX_CRAWL_FAILURES = 7;
class database 
{
private:
	SQLite::Database _db;

public:
	explicit database(
			const std::string& dbPath = "db/search_engine.db",
			const std::string& schemaPath = "db/schema.sql",
			db_mode mode = db_mode::read_write
		);

	void checkpoint() noexcept;

	// CRAWLER OPERATIONS 
	bool saveCrawledPages( 
			const std::vector<html_url>& html_urls,
			const std::vector<page_links>& extracted_links 
			);

	bool getUrlsToCrawl(
			int limit,
			std::vector<std::string>& urls 
			);
	// hands out up to 'limit' urls, at most one per host, and leases them (see database.cpp)
	bool claimUrlsToCrawl(
			int limit,
			const std::unordered_set<std::int64_t>& busyHosts,
			std::int64_t hostDelayMs,
			std::vector<claimed_url>& claimed
			);
	bool addSeedUrls(const std::vector<std::string>& urls);
	
	// INDEXER OPARTIONS
	bool getPagesToIndex(
			int limit,
			std::vector<page_to_index>& pages
			);
	bool saveIndexedPages(
			const std::vector<indexed_page>& pages,
			const std::vector<term_entry>& terms
			);

	    // PAGERANK OPERATIONS
    	bool getLinkGraph(link_graph& graph);

    	bool savePageRanks(
        	const std::vector<std::int64_t>& ids,
        	const std::vector<double>& ranks
    	);

    	// QUERY ENGINE OPERATIONS
    	// doc_id = position in 'docs'; idToDoc maps pages.id -> doc_id
    	bool getDocumentMeta(
            std::vector<DocumentMeta>& docs,
            std::unordered_map<std::int64_t, unsigned int>& idToDoc
            );

    	// one PostingList per distinct term that exists in the index
    	bool getPostingLists(
            const std::vector<std::string>& terms,
            const std::unordered_map<std::int64_t, unsigned int>& idToDoc,
            std::vector<PostingList>& lists
            );
};


