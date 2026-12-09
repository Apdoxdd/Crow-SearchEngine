#pragma once
#include<vector>
#include "ranker.hpp"

class pageRanker 
{
    private:
        double alpha = 0.15; 
        unsigned int maxIterations = 125;
        double tolerance = 1e-6;
    public:
        pageRanker(double alpha, unsigned int maxIterations, double tolerance);  
        std::vector<double> computePageRank(const std::vector<std::vector<unsigned int>>& adjacencyList);       
};