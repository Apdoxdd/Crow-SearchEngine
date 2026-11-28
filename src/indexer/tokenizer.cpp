#include "tokenizer.hpp"
#include <cctype>
// C++ after tozenizer will go  to c will drop at stopwords
// we drop numbers --> 2026  disapear

bool is_digit(char c)
{
    return (c >= '0' && c <= '9');
}

void to_lower(char &c)
{
    if (c >= 'A' && c <= 'Z')
        c = c + 32;
}

// is there a curly apostrophe ’ (3 bytes in UTF-8) starting at position i ?
bool is_curly_apostrophe(const std::string& s, size_t i)
{
    return i + 2 < s.size() &&
           (unsigned char)s[i]     == 0xE2 &&
           (unsigned char)s[i + 1] == 0x80 &&
           (unsigned char)s[i + 2] == 0x99;
}

// how many bytes long is the invisible character that starts at position i ? (0 = none)
// soft hyphen, zero-width space / non-joiner / joiner, word joiner, BOM
size_t invisible_char_length(const std::string& s, size_t i)
{
    unsigned char a = (unsigned char)s[i];
    unsigned char b = i + 1 < s.size() ? (unsigned char)s[i + 1] : 0;
    unsigned char c = i + 2 < s.size() ? (unsigned char)s[i + 2] : 0;

    if (a == 0xC2 && b == 0xAD)                                          return 2; // soft hyphen
    if (a == 0xE2 && b == 0x80 && (c == 0x8B || c == 0x8C || c == 0x8D)) return 3; // zero-width space / non-joiner / joiner
    if (a == 0xE2 && b == 0x81 && c == 0xA0)                             return 3; // word joiner
    if (a == 0xEF && b == 0xBB && c == 0xBF)                             return 3; // BOM
    return 0;
}

void clean_whitespace(std::string& input)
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

std::vector<token> tokenize(std::string& input)
{
    //loop and clean white spaces first 

    clean_whitespace(input);    
    // keep only numbers if it aprars in the middle of the word
    //  like 1st --> st
    //  python3 --> python
    //  ca2t   --> ca2t  => its a real anonymous
    //  if the word is only numbers droped not even counted
    //  don't --> dont

    std::vector<token> tokens;
    std::string current_word = "";
    int current_pos = 0;
    size_t start = 0;
    token temp;

    auto finish_word = [&](){
        // erase any number in the end of the word
        // python3 --> python
        while (!current_word.empty() && is_digit(current_word.back())) // remove any number in the end of the word
            current_word.pop_back();

        // 1st --> st
        while (!current_word.empty() && is_digit(current_word.front()))// remove any number in the front of the word
            current_word.erase(0, 1);

        if (current_word == "") // if the word is only numbers drop
        {
            current_pos++; // increment the position counter even if we drop the word
            return;
        }
        temp.word = current_word;
        temp.pos = current_pos++;
        temp.offset = start;
        tokens.push_back(temp);
        current_word = "";
    };
       
    for (size_t i = 0; i < input.size(); i++)
    {
        char c = input[i];      // a copy, so the original text is never changed

        if (std::isalnum((unsigned char)c))
        {
            if (current_word == "" ) // set the real start of the word before drop numbers
                start = i ; 
            
            //if (current_word == "" && is_digit(c)) // escaping any number in the beginning of the word
                //continue;

            to_lower(c);
            current_word += c;
        }
        else
        {
            // AI
            size_t invisible = invisible_char_length(input, i);   // 0 = not an invisible char
            // AI
            if( is_curly_apostrophe(input, i))
            {
                //make c skip 2 because ’ is 3 bytes
                i +=2;   
            }else if (invisible > 0)
            {// AI
                i += invisible - 1;   // skip it, the word goes on
            }
            else if (c == '\'' )
            {
                // do nothing so don't --> dont
            }
            else if (current_word != "")
            {
                finish_word();
            }
        }
    }
    if (current_word != "") // handle the last word
    {
        finish_word();
    }

    return tokens;
}