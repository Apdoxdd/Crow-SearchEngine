#pragma once
#include<vector>
#include <chrono>
#include "ranker.hpp"
#include "database.hpp"

class pageRanker 
{
    private:
    	database _db;
        double alpha = 0.15; 
        unsigned int maxIterations = 125;
        double tolerance = 1e-6;
    public:
        pageRanker(double alpha, unsigned int maxIterations, double tolerance);  
            pageRanker(
        const std::string& dbPath,
        const std::string& schemaPath,
        double alpha = 0.15,
        unsigned int maxIterations = 125,
        double tolerance = 1e-6
    );

        std::vector<double> computePageRank(const std::vector<std::vector<unsigned int>>& adjacencyList);       
        void run(std::chrono::seconds timeout = std::chrono::seconds(20));
        // for single updates (testing db works)
        bool updateRanks();
};
