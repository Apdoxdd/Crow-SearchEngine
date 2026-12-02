#include "stemmer.hpp" 
#include <stdexcept> // --> for std::runtime_error

Stemmer::Stemmer()
{
    stemmer = sb_stemmer_new("english", "UTF_8");
    if (!stemmer)
        throw std::runtime_error("Failed to create stemmer");
}

Stemmer::~Stemmer()
{
    if (stemmer)
        sb_stemmer_delete(stemmer);
}

void Stemmer::stem(std::string& word)
{
    const sb_symbol* result = sb_stemmer_stem(
                                 stemmer,
                                 reinterpret_cast<const sb_symbol*>(word.data()),
                                 static_cast<int>(word.size()));
    
    if(result == nullptr)
    {
        throw std::runtime_error(
            "Failed to stem the word --> because of an internal resource problem such as memory allocation");
    }
        
    
    int length = sb_stemmer_length(stemmer);

    word = std::string (reinterpret_cast<const char*>(result) , length);

}
