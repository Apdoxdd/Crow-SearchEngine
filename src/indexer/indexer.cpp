#include "indexer.hpp"
#include "HTML_Parser.hpp"

//each word apear in the doc have a place in the doc_map saved with its positions and offsets and all data matter 
//related to specific page
indexer::doc_map indexer::index_page( indexed_page& page)
{
    std::string title , h1 , h2 ;
    std::unordered_map<std::string , docperword> doc_map;

    extract_html_sections(page.body , page.body , title , h1 , h2);

    //now the page.body is clean 
    //and we have the tokens stemmed and normalized
    std::vector<token> tokens = normalizer.normalize(page.body);

    page.tokens_count = tokens.size();

    for (auto& t : tokens)
    {
        if (doc_map.find(t.word) == doc_map.end()) // if the word not apear yet
        {
            docperword doc;
            doc.id = page.id;
            doc.positions.push_back(t.pos);
            doc.offsets.push_back(t.offset);
            doc_map[t.word] = doc;
        }else // the word already apear in the map so just update the pos , offsets
        {
            doc_map[t.word].positions.push_back(t.pos);
            doc_map[t.word].offsets.push_back(t.offset);
        }
    }
    return doc_map;
}

void indexer::inverted_index_map_filler(doc_map& doc_map , inverted_index_map& inverted_index_map)
{

}

void indexer::index()
{
    // get pages from th db 
    
    // for loop 
    // for each paage call decompress_html on the html 
    // call index_page to get the doc_map for this page
    // call inverted_index_filler to fill the inverted index map with the doc_map
    // add the indexed page to the vector of indexed pages

    // convert the inverted index map to the inverted index vector 
    // update the db with the indexed pages vector

    std::vector<page_to_index> pages_from_db ; 

    inverted_index_map inverted_index_map; //word -> term 
    std::vector<indexed_page> indexed_pages_vector; // terms only to be sent to the db
    std::vector<Term> inverted_index_vector; // indexed pages with clean body text 
    
    // ask db how get works
    while (true)
    {
        if(db.getPagesToIndex( BATCH_SIZE , pages_from_db ))
          break;
    }
    

    for ( auto& page : pages_from_db)
    {
        indexed_page cur_indexing_page;
        cur_indexing_page.id = page.id;
        cur_indexing_page.body = page.html;
        cur_indexing_page.contentHash = page.contentHash;
        cur_indexing_page.tokens_count = 0;

        decompress_html(cur_indexing_page.body);

        doc_map cur_doc_map = index_page(cur_indexing_page); // set the cur_doc_map token counter

        indexed_pages_vector.push_back(cur_indexing_page);

        inverted_index_map_filler(cur_doc_map , inverted_index_map);

    }

    
    for (const auto& pair : inverted_index_map)
    {
        inverted_index_vector.push_back(pair.second);
    }

    //send inverted_index_vector (of terms)  and indexed_pages_vector (of indexed pages) to db
    //update this when the fun is redy 
}