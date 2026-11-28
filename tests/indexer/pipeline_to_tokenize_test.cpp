#include "HTML_Parser.hpp"
#include "tokenizer.hpp"

#include <iostream>
#include <string>
#include <vector>
#include <functional>
#include <exception>
#include <chrono>
#include <cctype>

#ifdef _WIN32
#include <windows.h>
#endif

///////////////////////PIPELINE HELPERS/////////////////////////////
///
// Pipeline under test:   raw html  ->  extract_html_sections()  ->  tokenize()

struct pipeline_result
{
    std::string body, title, h1, h2;   // body is the CLEANED text after tokenize()
    std::vector<token> tokens;         // tokens of the body
};

// Runs the two stages exactly like the indexer will.
pipeline_result runPipeline(const std::string& html)
{
    pipeline_result r;

    extract_html_sections(html, r.body, r.title, r.h1, r.h2);
    r.tokens = tokenize(r.body);   // tokenize() cleans r.body in place

    return r;
}

// "word word word" (no positions), used to compare a whole sentence.
std::string wordsOf(const std::vector<token>& tokens)
{
    std::string out;

    for (const token& t : tokens)
    {
        if (!out.empty())
            out += ' ';
        out += t.word;
    }

    return out;
}

bool hasWord(const std::vector<token>& tokens, const std::string& word)
{
    for (const token& t : tokens)
        if (t.word == word)
            return true;

    return false;
}

// Checks the words of the body tokens. Prints OUTPUT / EXPECTED when different.
bool verifyWords(const pipeline_result& r, const std::string& expected)
{
    const std::string actual = wordsOf(r.tokens);

    if (actual == expected)
        return true;

    std::cout << "    body     [" << r.body   << "]\n"
              << "    OUTPUT   [" << actual   << "]\n"
              << "    EXPECTED [" << expected << "]\n";
    return false;
}

// Positions must go up strictly (they are used for phrase search).
bool verifyPositionsIncrease(const std::vector<token>& tokens)
{
    for (std::size_t i = 1; i < tokens.size(); ++i)
    {
        if (static_cast<long long>(tokens[i].pos) <=
            static_cast<long long>(tokens[i - 1].pos))
        {
            std::cout << "    position does not increase at token #" << i
                      << " (" << tokens[i - 1].word << "@" << tokens[i - 1].pos
                      << " then " << tokens[i].word << "@" << tokens[i].pos << ")\n";
            return false;
        }
    }
    return true;
}

// Every offset must point INSIDE the cleaned body, at the first character of
// the word (leading digits are allowed, they were cut from the stored word).
bool verifyOffsetsPointToWords(const std::string& text, const std::vector<token>& tokens)
{
    for (std::size_t i = 0; i < tokens.size(); ++i)
    {
        const token& t = tokens[i];
        std::size_t o = static_cast<std::size_t>(t.offset);

        bool ok = o < text.size() && std::isalnum((unsigned char)text[o]);

        // the character before the word must not be part of the same word
        if (ok && o > 0 && std::isalnum((unsigned char)text[o - 1]))
            ok = false;

        // skip the leading digits and the apostrophes between them
        // (1'g6 is one raw word, its stored word is "g"), then the first
        // letter must match
        std::size_t k = o;
        while (ok && k < text.size())
        {
            if (text[k] >= '0' && text[k] <= '9')
                ++k;
            else if (text[k] == '\'')
                ++k;
            else if (k + 2 < text.size() &&
                     (unsigned char)text[k]     == 0xE2 &&
                     (unsigned char)text[k + 1] == 0x80 &&
                     (unsigned char)text[k + 2] == 0x99)
                k += 3;                                   // curly apostrophe
            else
                break;
        }

        if (ok && (k >= text.size() ||
                   std::tolower((unsigned char)text[k]) != (unsigned char)t.word[0]))
            ok = false;

        if (!ok)
        {
            std::cout << "    offset of token #" << i << " (" << t.word << "@"
                      << t.pos << ") is " << o
                      << " but the text there is [" << (o < text.size() ? text.substr(o, 12) : "<outside>")
                      << "]\n";
            return false;
        }
    }
    return true;
}

// The body must come back cleaned: no double spaces, no blank lines,
// nothing at the start or the end.
bool verifyCleanText(const std::string& text)
{
    if (text.empty())
        return true;

    const bool ok =
        text.find("  ")   == std::string::npos &&
        text.find("\n\n") == std::string::npos &&
        text.find(" \n")  == std::string::npos &&
        text.find("\n ")  == std::string::npos &&
        text.front() != ' ' && text.front() != '\n' &&
        text.back()  != ' ' && text.back()  != '\n';

    if (!ok)
        std::cout << "    body is not clean: [" << text.substr(0, 80) << "...]\n";

    return ok;
}

struct test_case
{
    std::string name;
    std::function<bool()> run;
};

////////////////////////////MAIN////////////////////////////////////


int main()
{
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);   // so accents and Arabic print correctly on Windows
#endif

    std::vector<test_case> tests;

    int passed = 0;
    int failed = 0;

    // A page like the ones the crawler brings: doctype, head, style, script,
    // comment, nav, headings, entities, links, list, footer, source indentation.
    const std::string REAL_PAGE = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="utf-8">
    <title>Learn C++ in 2026 | Example Academy</title>
    <style>body { color: red; } .hero { margin: 0 }</style>
    <script>var tracker = "analytics"; function init() { alert("popup"); }</script>
    <!-- hidden comment words -->
</head>
<body>
    <nav><a href="/">Home</a> | <a href="/courses">Courses</a></nav>
    <h1>Welcome to Example Academy</h1>
    <h2>Why students don&rsquo;t quit</h2>
    <p>Our teachers have 10+ years of experience.&nbsp;Join 5,000 learners &amp; start today!</p>
    <p>Prices from $20/month. Contact us: support@example.com or visit https://example.com/pricing</p>
    <ul>
        <li>Python3 basics</li>
        <li>State-of-the-art tools</li>
    </ul>
    <footer>&copy; 2026 Example Academy. All rights reserved.</footer>
</body>
</html>
)HTML";

    // ========================================================
    // A REAL PAGE
    // ========================================================

    // Tests that the words of the visible text arrive as tokens, with the
    // entities decoded, and that nothing from script / style / comments leaks in.
    tests.push_back({
        "Real page: visible words in, script/style/comment words out",
        [&]()
        {
            const pipeline_result r = runPipeline(REAL_PAGE);

            const char* must_have[] = {
                "learn", "example", "academy", "welcome", "students", "dont",
                "quit", "teachers", "years", "experience", "join", "learners",
                "start", "today", "python", "state", "art", "tools", "reserved"
            };

            const char* must_not_have[] = {
                "tracker", "analytics", "alert", "popup", "init",
                "color", "margin", "hero", "hidden", "comment", "don"
            };

            for (const char* w : must_have)
                if (!hasWord(r.tokens, w))
                {
                    std::cout << "    missing word: " << w << '\n';
                    return false;
                }

            for (const char* w : must_not_have)
                if (hasWord(r.tokens, w))
                {
                    std::cout << "    word should not be there: " << w << '\n';
                    return false;
                }

            return true;
        }
    });

    // Tests that the tokens can be used on the returned text: positions go up,
    // and every offset points at the first character of its word.
    tests.push_back({
        "Real page: positions increase and offsets point at the words",
        [&]()
        {
            const pipeline_result r = runPipeline(REAL_PAGE);

            return
                r.tokens.size() > 30 &&
                verifyPositionsIncrease(r.tokens) &&
                verifyOffsetsPointToWords(r.body, r.tokens);
        }
    });

    // Tests that the text coming back from tokenize() (the text the snippets
    // will use) has no source indentation or blank lines left.
    tests.push_back({
        "Real page: the body text comes back clean",
        [&]()
        {
            const pipeline_result r = runPipeline(REAL_PAGE);

            return verifyCleanText(r.body);
        }
    });

    // Tests that the other three strings can go through tokenize() too.
    tests.push_back({
        "Real page: title, h1 and h2 can be tokenized as well",
        [&]()
        {
            pipeline_result r;
            extract_html_sections(REAL_PAGE, r.body, r.title, r.h1, r.h2);

            const std::vector<token> title = tokenize(r.title);
            const std::vector<token> h1    = tokenize(r.h1);
            const std::vector<token> h2    = tokenize(r.h2);

            return
                wordsOf(title) == "learn c in example academy" &&
                wordsOf(h1)    == "welcome to example academy" &&
                wordsOf(h2)    == "why students dont quit" &&
                verifyOffsetsPointToWords(r.title, title);
        }
    });

    // Tests the numbers rule across the real page: 2026, 10, 5,000 and 20 are
    // pure numbers (no token), Python3 loses its 3, support@example.com splits.
    tests.push_back({
        "Real page: numbers, prices and emails",
        [&]()
        {
            const pipeline_result r = runPipeline(REAL_PAGE);

            return
                !hasWord(r.tokens, "2026") &&
                !hasWord(r.tokens, "10") &&
                !hasWord(r.tokens, "5") &&
                !hasWord(r.tokens, "python3") &&
                hasWord(r.tokens, "python") &&
                hasWord(r.tokens, "month") &&
                hasWord(r.tokens, "support") &&
                hasWord(r.tokens, "https");
        }
    });

    // CURRENT BEHAVIOR, decide if you want it: body_text also contains the
    // title / h1 / h2 text, in page order, so those words are in the body tokens.
    tests.push_back({
        "Title, h1 and h2 words are inside the body tokens (current behavior)",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "<html><head><title>My Title</title></head>"
                "<body><h1>Main</h1><h2>Sub</h2><p>Hello</p></body></html>");

            return verifyWords(r, "my title main sub hello");
        }
    });

    // ========================================================
    // ENTITIES AND INVISIBLE CHARACTERS
    // ========================================================

    // Tests that three ways to write an apostrophe all end as "dont":
    // &rsquo; (curly), &#8217; (curly, numeric) and &#x27; (plain).
    tests.push_back({
        "Entities: three apostrophes give the same word",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "<p>don&rsquo;t don&#8217;t don&#x27;t don&apos;t</p>");

            return verifyWords(r, "dont dont dont dont");
        }
    });

    // Tests that &amp; and &nbsp; are decoded and separate words correctly.
    tests.push_back({
        "Entities: &amp; and &nbsp;",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "<p>Tom &amp; Jerry&nbsp;&nbsp;and&nbsp;Co</p>");

            return verifyWords(r, "tom jerry and co");
        }
    });

    // KNOWN: a soft hyphen (&shy;) is invisible, browsers show "international".
    // Websites put it inside long words. FAILS TODAY: the tokenizer sees a
    // symbol and splits the word into "inter" and "national".
    tests.push_back({
        "Soft hyphen inside a word (&shy;)",
        [&]()
        {
            const pipeline_result r = runPipeline("<p>inter&shy;national</p>");

            return verifyWords(r, "international");
        }
    });

    // KNOWN: a zero-width space (&#8203;) is invisible too and is used to allow
    // line breaks. FAILS TODAY for the same reason.
    tests.push_back({
        "Zero-width space inside a word (&#8203;)",
        [&]()
        {
            const pipeline_result r = runPipeline("<p>hel&#8203;lo</p>");

            return verifyWords(r, "hello");
        }
    });

    // ========================================================
    // INLINE TAGS (parser limitation 1)
    // ========================================================

    // Tests that a word cut by an inline tag stays one word.
    // FAILS TODAY: the parser adds a space after every text node.
    tests.push_back({
        "[LIMITATION 1] un<b>believ</b>able",
        [&]()
        {
            const pipeline_result r = runPipeline("<p>un<b>believ</b>able</p>");

            return verifyWords(r, "unbelievable");
        }
    });

    // Tests that formatting tags cut a word in the middle without splitting it:
    // a drop cap made with <b>, H<sub>2</sub>O, and <wbr> (an invisible line break).
    tests.push_back({
        "Formatting tags inside a word: drop cap, subscript, wbr",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "<p><b>T</b>his is a story. H<sub>2</sub>O and very<wbr>long<wbr>word</p>");

            return verifyWords(r, "this is a story h2o and verylongword");
        }
    });

    // Tests that a trailing number in a superscript still follows the numbers
    // rule: Python<sup>3</sup> is read as python3 and loses its 3.
    tests.push_back({
        "Superscript number after a word: Python<sup>3</sup>",
        [&]()
        {
            const pipeline_result r = runPipeline("<p>Python<sup>3</sup> rocks</p>");

            return verifyWords(r, "python rocks");
        }
    });

    // DECISION (by design): <span> and <a> are NOT glue tags. Menus are often
    // written <span>Home</span><span>About</span>, and gluing them would make
    // the junk word "homeabout". The price: a word cut by a <span> stays cut
    // (<span>T</span>his gives "t his").
    tests.push_back({
        "Neighbour spans and links stay separate words",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "<div><span>Home</span><span>About</span><a href=\"/x\">Contact</a><a href=\"/y\">Help</a></div>");

            return verifyWords(r, "home about contact help");
        }
    });

    // Tests that block tags written WITHOUT any whitespace between them
    // (very common in minified html) keep their words apart.
    tests.push_back({
        "Minified html: list items, cells and paragraphs without whitespace",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "<ul><li>one</li><li>two</li></ul><p>three</p><p>four</p>"
                "<table><tr><td>five</td><td>six</td></tr></table>");

            return verifyWords(r, "one two three four five six");
        }
    });

    // Tests that after the two stages the body text keeps the page structure:
    // one line per block, no blank lines. The snippets can use this text.
    // (tokenize() does the cleaning, so the parser may leave extra whitespace.)
    tests.push_back({
        "Body text has one line per block (after tokenize cleaned it)",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "<html><head><title>My Title</title></head>"
                "<body><h1>Main</h1><p>Hello <b>big</b> world</p><p>Bye</p></body></html>");

            if (r.body != "My Title\nMain\nHello big world\nBye")
            {
                std::cout << "    body [" << r.body << "]\n";
                return false;
            }

            return true;
        }
    });

    // Tests that two h1 headings stay apart in the h1 string and that a
    // formatting tag inside a heading does not add a space.
    tests.push_back({
        "Headings: two h1 and a formatting tag inside one",
        [&]()
        {
            pipeline_result r;
            extract_html_sections(
                "<body><h1>One</h1><h1>Hello <b>big</b>er world</h1><h2>A</h2><h2>B</h2></body>",
                r.body, r.title, r.h1, r.h2);

            return
                r.h1 == "One Hello biger world " &&
                r.h2 == "A B ";
        }
    });

    // Tests that normal inline tags around whole words work.
    tests.push_back({
        "Links and bold around whole words",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "<p>See <a href=\"/docs\">the docs</a>, then <b>start</b>!</p>");

            return verifyWords(r, "see the docs then start");
        }
    });

    // Tests that a pure number inside its own tag still takes a position,
    // so "windows" and "update" keep their real distance.
    tests.push_back({
        "Pure number inside a tag takes a position",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "<p>windows <b>11</b> update</p>");

            return
                r.tokens.size() == 2 &&
                r.tokens[0].word == "windows" && r.tokens[0].pos == 0 &&
                r.tokens[1].word == "update"  && r.tokens[1].pos == 2;
        }
    });

    // Tests that <br> and table cells keep words apart.
    tests.push_back({
        "br and table cells separate words",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "<p>one<br>two</p><table><tr><td>three</td><td>four</td></tr></table>");

            return verifyWords(r, "one two three four");
        }
    });

    // ========================================================
    // PAGE STRUCTURE (parser limitations 2, 3, 6)
    // ========================================================

    // Tests that menu and footer text is not indexed with the real content.
    // FAILS TODAY: nav / footer / aside are not filtered.
    tests.push_back({
        "[LIMITATION 2] menu and footer text is not indexed",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "<html><body><nav>Home About Contact</nav>"
                "<p>Real content</p><footer>Copyright Privacy</footer></body></html>");

            return verifyWords(r, "real content");
        }
    });

    // Tests that very deep nesting does not lose the text.
    // FAILS TODAY: libxml2 stops at about 256 levels.
    tests.push_back({
        "[LIMITATION 3] 300 nested divs",
        [&]()
        {
            std::string html = "<html><body>";
            for (int i = 0; i < 300; ++i) html += "<div>";
            html += "deep text";
            for (int i = 0; i < 300; ++i) html += "</div>";
            html += "</body></html>";

            const pipeline_result r = runPipeline(html);

            return verifyWords(r, "deep text");
        }
    });

    // Tests that a NUL byte inside a word does not cut or corrupt the text.
    // FAILS TODAY: a NUL byte becomes a bad character.
    tests.push_back({
        "[LIMITATION 6] NUL byte inside a word",
        [&]()
        {
            const pipeline_result r = runPipeline(std::string("<p>A\0B</p>", 10));

            return verifyWords(r, "ab");
        }
    });

    // ========================================================
    // BROKEN AND ODD INPUT
    // ========================================================

    // Tests that unclosed tags do not lose words.
    tests.push_back({
        "Malformed html: unclosed tags",
        [&]()
        {
            const pipeline_result r = runPipeline("<p>One<p>Two <b>bold <i>italic");

            return verifyWords(r, "one two bold italic");
        }
    });

    // Tests that a lone < and > in the text (not a tag) do not eat the words.
    tests.push_back({
        "Malformed html: < and > used as symbols",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "<p>five < ten and ten > five so we stop</p>");

            return verifyWords(r, "five ten and ten five so we stop");
        }
    });

    // Tests that plain text without any tag still gives tokens.
    tests.push_back({
        "Plain text without html tags",
        [&]()
        {
            const pipeline_result r = runPipeline("just some plain text");

            return verifyWords(r, "just some plain text");
        }
    });

    // Tests that an empty page gives no tokens and does not crash.
    tests.push_back({
        "Empty html",
        [&]()
        {
            const pipeline_result r = runPipeline("");

            return r.tokens.empty() && r.body.empty();
        }
    });

    // Tests that a page with only script and style gives no tokens.
    tests.push_back({
        "Only script and style",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "<html><head><style>a{}</style><script>var x = 1;</script></head></html>");

            return r.tokens.empty();
        }
    });

    // Tests that upper-case tags (old pages) are understood, script included.
    tests.push_back({
        "Upper-case tags",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "<HTML><BODY><SCRIPT>hidden()</SCRIPT><P>Hello</P></BODY></HTML>");

            return verifyWords(r, "hello");
        }
    });

    // Tests that a UTF-8 byte order mark at the start of the page is harmless.
    tests.push_back({
        "UTF-8 BOM at the start of the page",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "\xEF\xBB\xBF<html><body>hello</body></html>");

            return
                verifyWords(r, "hello") &&
                verifyOffsetsPointToWords(r.body, r.tokens);
        }
    });

    // Tests that a huge word (base64 / long url) does not crash and reaches
    // the next stage as ONE token: the stopword stage must drop it.
    tests.push_back({
        "Very long word is passed through (the stopword stage must drop it)",
        [&]()
        {
            const std::string longWord(10'000, 'x');

            const pipeline_result r = runPipeline("<p>before " + longWord + " after</p>");

            return
                r.tokens.size() == 3 &&
                r.tokens[1].word.size() == 10'000 &&
                r.tokens[2].word == "after";
        }
    });

    // Tests that random bytes (a binary file served as html) do not crash the
    // two stages, and the tokens still follow the rules.
    tests.push_back({
        "Random binary garbage",
        [&]()
        {
            std::string html = "<html><body><p>";

            unsigned int seed = 12345;
            for (int i = 0; i < 100'000; ++i)
            {
                seed = seed * 1103515245u + 12345u;
                html.push_back(static_cast<char>((seed >> 16) & 0xFF));
            }
            html += "</p></body></html>";

            const pipeline_result r = runPipeline(html);

            std::cout << "    garbage gave " << r.tokens.size() << " tokens\n";

            return
                verifyPositionsIncrease(r.tokens) &&
                verifyOffsetsPointToWords(r.body, r.tokens);
        }
    });

    // Tests that the offset of a word with an apostrophe after its leading
    // digits points at the START of the raw word (the digit), not inside it.
    // This case came out of the random garbage test (it contained 1'g6).
    tests.push_back({
        "Offset of a word like 1'g6 or 3'rd points at its first character",
        [&]()
        {
            const pipeline_result r = runPipeline("<p>3'rd place 1'g6 end</p>");

            return
                verifyWords(r, "rd place g end") &&
                r.tokens[0].offset == 0 &&
                verifyPositionsIncrease(r.tokens) &&
                verifyOffsetsPointToWords(r.body, r.tokens);
        }
    });

    // Same random-bytes test, but WITHOUT the html parser: it checks only
    // tokenize(). The result of the parser on garbage depends on the libxml2
    // version, this one does not.
    tests.push_back({
        "Random bytes straight into tokenize()",
        [&]()
        {
            std::string text;

            unsigned int seed = 98765;
            for (int i = 0; i < 200'000; ++i)
            {
                seed = seed * 1103515245u + 12345u;
                text.push_back(static_cast<char>((seed >> 16) & 0xFF));
            }

            const std::vector<token> tokens = tokenize(text);

            std::cout << "    garbage gave " << tokens.size() << " tokens\n";

            return
                !tokens.empty() &&
                verifyPositionsIncrease(tokens) &&
                verifyOffsetsPointToWords(text, tokens);
        }
    });

    // ========================================================
    // THINGS FOUND BY PROBING
    // ========================================================

    // Tests that accented letters inside ENGLISH words do not split the word.
    // resume, naive and cafe are common in English pages (CVs, menus, news).
    // FAILS TODAY: the tokenizer only knows a-z, so "r\xC3\xA9sum\xC3\xA9"
    // becomes the two junk tokens "r" and "sum".
    tests.push_back({
        "[TOKENIZER] accented letters split an English word",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "<p>my r\xC3\xA9sum\xC3\xA9 is na\xC3\xAFve and caf\xC3\xA9</p>");

            return verifyWords(r, "my r\xC3\xA9sum\xC3\xA9 is na\xC3\xAFve and caf\xC3\xA9");
        }
    });

    // Tests that text hidden from the visitor is not indexed (search engines
    // treat it as spam). FAILS TODAY: the parser does not look at the
    // hidden attribute or at style="display:none".
    tests.push_back({
        "[PARSER] hidden text is not indexed",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "<div hidden>secret words</div>"
                "<div style=\"display:none\">also hidden</div>"
                "<p>visible</p>");

            return verifyWords(r, "visible");
        }
    });

    // CURRENT BEHAVIOR, it differs from the note at the top of HTML_Parser.cpp
    // (limitation 9 says these are NOT extracted): the TEXT inside <noscript>,
    // <template> and <iframe> IS extracted today. Only attributes (alt, title)
    // are not. Decide if boilerplate like "Enable javascript" should be indexed.
    tests.push_back({
        "noscript, template and iframe text is extracted (current behavior)",
        [&]()
        {
            const pipeline_result r = runPipeline(
                "<noscript>Enable javascript</noscript>"
                "<template>tmpl words</template>"
                "<iframe>frame words</iframe>"
                "<img src=\"a.png\" alt=\"A red bicycle\">"
                "<p>main</p>");

            return verifyWords(r, "enable javascript tmpl words frame words main");
        }
    });

    // CURRENT BEHAVIOR: extract_html_sections() APPENDS to the strings it
    // receives. If one set of strings is reused for the next page, the text
    // of both pages ends up mixed. Always start every page with empty strings.
    tests.push_back({
        "extract_html_sections appends to the strings (must start empty)",
        [&]()
        {
            std::string body, title, h1, h2;

            extract_html_sections("<p>first page</p>", body, title, h1, h2);
            extract_html_sections("<p>second page</p>", body, title, h1, h2);

            const std::size_t first  = body.find("first page");
            const std::size_t second = body.find("second page");

            // both pages are in the same string, the first one before the second
            return
                first != std::string::npos &&
                second != std::string::npos &&
                first < second;
        }
    });

    // ========================================================
    // PERFORMANCE
    // ========================================================

    // Performance test: a page with 5,000 paragraphs (about 40,000 words).
    // Measures the parser and the tokenizer separately.
    tests.push_back({
        "Big page: 5000 paragraphs",
        [&]()
        {
            std::string html = "<html><head><title>Big page</title></head><body>\n";

            for (int i = 0; i < 5000; ++i)
                html += "    <p>Paragraph " + std::to_string(i) +
                        " says <b>hello</b> to the quick brown fox.</p>\n";

            html += "</body></html>";

            pipeline_result r;

            const auto t0 = std::chrono::steady_clock::now();
            extract_html_sections(html, r.body, r.title, r.h1, r.h2);
            const auto t1 = std::chrono::steady_clock::now();
            r.tokens = tokenize(r.body);
            const auto t2 = std::chrono::steady_clock::now();

            const auto parseMs = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
            const auto tokenMs = std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count();

            std::cout << "    " << html.size() << " bytes of html -> "
                      << r.tokens.size() << " tokens (parse " << parseMs
                      << " ms, tokenize " << tokenMs << " ms)\n";

            // per paragraph: paragraph, (number), says, hello, to, the, quick, brown, fox
            // = 8 words + 1 pure number, plus 2 words from the title
            return
                r.tokens.size() == 5000u * 8 + 2 &&
                verifyPositionsIncrease(r.tokens) &&
                verifyOffsetsPointToWords(r.body, r.tokens);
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

    return failed == 0 ? 0 : 1;
}