#ifndef INDEXER_HPP
#define INDEXER_HPP

#include "stemmer.hpp"
#include "Normalizer.hpp"
#include "database.hpp"
#include <string> 
/*
struct page_to_index
{
	std::int64_t id;            // frontier id, becomes pages.id
	std::string url;
	std::string html;
	std::string contentHash;    // the version the indexer was handed
};

bool getPagesToIndex(
			int limit,
			std::vector<page_to_index>& pages
			);


*/
#include <unordered_map>

//set the batch size by defining
#define BATCH_SIZE 100

struct indexed_page
{
    std::int64_t id;           
	std::string body;
	std::string contentHash;
    int tokens_count;    
};

struct docperword 
{
    std::int64_t id;
    std::vector<int> positions;
    std::vector<size_t> offsets;
};

struct Term
{
    std::string word;
    std::vector<docperword> docs;
};
class indexer
{
    private:
    Stemmer stemmer;
    Normalizer normalizer;
    database db;
    
    public:
    indexer();
    ~indexer();

    void index();

    typedef std::unordered_map<std::string , docperword> doc_map; 
    typedef std::unordered_map<std::string , Term> inverted_index_map ;
     
    void decompress_html(std::string& html);

    doc_map index_page( indexed_page& page);// takes the page wich have the html and the id

    void inverted_index_map_filler(doc_map& doc_map , inverted_index_map& inverted_index_map);
};

#endif