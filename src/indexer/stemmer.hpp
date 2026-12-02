#ifndef STEMMER_HPP
#define STEMMER_HPP
#include <string>
#include <libstemmer.h>

class Stemmer
{
private:
    sb_stemmer* stemmer;

public:
    Stemmer(); //throw if the stemmer initialization failed
    ~Stemmer();

     // Prevent copying the stemmer pointer
    Stemmer(const Stemmer&) = delete;
    Stemmer& operator=(const Stemmer&) = delete;

    void stem(std::string& word); // throw if the stemming failed
};

#endif