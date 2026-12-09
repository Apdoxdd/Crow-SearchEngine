#pragma once
#include <map>
#include <string>
#include <vector>

struct Posting {
    unsigned int doc_id;
    double weight;                           // Precomputed 1.0 + std::log10(positions.size(). i.e. number of documents in the dictionary that contatins the term t)
    std::vector<unsigned int> positions;     // Where in the document the term occurs
};

struct PostingList {
    std::string term;       
    std::vector<Posting> postings;     
};

struct DocumentMeta {
    std::string url;
    std::string title;
    double l2_norm = 0.0;              // Precomputed for CosineScore
    double page_rank = 0.0;            // Static quality g(d) in [0.0, 1.0]
    unsigned int doc_id = 0;           
};

struct ScoredDoc {
    unsigned int doc_id;
    double score;
    
    bool operator<(const ScoredDoc& other) const
    {
        if (score != other.score)
        {
            return score > other.score;
        }
        return doc_id < other.doc_id;
    }
};

class Ranker 
{
    private:
        unsigned int RRF_K = 60;

        const std::vector<PostingList>& matchedLists_;   // Only lists for query terms
        // Precomputed once per query in constructor
        std::vector<double> queryTermWeights_;           // w_{t,q} aligned with matchedLists_
        double queryNorm_ = 0.0;                         // |V(q)|

        // Per-document scoring 
        double cosineScore(unsigned int doc_id) const;
        double pageRankScore(unsigned int doc_id) const;
        double proximityScore(unsigned int doc_id) const;

        unsigned int getRank(const std::map<unsigned int, double>& scores, unsigned int doc_id) const;
        double finalScore(unsigned int doc_id) const;

    public:

        const std::vector<DocumentMeta>& documentMeta_;


        // Constructor that needs the matched posting lists and document metadata to compute scores
        Ranker(const std::vector<PostingList>& matchedLists, const std::vector<DocumentMeta>& documentMeta);

        // Walks matchedLists_ across candidate doc_ids and returns the top K results
        std::vector<ScoredDoc> rankTopK(int k = 10) const;
};