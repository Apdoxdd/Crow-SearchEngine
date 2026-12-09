#include "ranker.hpp"
#include <cmath>
#include <cstdint>
#include <cmath>

#include <algorithm>
#include <vector>
#include <set>
#include <map>

Ranker::Ranker(
    const std::vector<PostingList>& matchedLists,
    const std::vector<DocumentMeta>& documentMeta)
    : matchedLists_(matchedLists),
      documentMeta_(documentMeta)
{
    const double totalDocs = static_cast<double>(documentMeta_.size());
    queryTermWeights_.reserve(matchedLists_.size());

    for(int i=0; i<matchedLists_.size(); i++)
    {
        long int df = matchedLists_[i].postings.size();
        if (df == 0 || totalDocs == 0.0)
        {
            queryTermWeights_.push_back(0.0);
            continue;
        }
        double w_tq = std::log10(totalDocs / static_cast<double>(df));
        queryTermWeights_.push_back(w_tq);
        queryNorm_ += w_tq * w_tq;
    }
    queryNorm_ = std::sqrt(queryNorm_);
}


double Ranker::cosineScore(uint32_t doc_id) const
{
    if (doc_id >= documentMeta_.size() || queryNorm_ == 0.0 ||
        documentMeta_[doc_id].l2_norm == 0.0)
    {
        return 0.0;
    }

    double denominator = queryNorm_ * documentMeta_[doc_id].l2_norm;
    double numerator = 0.0;

    for(int i = 0; i<matchedLists_.size(); i++)
    {
        for(int j=0; j<matchedLists_[i].postings.size();j++)
            if(doc_id == matchedLists_[i].postings[j].doc_id)
                numerator += matchedLists_[i].postings[j].weight * queryTermWeights_[i];
                
    }
    return numerator / denominator;
}

double Ranker::pageRankScore(unsigned int doc_id) const
{
    return documentMeta_[doc_id].page_rank;
}

double Ranker::proximityScore(unsigned int doc_id) const
{
    // Stub
    return 0.0;
}

unsigned int Ranker::getRank(const std::map<unsigned int, double>& scores, unsigned int doc_id) const
{
    const double targetScore = scores.at(doc_id);
    unsigned int rank = 1;

    for (std::map<unsigned int, double>::const_iterator it = scores.begin(); it != scores.end(); ++it)
    {
        if (it->second > targetScore)
        {
            ++rank;
        }
    }
    return rank;
}


std::vector<ScoredDoc> Ranker::rankTopK(int k) const
{
    std::set<unsigned int> doc_ids;
    for(int i=0; i<matchedLists_.size(); i++)
    {
        for(int j = 0; j<matchedLists_[i].postings.size(); j++)
        {
            doc_ids.insert(matchedLists_[i].postings[j].doc_id);
        }
    }

    std::map<unsigned int, double>  cosineRanking;
    std::map<unsigned int, double>  pageRankRanking;
    std::map<unsigned int, double>  proximityRanking;

    for(std::set<unsigned int>::const_iterator it = doc_ids.begin(); it != doc_ids.end(); ++it)
    {
        cosineRanking.emplace(*it, cosineScore(*it));
        pageRankRanking.emplace(*it, pageRankScore(*it));
        proximityRanking.emplace(*it, proximityScore(*it));
    }

    std::map<unsigned int, double> finalRanking;
    for (std::set<unsigned int>::const_iterator it = doc_ids.begin(); it != doc_ids.end(); ++it)
    {
        double finalScore = 0.0;

        if (cosineRanking[*it] > 0.0)
            finalScore += 1.0 / (RRF_K + getRank(cosineRanking, *it));

        if (pageRankRanking[*it] > 0.0)
            finalScore += 1.0 / (RRF_K + getRank(pageRankRanking, *it));

        if (proximityRanking[*it] > 0.0)
            finalScore += 1.0 / (RRF_K + getRank(proximityRanking, *it));

        finalRanking.emplace(*it, finalScore);
    }
    
    std::vector<ScoredDoc> results;
    for (std::map<unsigned int, double>::const_iterator it = finalRanking.begin(); it != finalRanking.end(); ++it)
    {
        results.push_back({it->first, it->second});
    }
    std::sort(results.begin(), results.end());
    if (results.size() > static_cast<size_t>(k))
    {
        results.resize(static_cast<size_t>(k));
    }
    return results;
}
