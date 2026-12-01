#ifndef NORMALIZER_HPP
#define NORMALIZER_HPP

#include <string>
#include "stemmer.hpp"
#include "tokenizer.hpp"

//to use the normalizer
// initiate ur object once 
//and then call normalize func on ur string 
class Normalizer
{
    private:
        Stemmer stemmer;
    public:
        Normalizer();
        //this fun takes ur string clean it from whitespace
        //and return stemed tokens from ur string
        std::vector<token> normalize(std::string& body);

        bool is_stopword(const std::string& word);
        void clean_whitespace(std::string& input);

};

#endif