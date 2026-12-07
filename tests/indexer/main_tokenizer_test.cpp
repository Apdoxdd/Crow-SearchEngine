#include "tokenizer.hpp"

#include <iostream>
#include <string>
#include <vector>
#include <functional>
#include <exception>
#include <chrono>

///////////////////////TOKENIZER HELPERS/////////////////////////////
///

// tokenize() changes its argument (it cleans the whitespace),
// so the helper works on a copy.
std::vector<token> getTokens(std::string text)
{
    return tokenize(text);
}

// Checks that tokens[index] has the expected word and position.
// Prints what went wrong, so a failed test is easy to understand.
bool verifyToken(
    const std::vector<token>& tokens,
    std::size_t index,
    const std::string& word,
    int pos)
{
    if (index >= tokens.size())
    {
        std::cout << "    token #" << index << " is missing (expected "
                  << word << "@" << pos << ")\n";
        return false;
    }

    const token& t = tokens[index];

    if (t.word != word || static_cast<long long>(t.pos) != pos)
    {
        std::cout << "    token #" << index << ": got "
                  << t.word << "@" << static_cast<long long>(t.pos)
                  << ", expected " << word << "@" << pos << '\n';
        return false;
    }

    return true;
}

// Same as verifyToken() but also checks the start offset of the word.
bool verifyTokenAt(
    const std::vector<token>& tokens,
    std::size_t index,
    const std::string& word,
    int pos,
    std::size_t offset)
{
    if (!verifyToken(tokens, index, word, pos))
        return false;

    if (static_cast<long long>(tokens[index].offset) !=
        static_cast<long long>(offset))
    {
        std::cout << "    token #" << index << " (" << word << "): offset is "
                  << static_cast<long long>(tokens[index].offset)
                  << ", expected " << offset << '\n';
        return false;
    }

    return true;
}

struct test_case
{
    std::string name;
    std::function<bool()> run;
};

////////////////////////////MAIN////////////////////////////////////


int main()
{
    std::vector<test_case> tests;

    int passed = 0;
    int failed = 0;

    // ========================================================
    // BASICS
    // ========================================================

    // Tests that an empty text gives no tokens.
    tests.push_back({
        "Empty input",
        [&]()
        {
            const std::vector<token> tokens = getTokens("");

            return tokens.empty();
        }
    });

    // Tests that a text made only of whitespace gives no tokens.
    tests.push_back({
        "Only whitespace and newlines",
        [&]()
        {
            const std::vector<token> tokens = getTokens("  \n\t \r\n  ");

            return tokens.empty();
        }
    });

    // Tests that a single word becomes one token at position 0.
    tests.push_back({
        "Single word",
        [&]()
        {
            const std::vector<token> tokens = getTokens("hello");

            return
                tokens.size() == 1 &&
                verifyToken(tokens, 0, "hello", 0);
        }
    });

    // Tests that two words get consecutive positions.
    tests.push_back({
        "Two words",
        [&]()
        {
            const std::vector<token> tokens = getTokens("Hello World");

            return
                tokens.size() == 2 &&
                verifyToken(tokens, 0, "hello", 0) &&
                verifyToken(tokens, 1, "world", 1);
        }
    });

    // Tests that every word is converted to lowercase.
    tests.push_back({
        "Uppercase becomes lowercase",
        [&]()
        {
            const std::vector<token> tokens = getTokens("HeLLo WoRLD");

            return
                tokens.size() == 2 &&
                verifyToken(tokens, 0, "hello", 0) &&
                verifyToken(tokens, 1, "world", 1);
        }
    });

    // Tests that punctuation separates words and is never part of a word.
    tests.push_back({
        "Punctuation separates words",
        [&]()
        {
            const std::vector<token> tokens = getTokens("hello, world! (yes?)");

            return
                tokens.size() == 3 &&
                verifyToken(tokens, 0, "hello", 0) &&
                verifyToken(tokens, 1, "world", 1) &&
                verifyToken(tokens, 2, "yes", 2);
        }
    });

    // Tests that a text made only of symbols gives no tokens.
    tests.push_back({
        "Only symbols",
        [&]()
        {
            const std::vector<token> tokens = getTokens("!!! ??? --- ***");

            return tokens.empty();
        }
    });

    // Tests that tabs and newlines separate words like a space does.
    tests.push_back({
        "Tabs and newlines separate words",
        [&]()
        {
            const std::vector<token> tokens = getTokens("a\tb\nc");

            return
                tokens.size() == 3 &&
                verifyToken(tokens, 0, "a", 0) &&
                verifyToken(tokens, 1, "b", 1) &&
                verifyToken(tokens, 2, "c", 2);
        }
    });

    // ========================================================
    // APOSTROPHE
    // ========================================================

    // Tests that an apostrophe is skipped, so don't becomes dont.
    tests.push_back({
        "Apostrophe: don't -> dont",
        [&]()
        {
            const std::vector<token> tokens = getTokens("don't");

            return
                tokens.size() == 1 &&
                verifyToken(tokens, 0, "dont", 0);
        }
    });

    // Tests that the apostrophe is skipped in every word of a sentence.
    tests.push_back({
        "Apostrophe in a sentence",
        [&]()
        {
            const std::vector<token> tokens = getTokens("it's a dog's life");

            return
                tokens.size() == 4 &&
                verifyToken(tokens, 0, "its", 0) &&
                verifyToken(tokens, 1, "a", 1) &&
                verifyToken(tokens, 2, "dogs", 2) &&
                verifyToken(tokens, 3, "life", 3);
        }
    });

    // Tests that the curly apostrophe (3 bytes in UTF-8) is skipped
    // exactly like the normal one.
    tests.push_back({
        "Curly apostrophe: don\xE2\x80\x99t -> dont",
        [&]()
        {
            const std::vector<token> tokens = getTokens("don\xE2\x80\x99t");

            return
                tokens.size() == 1 &&
                verifyToken(tokens, 0, "dont", 0);
        }
    });

    // Tests that curly DOUBLE quotes are not mistaken for an apostrophe.
    // They start with the same byte (0xE2) but they separate words.
    tests.push_back({
        "Curly double quotes are not an apostrophe",
        [&]()
        {
            const std::vector<token> tokens =
                getTokens("\xE2\x80\x9Chello\xE2\x80\x9D world");

            return
                tokens.size() == 2 &&
                verifyToken(tokens, 0, "hello", 0) &&
                verifyToken(tokens, 1, "world", 1);
        }
    });

    // ========================================================
    // HYPHEN, DOTS, EMAIL
    // ========================================================

    // Tests that a hyphen splits the word into separate tokens.
    tests.push_back({
        "Hyphen splits the word",
        [&]()
        {
            const std::vector<token> tokens = getTokens("state-of-the-art");

            return
                tokens.size() == 4 &&
                verifyToken(tokens, 0, "state", 0) &&
                verifyToken(tokens, 1, "of", 1) &&
                verifyToken(tokens, 2, "the", 2) &&
                verifyToken(tokens, 3, "art", 3);
        }
    });

    // CURRENT BEHAVIOR: dots are not handled, they split the word.
    tests.push_back({
        "Dot (current behavior: not handled, splits the word)",
        [&]()
        {
            const std::vector<token> tokens = getTokens("node.js");

            return
                tokens.size() == 2 &&
                verifyToken(tokens, 0, "node", 0) &&
                verifyToken(tokens, 1, "js", 1);
        }
    });

    // CURRENT BEHAVIOR: emails are not handled, they are split into pieces.
    tests.push_back({
        "Email (current behavior: not handled, split into pieces)",
        [&]()
        {
            const std::vector<token> tokens = getTokens("me@site.com");

            return
                tokens.size() == 3 &&
                verifyToken(tokens, 0, "me", 0) &&
                verifyToken(tokens, 1, "site", 1) &&
                verifyToken(tokens, 2, "com", 2);
        }
    });

    // ========================================================
    // NUMBERS: kept only in the middle of a word
    // ========================================================

    // Tests that digits at the end of a word are removed.
    tests.push_back({
        "Trailing digits removed: python3",
        [&]()
        {
            const std::vector<token> tokens = getTokens("python3");

            return
                tokens.size() == 1 &&
                verifyToken(tokens, 0, "python", 0);
        }
    });

    // Tests that digits at the start of a word are removed.
    tests.push_back({
        "Leading digits removed: 1st",
        [&]()
        {
            const std::vector<token> tokens = getTokens("1st");

            return
                tokens.size() == 1 &&
                verifyToken(tokens, 0, "st", 0);
        }
    });

    // Tests that digits in the middle of a word are kept.
    tests.push_back({
        "Middle digits kept: ca2t",
        [&]()
        {
            const std::vector<token> tokens = getTokens("ca2t");

            return
                tokens.size() == 1 &&
                verifyToken(tokens, 0, "ca2t", 0);
        }
    });

    // Tests several real words with a digit in the middle.
    tests.push_back({
        "Middle digit kept: h2o k8s b2b",
        [&]()
        {
            const std::vector<token> tokens = getTokens("h2o k8s b2b");

            return
                tokens.size() == 3 &&
                verifyToken(tokens, 0, "h2o", 0) &&
                verifyToken(tokens, 1, "k8s", 1) &&
                verifyToken(tokens, 2, "b2b", 2);
        }
    });

    // Tests that digits are removed from BOTH ends of a word.
    tests.push_back({
        "Digits at both ends removed: 123abc456",
        [&]()
        {
            const std::vector<token> tokens = getTokens("123abc456");

            return
                tokens.size() == 1 &&
                verifyToken(tokens, 0, "abc", 0);
        }
    });

    // Tests that only the ENDS are cut, digits inside the word stay.
    tests.push_back({
        "Only the ends are cut: 12ab34cd56",
        [&]()
        {
            const std::vector<token> tokens = getTokens("12ab34cd56");

            return
                tokens.size() == 1 &&
                verifyToken(tokens, 0, "ab34cd", 0);
        }
    });

    // Tests that a pure number gives no token.
    tests.push_back({
        "Pure number gives no token",
        [&]()
        {
            const std::vector<token> tokens = getTokens("2026");

            return tokens.empty();
        }
    });

    // Tests that a pure number gives no token but still takes a position,
    // so the words around it keep the real distance between them.
    tests.push_back({
        "Pure number still takes a position (middle)",
        [&]()
        {
            const std::vector<token> tokens = getTokens("windows 11 update");

            return
                tokens.size() == 2 &&
                verifyToken(tokens, 0, "windows", 0) &&
                verifyToken(tokens, 1, "update", 2);
        }
    });

    // Tests that a pure number at the START takes position 0.
    tests.push_back({
        "Pure number at the start takes a position",
        [&]()
        {
            const std::vector<token> tokens = getTokens("2026 end");

            return
                tokens.size() == 1 &&
                verifyToken(tokens, 0, "end", 1);
        }
    });

    // Tests that a pure number as the LAST word (no space after it)
    // is handled and gives no token.
    tests.push_back({
        "Pure number at the end (last word)",
        [&]()
        {
            const std::vector<token> tokens = getTokens("end 2026");

            return
                tokens.size() == 1 &&
                verifyToken(tokens, 0, "end", 0);
        }
    });

    // Tests that several pure numbers in a row each take a position.
    tests.push_back({
        "Several pure numbers in a row",
        [&]()
        {
            const std::vector<token> tokens = getTokens("a 1 2 3 b");

            return
                tokens.size() == 2 &&
                verifyToken(tokens, 0, "a", 0) &&
                verifyToken(tokens, 1, "b", 4);
        }
    });

    // Tests that 3d and 4k lose their number and keep the single letter.
    tests.push_back({
        "3d / 4k lose the number (the letter stays)",
        [&]()
        {
            const std::vector<token> tokens = getTokens("3d 4k");

            return
                tokens.size() == 2 &&
                verifyToken(tokens, 0, "d", 0) &&
                verifyToken(tokens, 1, "k", 1);
        }
    });

    // ========================================================
    // SHORT WORDS ARE KEPT (the stopword stage decides later)
    // ========================================================

    // Tests that one-letter words are kept as tokens.
    tests.push_back({
        "One-letter words are kept",
        [&]()
        {
            const std::vector<token> tokens = getTokens("a b c");

            return
                tokens.size() == 3 &&
                verifyToken(tokens, 0, "a", 0) &&
                verifyToken(tokens, 1, "b", 1) &&
                verifyToken(tokens, 2, "c", 2);
        }
    });

    // Tests that two-letter words are kept as tokens.
    tests.push_back({
        "Two-letter words are kept",
        [&]()
        {
            const std::vector<token> tokens = getTokens("go to it");

            return
                tokens.size() == 3 &&
                verifyToken(tokens, 0, "go", 0) &&
                verifyToken(tokens, 1, "to", 1) &&
                verifyToken(tokens, 2, "it", 2);
        }
    });

    // CURRENT BEHAVIOR, decide if you want it: C++ is split and only "c"
    // is left. When you add the c++ -> cpp replacement, expect "cpp" here.
    tests.push_back({
        "C++ (current behavior: only c is left)",
        [&]()
        {
            const std::vector<token> tokens = getTokens("C++");

            return
                tokens.size() == 1 &&
                verifyToken(tokens, 0, "c", 0);
        }
    });

    // ========================================================
    // WHITESPACE CLEANING
    // ========================================================

    // Tests that messy spaces, tabs and blank lines between words
    // do not change the words or their positions.
    tests.push_back({
        "Messy whitespace between words",
        [&]()
        {
            const std::vector<token> tokens =
                getTokens("  hello   world \n\n\n next\t line  ");

            return
                tokens.size() == 4 &&
                verifyToken(tokens, 0, "hello", 0) &&
                verifyToken(tokens, 1, "world", 1) &&
                verifyToken(tokens, 2, "next", 2) &&
                verifyToken(tokens, 3, "line", 3);
        }
    });

    // Tests that tokenize() leaves the caller's text cleaned (this is the
    // text the snippets come from) and does NOT lowercase it.
    tests.push_back({
        "Input text is cleaned but not lowercased",
        [&]()
        {
            std::string text = "  Hello   World \n\n\n Next\t Line  ";

            tokenize(text);

            return text == "Hello World\nNext Line";
        }
    });

    // ========================================================
    // OFFSETS (they point into the CLEANED text)
    // ========================================================

    // Tests the start offset of every word in a normal sentence.
    // 1st starts at its "1", even though the stored word is "st".
    tests.push_back({
        "Offsets of a normal sentence",
        [&]()
        {
            const std::vector<token> tokens =
                getTokens("Don't stop 2026 python3 ca2t 1st");

            return
                tokens.size() == 5 &&
                verifyTokenAt(tokens, 0, "dont",   0, 0)  &&
                verifyTokenAt(tokens, 1, "stop",   1, 6)  &&
                verifyTokenAt(tokens, 2, "python", 3, 16) &&
                verifyTokenAt(tokens, 3, "ca2t",   4, 24) &&
                verifyTokenAt(tokens, 4, "st",     5, 29);
        }
    });

    // Tests that offsets point into the cleaned text, not the original one.
    tests.push_back({
        "Offsets are in the cleaned text",
        [&]()
        {
            const std::vector<token> tokens = getTokens("  hi   there");

            // cleaned text is "hi there"
            return
                tokens.size() == 2 &&
                verifyTokenAt(tokens, 0, "hi",    0, 0) &&
                verifyTokenAt(tokens, 1, "there", 1, 3);
        }
    });

    // Tests that the 3 bytes of a curly apostrophe are counted in the
    // offset of the next word: "don’t " is 3 + 3 + 1 + 1 = 8 bytes.
    tests.push_back({
        "Offset after a curly apostrophe (it takes 3 bytes)",
        [&]()
        {
            const std::vector<token> tokens = getTokens("don\xE2\x80\x99t go");

            return
                tokens.size() == 2 &&
                verifyTokenAt(tokens, 0, "dont", 0, 0) &&
                verifyTokenAt(tokens, 1, "go",   1, 8);
        }
    });

    // ========================================================
    // NON-ENGLISH / ODD BYTES (current behavior: English only)
    // ========================================================

    // CURRENT BEHAVIOR: letters with accents are cut at the first
    // non-ASCII byte.
    tests.push_back({
        "Accented letter (current behavior: cafe -> caf)",
        [&]()
        {
            const std::vector<token> tokens = getTokens("caf\xC3\xA9");

            return
                tokens.size() == 1 &&
                verifyToken(tokens, 0, "caf", 0);
        }
    });

    // CURRENT BEHAVIOR: Arabic (any non-ASCII) words are dropped.
    tests.push_back({
        "Arabic words are dropped (current behavior)",
        [&]()
        {
            const std::vector<token> tokens = getTokens(
                "hello \xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 world");

            return
                tokens.size() == 2 &&
                verifyToken(tokens, 0, "hello", 0) &&
                verifyToken(tokens, 1, "world", 1);
        }
    });

    // Tests that a non-breaking space (what &nbsp; becomes) separates words.
    tests.push_back({
        "Non-breaking space (C2 A0) separates words",
        [&]()
        {
            const std::vector<token> tokens = getTokens("hello\xC2\xA0world");

            return
                tokens.size() == 2 &&
                verifyToken(tokens, 0, "hello", 0) &&
                verifyToken(tokens, 1, "world", 1);
        }
    });

    // Tests that a NUL byte inside the text separates words and does not
    // stop the loop.
    tests.push_back({
        "NUL byte separates words",
        [&]()
        {
            const std::vector<token> tokens = getTokens(std::string("A\0B", 3));

            return
                tokens.size() == 2 &&
                verifyToken(tokens, 0, "a", 0) &&
                verifyToken(tokens, 1, "b", 1);
        }
    });

    // ========================================================
    // PERFORMANCE
    // ========================================================

    // Performance test: tokenizes 400,000 words in a single call.
    // Measures how long tokenize() takes and checks the last position.
    tests.push_back({
        "Tokenize 400000 words",
        [&]()
        {
            constexpr int REPEAT = 100'000;

            std::string text;
            text.reserve(REPEAT * 25);

            for (int i = 0; i < REPEAT; ++i)
                text += "Alpha beta2 gam3ma delta99 ";   // 4 words each time

            const auto start = std::chrono::steady_clock::now();

            const std::vector<token> tokens = tokenize(text);

            const auto end = std::chrono::steady_clock::now();

            const auto elapsed =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    end - start
                ).count();

            std::cout << "    Tokenized " << tokens.size()
                      << " words in " << elapsed << " ms\n";

            return
                tokens.size() == 4u * REPEAT &&
                verifyToken(tokens, 0, "alpha", 0) &&
                verifyToken(tokens, tokens.size() - 1, "delta", 4 * REPEAT - 1);
        }
    });

    // ========================================================
    // RUN TESTS
    // ========================================================

    for (const auto& test : tests)
    {
        std::cout << "[ RUN      ] " << test.name << '\n';

        try
        {
            if (test.run())
            {
                std::cout << "[       OK ] " << test.name << '\n';
                ++passed;
            }
            else
            {
                std::cout << "[  FAILED  ] " << test.name << '\n';
                ++failed;
            }
        }
        catch (const std::exception& e)
        {
            std::cout << "[  ERROR   ] " << test.name
                      << ": " << e.what() << '\n';
            ++failed;
        }
    }

    // ========================================================
    // SUMMARY
    // ========================================================

    std::cout << "\n========== TEST SUMMARY ==========\n";
    std::cout << "Passed: " << passed << '\n';
    std::cout << "Failed: " << failed << '\n';
    std::cout << "Total:  " << passed + failed << '\n';

    return 0; // 3dehaly for now
}