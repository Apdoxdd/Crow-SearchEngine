#include<vector>
#include <thread>
#include <iostream>
#include "pageranker.hpp"

pageRanker::pageRanker(double alpha, unsigned int maxIterations, double tolerance)
    : alpha(alpha), maxIterations(maxIterations), tolerance(tolerance) {}

    pageRanker::pageRanker(
    const std::string& dbPath,
    const std::string& schemaPath,
    double alpha,
    unsigned int maxIterations,
    double tolerance
)
    : _db(dbPath, schemaPath),
      alpha(alpha),
      maxIterations(maxIterations),
      tolerance(tolerance)
{}


std::vector<double> pageRanker::computePageRank(const std::vector<std::vector<unsigned int>>& adjacencyList) 
{
    size_t numNodes = adjacencyList.size();
    std::vector<double> pageRank(numNodes, 1.0 / numNodes);    //Our surfer has an equal probability to be at any page of the web
    std::vector<double> newPageRank(numNodes, 0.0);

    for (unsigned int iteration = 0; iteration < maxIterations; iteration++) 
    {

        // O(n^2) implementation of PageRank, and missing the check if Q is 0 or not.
        // Easier to understand, but extremly not efficient for large graphs.
        // for (unsigned int i = 0; i < numNodes; i++)
        // {
        //     newPageRank[i] = alpha / numNodes; // Teleportation factor
        //     for(unsigned int j = 0; j < numNodes; j++)
        //     {
        //         double Q;
        //         if(adjacencyList[j].size() == 0)
        //             Q = 1.0/numNodes; 
        //         else
        //             Q = 1.0/adjacencyList[j].size(); 
        //         newPageRank[i] += (1.0 - alpha) * pageRank[j] * Q;
        //     }
        // }

        // O(n + m) implementation of PageRank.
        // 1. Calculate the total PageRank of dangling nodes
        double danglingSum = 0.0;

        for (size_t i = 0; i < numNodes; i++)
        {
            if (adjacencyList[i].empty())
                danglingSum += pageRank[i];
        }

        // 2. Initialize every destination with:
        //    Teleportation + dangling-node contribution
        double initialContribution = (alpha + (1.0 - alpha) * danglingSum) / numNodes;

        std::fill(newPageRank.begin(), newPageRank.end(), initialContribution);

        // 3. Distribute PageRank through actual hyperlinks
        for (size_t i = 0; i < numNodes; i++)
        {
            // Skip dangling nodes (already handled above)
            if (adjacencyList[i].empty())
                continue;

            double contribution =
                (1.0 - alpha) * pageRank[i] / adjacencyList[i].size();

            for (size_t j = 0; j < adjacencyList[i].size(); j++)
            {
                unsigned int destination = adjacencyList[i][j];
                newPageRank[destination] += contribution;
            }
        }

        // 4. Calculate convergence difference (L1 distance)
        double diff = 0.0;

        for (size_t i = 0; i < numNodes; i++)
            diff += std::abs(newPageRank[i] - pageRank[i]);

        // 5. Update the current PageRank vector
        pageRank.swap(newPageRank);

        // 6. Check convergence
        if (diff < tolerance)
            break;
    }

    return pageRank;
}      

void pageRanker::run(std::chrono::seconds timeout)
{
    while (true)
    {
        if (!updateRanks())
            std::cerr << "PageRanker: Update failed, retrying later\n";

        std::this_thread::sleep_for(timeout);
    }
}
bool pageRanker::updateRanks()
{
    link_graph graph;

    // 1. Retrieve the graph.
    if (!_db.getLinkGraph(graph))
    {
        std::cerr << "PageRanker: Failed to retrieve link graph\n";
        return false;
    }

    _db.checkpoint();   // snapshot just released: the WAL can reset now

    // Nothing to calculate.
    if (graph.ids.empty())
        return true;

    // 2. Calculate PageRank.
    std::vector<double> ranks = computePageRank(graph.adjacency);

    if (ranks.size() != graph.ids.size())
    {
        std::cerr << "PageRanker: Graph and rank vector sizes differ\n";
        return false;
    }

    // 3. Save the calculated ranks.
    if (!_db.savePageRanks(graph.ids, ranks))
    {
        std::cerr << "PageRanker: Failed to save PageRanks\n";
        return false;
    }

    return true;
}
