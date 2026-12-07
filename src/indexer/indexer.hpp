#ifndef INDEXER_HPP
#define INDEXER_HPP

#include "stemmer.hpp"
#include "Normalizer.hpp"
#include "database.hpp"
#include <string> 

/*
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

	std::vector<int> word_positions;
	std::vector<int> char_positions;
	// both of the same size and ascending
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
	std::string content; // body of the pargrah with h1, h2 headings, / the cleaned text the offsets were measured against; used for snippets

};
    bool getPagesToIndex(
			int limit,
			std::vector<page_to_index>& pages
			);
	bool saveIndexedPages(
			const std::vector<indexed_page>& pages,
			const std::vector<term_entry>& terms
			);

    

*/
#include <unordered_map>

//set the batch size by defining
#define BATCH_SIZE 100

class indexer
{
    private:
    Stemmer stemmer;
    Normalizer normalizer;
    database db;
    
    public:
    indexer(
		const std::string& dbPath = "db/search_engine.db",
   		const std::string& schemaPath = "db/schema.sql"
	);
	


    void index(int batches_to_index = 100000);
	void test_index_batch(std::vector<page_to_index> pages_from_db,
                                std::vector<indexed_page>& indexed_pages_vector,
                                std::vector<term_entry>& inverted_index_vector);
    typedef std::unordered_map<std::string , posting> posting_map; 
    typedef std::unordered_map<std::string , term_entry> inverted_index_map ;
     
    bool decompress_html(std::string& html);

    posting_map index_page( indexed_page& page);// takes the page wich have the html and the id

    void inverted_index_map_filler(posting_map& doc_map , inverted_index_map& inverted_index_map);
};

#endif