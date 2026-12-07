#include "Normalizer.hpp"

#include <unordered_set>

Normalizer::Normalizer()
{}

std::vector<token> Normalizer::normalize(std::string& body)
{
    clean_whitespace(body);

    std::vector<token> tokens = tokenize(body);

    // 1) remove all stopwords in one pass
    std::erase_if(tokens, [this](const token& t) { return is_stopword(t.word); });

    // 2) stem what is left
    for (token& t : tokens)
        stemmer.stem(t.word);
    
    /*
    the above is mor efficient
    for ( int i =0 ; i < tokens.size() ; )
    {
        if ( is_stopword(tokens[i].word))
        {
            tokens.erase(tokens.begin() + i);// i is not incremented because the next token 
            continue;
        }
        stemmer.stem(tokens[i++].word);
    }*/
    
    return tokens;
}

const std::unordered_set<std::string> stopwords = {
    "a", "an", "the",
    
    "and", "but", "or", "so", "than",
    "as", "at", "by", "for", "from",
    "in", "into", "on", "onto", "with",
    "about", "against", "between", "through",
    "during", "before", "after", "above",
    "below", "under", "over", "out", "off",

    "am", "is", "are", "was", "were",
    "be", "been", "being",
    "do", "does", "did",
    "have", "has", "had",

    "i", "he", "she", "it", "we", "you", "they",
    "me", "him", "her", "us", "them",
    "my", "your", "his", "its", "our", "their",
    "mine", "yours", "hers", "ours", "theirs",

    "this", "that", "these", "those",

    "each", "every", "both", "few", "some",
    "any", "all", "many", "much", "other",
    "another", "most", "more", "own", "same", "such",

    "can", "could", "may", "might",
    "shall", "should", "would", "must", "will",

    "how", "what", "when", "where",
    "why", "who", "which",

    "no", "not", "nor",

    "just", "very", "also", "too",
    "now", "then", "once"
};


bool Normalizer::is_stopword(const std::string& word)
{
    return stopwords.find(word) != stopwords.end();
}

void Normalizer::clean_whitespace(std::string& input)
{
    std::string cleaned;
    cleaned.reserve(input.size());

    bool pending_space = false;    // we saw whitespace but haven't written it yet
    bool pending_newline = false;  // and that whitespace had a newline in it

    for (char c : input)
    {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
        {
            pending_space = true;
            if (c == '\n')
                pending_newline = true;
        }
        else
        {
            // write ONE separator before the next real character
            // (nothing at the very start of the text)
            if (pending_space && !cleaned.empty())
                cleaned += pending_newline ? '\n' : ' ';

            pending_space = false;
            pending_newline = false;
            cleaned += c;
        }
    }

    input = cleaned;   // whitespace at the very end is dropped automatically
}