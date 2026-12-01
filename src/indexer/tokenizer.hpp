#ifndef TOKENIZER_HPP
#define TOKENIZER_HPP

#include <string>
#include <vector>


struct token{
    std::string word ;
    int pos ; // next step i will make this vector<int> positions  and handle dublicates twice before and after stemming
    size_t offset;
};

std::vector<token> tokenize(std::string&);

#endif