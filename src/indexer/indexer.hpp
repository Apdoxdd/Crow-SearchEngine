#ifndef INDEXER_HPP
#define INDEXER_HPP

#include "stemmer.hpp"
#include "Normalizer.hpp"
#include "database.hpp"
#include <string> 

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
	


    void index(int batches_to_index = -1); // -1 is a flag that the loop is infinite
	void test_index_batch(std::vector<page_to_index> pages_from_db,
                                std::vector<indexed_page>& indexed_pages_vector,
                                std::vector<term_entry>& inverted_index_vector);
    typedef std::unordered_map<std::string , posting> posting_map; 
    typedef std::unordered_map<std::string , term_entry> inverted_index_map ;
     
    bool decompress_html(std::string& html);

    posting_map index_page( indexed_page& page);// takes the page wich have the html and the id

    void inverted_index_map_filler(posting_map& doc_map , inverted_index_map& inverted_index_map);
    double comupteweight(int total_doc_count , int count_of_term );
};

#endif