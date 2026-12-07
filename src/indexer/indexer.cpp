#include "indexer.hpp"
#include "HTML_Parser.hpp"
#include <thread>
#include <chrono>
#include <iostream>

#include <zlib.h>
#include <memory>
#include <string>


// each word apear in the doc have a place in the doc_map saved with its positions and offsets and all data matter
// related to specific page
indexer::indexer(
    const std::string& dbPath,
    const std::string& schemaPath
)
    : db(dbPath, schemaPath)
{
}

indexer::posting_map indexer::index_page(indexed_page &page)
{
    std::string title, h1, h2;
    std::string original_html = page.content;
    std::unordered_map<std::string, posting> posting_map;

    extract_html_sections(original_html, page.content, title, h1, h2);

    // now the page.body is clean
    // and we have the tokens stemmed and normalized
    std::vector<token> tokens = normalizer.normalize(page.content);

    page.token_count = tokens.size();

    for (auto &t : tokens)
    {
        if (posting_map.find(t.word) == posting_map.end()) // if the word not apear yet
        {
            posting posting;
            posting.page_id = page.id;
            posting.word_positions.push_back(t.pos);
            posting.char_positions.push_back(t.offset);
            posting_map[t.word] = posting;
        }
        else // the word already apear in the map so just update the pos , offsets
        {
            posting_map[t.word].word_positions.push_back(t.pos);
            posting_map[t.word].char_positions.push_back(t.offset);
        }
    }
    return posting_map;
}

/*
indexer::posting_map indexer::index_page(indexed_page &page)
{
    std::string title, h1, h2;
    std::unordered_map<std::string, posting> posting_map;

    std::cout << "\n========== INDEX_PAGE DEBUG ==========\n";

    std::cout << "[Before extraction] HTML:\n"
              << page.content << "\n";

    std::string original_html = page.content;

    extract_html_sections(
        original_html,
        page.content,
        title,
        h1,
        h2
    );

    std::cout << "\n[After extraction] Body:\n"
              << page.content << "\n";

    std::cout << "\n[Extracted title]: " << title << "\n";
    std::cout << "[Extracted h1]: " << h1 << "\n";
    std::cout << "[Extracted h2]: " << h2 << "\n";

    std::vector<token> tokens = normalizer.normalize(page.content);

    std::cout << "\n[Normalizer output]\n";

    for (const auto& t : tokens)
    {
        std::cout << "Word: " << t.word
                  << " | Position: " << t.pos
                  << " | Offset: " << t.offset
                  << '\n';
    }

    std::cout << "\nTotal tokens: " << tokens.size() << "\n";
    std::cout << "======================================\n";

    page.token_count = tokens.size();

    for (auto &t : tokens)
    {
        if (posting_map.find(t.word) == posting_map.end())
        {
            posting posting;
            posting.page_id = page.id;
            posting.word_positions.push_back(t.pos);
            posting.char_positions.push_back(t.offset);
            posting_map[t.word] = posting;
        }
        else
        {
            posting_map[t.word].word_positions.push_back(t.pos);
            posting_map[t.word].char_positions.push_back(t.offset);
        }
    }

    return posting_map;
}
*/


void indexer::inverted_index_map_filler(posting_map &posting_map, inverted_index_map &inverted_index_map)
{
    for (auto &term : posting_map)
    {
        if (inverted_index_map.find(term.first) == inverted_index_map.end()) // if the term not apear yet
        {
            term_entry entry;
            entry.term = term.first;
            entry.postings.push_back(term.second);
            inverted_index_map[term.first] = entry;
        }
        else // the term already apear in the map so just update the postings vector
        {
            inverted_index_map[term.first].postings.push_back(term.second);
        }
    }
   
}
void indexer::index(int batches_to_index)
{
    // get pages from th db

    // for loop
    // for each paage call decompress_html on the html
    // call index_page to get the doc_map for this page
    // call inverted_index_filler to fill the inverted index map with the doc_map
    // add the indexed page to the vector of indexed pages

    // convert the inverted index map to the inverted index vector
    // update the db with the indexed pages vector

    std::vector<page_to_index> pages_from_db;
    inverted_index_map inverted_index_map;          // word -> term
    std::vector<indexed_page> indexed_pages_vector; // terms only to be sent to the db
    std::vector<term_entry> inverted_index_vector;  // indexed pages with clean body text
    
    while (batches_to_index)                                    // always index
    {

        pages_from_db.clear();
        inverted_index_map.clear();
        indexed_pages_vector.clear();
        inverted_index_vector.clear();
        batches_to_index-- ;
        while (true) // ask for new pages until the db send some
            if (db.getPagesToIndex(BATCH_SIZE, pages_from_db))
                break;

        for (auto &page : pages_from_db)
        {
            indexed_page cur_indexing_page;
            cur_indexing_page.id = page.id;
            cur_indexing_page.content = page.html;
            cur_indexing_page.contentHash = page.contentHash;
            cur_indexing_page.token_count = 0;
            cur_indexing_page.url = page.url;

            if(!decompress_html(cur_indexing_page.content))
            {
                //decompression error
                cur_indexing_page.content.clear();
                indexed_pages_vector.push_back(cur_indexing_page); 
                continue; // skip this page
            }

            // posting_map is  word -> posting
            // each posting have the page_id, word_positions, char_positions
            posting_map cur_posting_map = index_page(cur_indexing_page); // set the cur_doc_map token counter
            
            //add the finished page to the vector of indexed pages
            indexed_pages_vector.push_back(cur_indexing_page);

            // fill the inverted_index_map with the cur_posting_map
            inverted_index_map_filler(cur_posting_map, inverted_index_map);
        }

        // convert the map to vector
        for (const auto &pair : inverted_index_map)
            inverted_index_vector.push_back(pair.second);

        int flag = 3;
        while (flag--)
        {
            if (db.saveIndexedPages(
                    indexed_pages_vector,
                    inverted_index_vector))
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
        // send inverted_index_vector (of terms)  and indexed_pages_vector (of indexed pages) to db
        // update this when the fun is redy
    }
}

bool indexer::decompress_html(std::string& data)
{
    constexpr size_t MAX_SIZE = 5 * 1024 * 1024;  // 5 MB

    std::unique_ptr<unsigned char[]> out(new unsigned char[MAX_SIZE]);
    uLongf outLen = MAX_SIZE;

    int rc = uncompress(out.get(), &outLen,
                        reinterpret_cast<const Bytef*>(data.data()),
                        static_cast<uLong>(data.size()));

    if (rc != Z_OK) {
        return false;
    }

    data.assign(reinterpret_cast<char*>(out.get()), outLen);
    return true;

}


// to test the pipeline

void indexer::test_index_batch(std::vector<page_to_index> pages_from_db,
                                std::vector<indexed_page>& indexed_pages_vector,
                                std::vector<term_entry>& inverted_index_vector)
{
    // get pages from th db

    // for loop
    // for each paage call decompress_html on the html
    // call index_page to get the doc_map for this page
    // call inverted_index_filler to fill the inverted index map with the doc_map
    // add the indexed page to the vector of indexed pages

    // convert the inverted index map to the inverted index vector
    // update the db with the indexed pages vector

    //std::vector<page_to_index> pages_from_db;
    inverted_index_map inverted_index_map;          // word -> term
    //std::vector<indexed_page> indexed_pages_vector; // terms only to be sent to the db
    //std::vector<term_entry> inverted_index_vector;  // indexed pages with clean body text
    
        for (auto &page : pages_from_db)
        {
            indexed_page cur_indexing_page;
            cur_indexing_page.id = page.id;
            cur_indexing_page.content = page.html;
            cur_indexing_page.contentHash = page.contentHash;
            cur_indexing_page.token_count = 0;
            cur_indexing_page.url = page.url;

            if(!decompress_html(cur_indexing_page.content))
            {
                //decompression error
                cur_indexing_page.content.clear();
                indexed_pages_vector.push_back(cur_indexing_page); 
                continue; // skip this page
            }

            // posting_map is  word -> posting
            // each posting have the page_id, word_positions, char_positions
            posting_map cur_posting_map = index_page(cur_indexing_page); // set the cur_doc_map token counter
            
            //add the finished page to the vector of indexed pages
            indexed_pages_vector.push_back(cur_indexing_page);

            // fill the inverted_index_map with the cur_posting_map
            inverted_index_map_filler(cur_posting_map, inverted_index_map);
        }

        // convert the map to vector
        for (const auto &pair : inverted_index_map)
            inverted_index_vector.push_back(pair.second);

}