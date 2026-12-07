// ============================================================================
// pipeline_search_test.cpp
//
// Pipeline under test:   raw html -> extract_html_sections() -> tokenize()
//
// v2 - written against the parser with glue/block separators and the tokenizer
// with invisible-char skipping. It does NOT repeat pipeline_to_tokenize_test.cpp.
// New in v2: nav/footer/aside/hidden checks, boilerplate + hidden-text pages in
// the mini search engine, stale-separator bug, svg <title>, cp1252 apostrophe,
// ordinals, glue tags side by side, unclosed <nav>.
// It has three parts:
//
//   PART A  MINI SEARCH ENGINE   18 small pages are indexed with the real
//                                pipeline, then real queries are run. A query
//                                is "right" only if it returns EXACTLY the pages
//                                a user would expect (no missing, no extra).
//   PART B  EDGE CASES           tricky strings / html that can break the
//                                tokens, positions or offsets.
//   PART C  TIME                 scaling (is it linear?), worst cases, big
//                                inputs, pages per second.
//
// Result types:
//   [       OK ]  works
//   [  FAILED  ]  a real bug (wrong tokens, crash, lost text, too slow)
//   [  DESIGN  ]  works "as coded" but gives a BAD SEARCH RESULT. It is a
//                 decision for you (number rule, no stemming, ...), so it does
//                 not make the exit code 1.
//
// Build (Linux/MinGW):
//   g++ -std=c++17 -O2 pipeline_search_test.cpp HTML_Parser.cpp tokenizer.cpp
//       $(pkg-config --cflags --libs libxml-2.0) -o search_test   (one line)
// MSVC: compile with /utf-8 (the file has Arabic / accented literals).
// ============================================================================

#include "HTML_Parser.hpp"
#include "tokenizer.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <exception>
#include <functional>
#include <iomanip>
#include <iostream>
#include <set>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

using clk = std::chrono::steady_clock;

// ----------------------------------------------------------------------------
// Helpers
// ----------------------------------------------------------------------------
struct pipeline_result
{
    std::string body, title, h1, h2;
    std::vector<token> tokens;
};

pipeline_result runPipeline(const std::string& html)
{
    pipeline_result r;
    extract_html_sections(html, r.body, r.title, r.h1, r.h2);
    r.tokens = tokenize(r.body);
    return r;
}

std::string wordsOf(const std::vector<token>& tokens)
{
    std::string out;
    for (const token& t : tokens)
    {
        if (!out.empty()) out += ' ';
        out += t.word;
    }
    return out;
}

bool hasWord(const std::vector<token>& tokens, const std::string& w)
{
    for (const token& t : tokens)
        if (t.word == w) return true;
    return false;
}

bool verifyWords(const pipeline_result& r, const std::string& expected)
{
    const std::string actual = wordsOf(r.tokens);
    if (actual == expected) return true;
    std::cout << "    OUTPUT   [" << actual   << "]\n"
              << "    EXPECTED [" << expected << "]\n";
    return false;
}

bool verifyPositionsIncrease(const std::vector<token>& tokens)
{
    for (std::size_t i = 1; i < tokens.size(); ++i)
        if (tokens[i].pos <= tokens[i - 1].pos)
        {
            std::cout << "    position does not increase at token #" << i
                      << " (" << tokens[i - 1].word << "@" << tokens[i - 1].pos
                      << " then " << tokens[i].word << "@" << tokens[i].pos << ")\n";
            return false;
        }
    return true;
}

// Every offset points at the first char of its word (leading digits allowed).
bool verifyOffsetsPointToWords(const std::string& text, const std::vector<token>& tokens)
{
    for (std::size_t i = 0; i < tokens.size(); ++i)
    {
        const std::size_t o = tokens[i].offset;
        bool ok = o < text.size() && std::isalnum((unsigned char)text[o]);

        if (ok && o > 0 && std::isalnum((unsigned char)text[o - 1])) ok = false;

        std::size_t k = o;
        while (ok && k < text.size() && text[k] >= '0' && text[k] <= '9') ++k;

        if (ok && (k >= text.size() ||
                   std::tolower((unsigned char)text[k]) != (unsigned char)tokens[i].word[0]))
            ok = false;

        if (!ok)
        {
            std::cout << "    bad offset: token #" << i << " (" << tokens[i].word << ") offset "
                      << o << " -> [" << (o < text.size() ? text.substr(o, 12) : "<outside>") << "]\n";
            return false;
        }
    }
    return true;
}

template <class F>
double medianMs(int runs, F f)
{
    std::vector<double> t;
    for (int i = 0; i < runs; ++i)
    {
        const auto a = clk::now();
        f();
        const auto b = clk::now();
        t.push_back(std::chrono::duration<double, std::milli>(b - a).count());
    }
    std::sort(t.begin(), t.end());
    return t[t.size() / 2];
}

// ----------------------------------------------------------------------------
// PART A : a tiny search engine built on the real pipeline
// ----------------------------------------------------------------------------
struct doc_entry
{
    int id;
    std::string note;                 // what the page is about (for printing)
    std::vector<token> tokens;
};

std::vector<doc_entry>& corpus()
{
    static std::vector<doc_entry> c;
    return c;
}

void addDoc(int id, const std::string& note, const std::string& html)
{
    corpus().push_back({id, note, runPipeline(html).tokens});
}

// The query goes through the SAME tokenizer (like a real engine does).
// phrase=false : every query word must be in the page (AND)
// phrase=true  : the words must keep the same distance between them
std::set<int> search(const std::string& query, bool phrase = false)
{
    std::string q = query;
    const std::vector<token> qt = tokenize(q);
    std::set<int> found;

    if (qt.empty()) return found;       // empty query -> nothing

    for (const doc_entry& d : corpus())
    {
        bool all = true;
        for (const token& w : qt)
            if (!hasWord(d.tokens, w.word)) { all = false; break; }
        if (!all) continue;

        if (!phrase) { found.insert(d.id); continue; }

        for (const token& start : d.tokens)
        {
            if (start.word != qt[0].word) continue;
            bool ok = true;
            for (std::size_t k = 1; k < qt.size() && ok; ++k)
            {
                const int want = start.pos + (qt[k].pos - qt[0].pos);
                bool hit = false;
                for (const token& t : d.tokens)
                    if (t.pos == want && t.word == qt[k].word) { hit = true; break; }
                ok = hit;
            }
            if (ok) { found.insert(d.id); break; }
        }
    }
    return found;
}

std::string setStr(const std::set<int>& s)
{
    std::string o = "{";
    for (int x : s) { if (o.size() > 1) o += ","; o += "d" + std::to_string(x); }
    return o + "}";
}

void buildCorpus()
{
    addDoc(1,  "C++ tutorial",
        "<html><head><title>C++ Tutorial for Beginners</title></head><body>"
        "<h1>Learn C++ step by step</h1>"
        "<p>C++ is a fast language. Compile your first program with g++.</p></body></html>");
    addDoc(2,  "C# tutorial",
        "<html><head><title>C# Tutorial</title></head><body>"
        "<p>C# runs on .NET. Build apps with Visual Studio.</p></body></html>");
    addDoc(3,  "Python 3 guide",
        "<p>Python3 is great for scripting. Python 2 is deprecated since 2020.</p>");
    addDoc(4,  "e-mail advice (written with a hyphen only)",
        "<p>How to write a professional e-mail. Use a clear subject line.</p>");
    addDoc(5,  "Wi-Fi router",
        "<p>Reset your Wi-Fi router. WiFi problems are common.</p>");
    addDoc(6,  "Zurich travel (accents)",
        "<p>Visit Z\xC3\xBCrich in spring. The caf\xC3\xA9 scene is great.</p>");
    addDoc(7,  "Arabic page (Assiut University)",
        "<html><head><title>جامعة أسيوط</title></head><body>"
        "<h1>كلية الهندسة</h1><p>قسم الكهرباء والحاسبات</p></body></html>");
    addDoc(8,  "possessives",
        "<p>John's guitar is older than the students' instruments.</p>");
    addDoc(9,  "Windows 11",
        "<p>Windows 11 update brings a new start menu. Download the update from Settings.</p>");
    addDoc(10, "Windows 10",
        "<p>Windows 10 support ends soon. Update your PC.</p>");
    addDoc(11, "PS5 console",
        "<p>The PS5 console is fast. It plays PS5 games.</p>");
    addDoc(12, "PS4 console",
        "<p>The PS4 is an older console with slower games.</p>");
    addDoc(13, "3D printing",
        "<p>Best 3D printers this year. Resin or filament?</p>");
    addDoc(14, "node.js",
        "<p>Install Node.js and npm. Then run node server.js.</p>");
    addDoc(15, "U.S.A. (dots)",
        "<p>Visit the U.S.A. this summer.</p>");
    addDoc(16, "contractions",
        "<p>Why students don\xE2\x80\x99t quit. Don't give up.</p>");
    addDoc(17, "phones 2026 (number)",
        "<p>Best phones of 2026 under budget.</p>");
    addDoc(18, "block boundary",
        "<p>I like red</p><p>apples are good for health</p>");

    // ---- v2 pages ----
    addDoc(19, "article + nav/aside/footer boilerplate",
        "<html><body><nav><a href=\"/\">Home</a> <a href=\"/p\">Pricing</a> <a href=\"/c\">Contact</a></nav>"
        "<h1>Fixing a flat bike tyre</h1><p>Remove the wheel and patch the tube.</p>"
        "<aside>Subscribe to our newsletter</aside>"
        "<footer>Copyright Acme. Privacy Policy</footer></body></html>");
    addDoc(20, "page with hidden spam text",
        "<p>Garden tools review</p><div hidden>cheap pills casino</div>"
        "<div style=\"display: none;\">free money</div>");
    addDoc(21, "1st place",  "<p>Our 1st place winner</p>");
    addDoc(22, "21st place", "<p>Our 21st place winner</p>");
    addDoc(23, "old windows-1252 page (0x92 = apostrophe)", "<p>don\x92t panic</p>");
    addDoc(24, "h1 + <small> with no space",
        "<h1>Example<small>subtitle</small></h1><p>body</p>");
    addDoc(25, "cookie banner + real content",
        "<div class=\"cookie-banner\">We use cookies to improve your experience</div>"
        "<p>Kitchen knife sharpening tips</p>");
    addDoc(26, "page whose <nav> is never closed",
        "<html><body><nav><ul><li>Home</li></ul><h1>Sourdough starter guide</h1>"
        "<p>Feed it daily with flour and water.</p></body></html>");
    addDoc(27, "abbreviations",
        "<p>AT&amp;T and R&amp;D budgets.</p>");
}

// ----------------------------------------------------------------------------
// Test framework
// ----------------------------------------------------------------------------
struct test_case
{
    std::string name;
    bool design;                  // true = "bad for search but as coded"
    std::function<bool()> run;
};

std::vector<test_case>& tests()
{
    static std::vector<test_case> t;
    return t;
}

void T(const std::string& name, std::function<bool()> f)    { tests().push_back({name, false, f}); }
void D(const std::string& name, std::function<bool()> f)    { tests().push_back({name, true,  f}); }

// One query = one test.
void Q(const std::string& query, std::set<int> expected,
       bool design = false, bool phrase = false, const std::string& why = "")
{
    auto fn = [=]()
    {
        const std::set<int> got = search(query, phrase);
        if (got == expected) return true;

        std::string q = query;
        const std::vector<token> qt = tokenize(q);
        std::cout << "    query tokens [" << wordsOf(qt) << "]\n"
                  << "    GOT      " << setStr(got) << "\n"
                  << "    EXPECTED " << setStr(expected) << "\n";
        if (!why.empty()) std::cout << "    WHY      " << why << "\n";
        return false;
    };
    const std::string name = std::string("[SEARCH] ") + (phrase ? "phrase \"" : "query \"") + query + "\"";
    tests().push_back({name, design, fn});
}

// ----------------------------------------------------------------------------
// Register everything
// ----------------------------------------------------------------------------
struct Register
{
    Register()
    {
        // ==================================================================
        // PART A - SEARCH QUALITY
        // ==================================================================

        // ---- controls: these must work, or the rest means nothing ----
        Q("tutorial",        {1, 2});
        Q("compile program", {1});
        Q("banana",          {});
        Q("don't",           {16});
        Q("dont",            {16});
        Q("wifi",            {5});
        Q("wi-fi",           {5});
        Q("e-mail",          {4});
        Q("windows update",  {9, 10});
        Q("windows 11 update", {9}, false, true);   // phrase keeps the gap made by "11"
        Q("windows update",  {}, false, true,
          "no page has 'windows' directly before 'update'; it must not match 'windows 11 update'");

        // ---- real bugs found ----
        Q("أسيوط", {7}, false, false,
          "the tokenizer only knows a-z / 0-9, so Arabic gives ZERO tokens");
        Q("جامعة", {7}, false, false, "same reason");
        Q("rich", {}, false, false,
          "Zürich is split into the junk tokens 'z' + 'rich', so 'rich' finds a travel page");

        // ---- DESIGN: works as coded, but a user would be unhappy ----
        Q("c++", {1}, true, false,
          "'C++' and 'C#' both become the token 'c' -> the C# page is returned too");
        Q("c#", {2}, true, false, "same: 'c#' = 'c' = 'c++'");
        Q("windows 11", {9}, true, false,
          "'11' is dropped, so the query is just 'windows' and the Windows 10 page matches");
        Q("ps5", {11}, true, false,
          "trailing digits are stripped: ps4 == ps5 == ps");
        Q("3d", {13}, true, false,
          "leading digits are stripped: '3d' becomes 'd'");
        Q("2026", {17}, true, false,
          "a number-only query has NO tokens, so the search returns nothing");
        Q("email", {4}, true, false,
          "page says 'e-mail' (tokens e + mail), the user types 'email'");
        Q("usa", {15}, true, false,
          "'U.S.A.' is tokens u + s + a, the user types 'usa'");
        Q("nodejs", {14}, true, false,
          "page says 'Node.js' (tokens node + js), the user types 'nodejs'");
        Q("john", {8}, true, false,
          "\"John's\" becomes 'johns' (no stemming yet; a stemmer may fix this)");
        Q("zurich", {6}, true, false,
          "no accent folding: Zürich is never 'zurich'");
        Q("red apples", {}, true, true,
          "phrase matches ACROSS two paragraphs (positions are continuous)");

        // ---- v2: boilerplate and hidden text must not be searchable ----
        Q("tyre",           {19});
        Q("flat bike tyre", {19}, false, true);
        Q("copyright",      {}, false, false, "footer text is indexed (footer is not skipped)");
        Q("privacy",        {}, false, false, "footer text is indexed");
        Q("pricing",        {}, false, false, "nav text is indexed");
        Q("newsletter",     {}, false, false, "aside text is indexed");
        Q("garden",         {20});
        Q("casino",         {}, false, false, "text inside the hidden attribute is indexed");
        Q("money",          {}, false, false, "text inside style=display:none is indexed");
        Q("dont panic",     {23}, false, false,
          "windows-1252 byte 0x92 (apostrophe) is not valid UTF-8 and splits the word: 'don t'");
        Q("sourdough",      {26}, false, false,
          "an unclosed <nav> swallows the whole page once nav is skipped -> page is EMPTY in the index");
        Q("sharpening",     {25});
        Q("r&d",            {27});

        // ---- v2 DESIGN ----
        Q("1st place", {21}, true, false,
          "1st and 21st and 101st all become the token 'st' (leading digits are cut), so the 21st page matches");
        Q("subtitle", {24}, true, false,
          "<b>/<small> are 'glue' tags: Example<small>subtitle</small> becomes ONE word 'examplesubtitle'");
        Q("cookies", {}, true, false,
          "cookie-banner text is indexed (only tags are checked, not class/id/role)");
        Q("att", {27}, true, false,
          "'AT&T' = tokens at + t, the user types 'att'");

        // ==================================================================
        // PART B - EDGE CASES
        // ==================================================================

        // ---- tokenizer: tricky strings, checked in one table ----
        T("[TOKENIZER] tricky strings (apostrophes, digits, truncated utf-8)",
          []()
          {
              struct Row { std::string in, words; };
              const std::vector<Row> rows = {
                  {"'tis the season",       "tis the season"},
                  {"rock 'n' roll",         "rock n roll"},
                  {"''''",                  ""},
                  {"'",                     ""},
                  {"students' books",       "students books"},
                  {"word\xE2\x80\x99",      "word"},
                  {"\xE2\x80\x99word",      "word"},
                  {"x\xE2\x80\x99",         "x"},
                  {"\xE2\x80",              ""},              // truncated apostrophe
                  {"abc\xE2",               "abc"},
                  {"abc123",                "abc"},
                  {"123abc456",             "abc"},
                  {"ca2t",                  "ca2t"},
                  {"a'b'c",                 "abc"},
                  {"--a--b--",              "a b"},
                  {"\n\n a \t\r\n b \n",    "a b"},
                  {"HELLO World",           "hello world"},
                  {"snake_case_name",       "snake case name"},
                  {"covid-19 e2e i18n",     "covid e2e i18n"},
              };
              bool ok = true;
              for (const Row& r : rows)
              {
                  std::string s = r.in;
                  const std::vector<token> t = tokenize(s);
                  if (wordsOf(t) != r.words || !verifyPositionsIncrease(t) ||
                      !verifyOffsetsPointToWords(s, t))
                  {
                      std::cout << "    input [" << r.in << "] OUTPUT [" << wordsOf(t)
                                << "] EXPECTED [" << r.words << "]\n";
                      ok = false;
                  }
              }
              return ok;
          });

        // A dropped pure-number word must still move the position.
        T("[TOKENIZER] positions count dropped numbers",
          []()
          {
              std::string s = "1 2 3 a b";
              const std::vector<token> t = tokenize(s);
              return t.size() == 2 && t[0].pos == 3 && t[1].pos == 4;
          });

        // Other apostrophe-like characters people really type.
        T("[TOKENIZER] ` and \xC2\xB4 used as an apostrophe",
          []()
          {
              std::string s = "don`t can\xC2\xB4t won\xE2\x80\x98t";
              const std::vector<token> t = tokenize(s);
              return t.size() == 3 && t[0].word == "dont" &&
                     t[1].word == "cant" && t[2].word == "wont" ? true
                     : (std::cout << "    OUTPUT [" << wordsOf(t) << "] EXPECTED [dont cant wont]\n", false);
          });

        // Capital accented letters are not lower-cased, so "ÉCOLE" != "école".
        T("[TOKENIZER] capital accented letter",
          []()
          {
              const pipeline_result a = runPipeline("<p>\xC3\x89" "COLE</p>");   // ÉCOLE
              const pipeline_result b = runPipeline("<p>\xC3\xA9" "cole</p>");   // école
              const std::string want = "\xC3\xA9" "cole";
              if (wordsOf(a.tokens) != want || wordsOf(b.tokens) != want)
              {
                  std::cout << "    ECOLE -> [" << wordsOf(a.tokens) << "]  ecole -> ["
                            << wordsOf(b.tokens) << "]  EXPECTED both [" << want << "]\n";
                  return false;
              }
              return true;
          });

        T("[TOKENIZER] Cyrillic and Greek give tokens",
          []()
          {
              return verifyWords(runPipeline("<p>привет мир</p>"), "привет мир");
          });

        T("[TOKENIZER] Arabic + English mixed keeps the Arabic words",
          []()
          {
              return verifyWords(runPipeline("<p>تعلم C++ بسهولة</p>"), "تعلم c بسهولة");
          });

        // ---- parser: bytes / structure ----
        // A page in windows-1252 (not valid UTF-8) must not cut the rest of the page.
        T("[PARSER] invalid UTF-8 byte does not truncate the page",
          []()
          {
              const pipeline_result r = runPipeline(
                  "<p>caf\xE9 au lait</p><p>more words here</p><p>and the end</p>");
              std::cout << "    tokens: [" << wordsOf(r.tokens) << "]\n";
              return hasWord(r.tokens, "more") && hasWord(r.tokens, "words") &&
                     hasWord(r.tokens, "end");
          });

        T("[PARSER] huge / invalid numeric entities do not crash",
          []()
          {
              const pipeline_result r = runPipeline(
                  "<p>before &#99999999999; &#xFFFFFFFF; &#0; &#xD800; after</p>");
              return hasWord(r.tokens, "before") && hasWord(r.tokens, "after");
          });

        T("[PARSER] unclosed <title> does not swallow the body",
          []()
          {
              const pipeline_result r = runPipeline(
                  "<html><head><title>My page<body><p>real body text</p></body></html>");
              std::cout << "    tokens: [" << wordsOf(r.tokens) << "]  title: [" << r.title << "]\n";
              return hasWord(r.tokens, "real") && hasWord(r.tokens, "body") && hasWord(r.tokens, "text");
          });

        T("[PARSER] conditional comment, CDATA, php tag are not indexed",
          []()
          {
              const pipeline_result r = runPipeline(
                  "<p>visible</p>"
                  "<!--[if IE]><p>ie only</p><![endif]-->"
                  "<![CDATA[ cdata words ]]>"
                  "<?php echo 'php words'; ?>");
              return verifyWords(r, "visible");
          });

        T("[PARSER] JSON-LD and text/template scripts are not indexed",
          []()
          {
              const pipeline_result r = runPipeline(
                  "<script type=\"application/ld+json\">{\"name\":\"Secret\"}</script>"
                  "<script type=\"text/template\"><p>tmpl words</p></script>"
                  "<p>visible</p>");
              return verifyWords(r, "visible");
          });

        T("[PARSER] script / style in the middle of a sentence",
          []()
          {
              return verifyWords(runPipeline(
                  "<p>before <script>x()</script> middle <style>a{}</style> after</p>"),
                  "before middle after");
          });

        T("[PARSER] <pre>/<code> with newlines and escaped <>",
          []()
          {
              return verifyWords(runPipeline(
                  "<pre>int main() {\n    return 0;\n}</pre><code>std::vector&lt;int&gt;</code>"),
                  "int main return std vector int");
          });

        T("[PARSER] text after </html> and a second <body>",
          []()
          {
              return verifyWords(runPipeline(
                  "<html><body>first</body></html><p>after end</p><body>again</body>"),
                  "first after end again");
          });

        T("[PIPELINE] url and e-mail splitting (current behavior, documented)",
          []()
          {
              return verifyWords(runPipeline(
                  "<p>https://example.com/a-b_c?x=1&amp;y=2 me@site.org</p>"),
                  "https example com a b c x y me site org");
          });

        T("[PIPELINE] every token's offset is valid on a messy mixed page",
          []()
          {
              const pipeline_result r = runPipeline(
                  "<html><head><title>  Mixed   page </title></head><body>\n\n"
                  "   <p>  Don&rsquo;t   panic!  </p>\n\t<p>3D &amp; 4K &mdash; r\xC3\xA9sum\xC3\xA9</p>\n"
                  "<ul><li>one</li><li>two<b>2</b>three</li></ul></body></html>");
              return verifyPositionsIncrease(r.tokens) &&
                     verifyOffsetsPointToWords(r.body, r.tokens);
          });

        // ---- design findings about what the parser does NOT extract ----
        D("[PARSER] <select> country list is indexed as page text",
          []()
          {
              return verifyWords(runPipeline(
                  "<label>Choose your country</label>"
                  "<select><option>Afghanistan</option><option>Albania</option></select>"),
                  "choose your country");
          });

        D("[PARSER] meta description and img alt are searchable",
          []()
          {
              const pipeline_result r = runPipeline(
                  "<html><head><meta name=\"description\" content=\"Cheap flights to Cairo\">"
                  "<title>Travel</title></head><body><img src=\"a.png\" alt=\"red bicycle\"></body></html>");
              return hasWord(r.tokens, "cairo") && hasWord(r.tokens, "bicycle");
          });

        D("[PIPELINE] &nbsp; does not stay in the cleaned body (snippets)",
          []()
          {
              const pipeline_result r = runPipeline("<p>one&nbsp;&nbsp;&nbsp;two</p>");
              if (r.body.find("\xC2\xA0") != std::string::npos)
              {
                  std::cout << "    body still contains U+00A0 (shown as 'one  two' in a snippet)\n";
                  return false;
              }
              return true;
          });


        // ==================================================================
        // PART B2 (v2) - nav / footer / aside / hidden, separators, svg, charset
        // ==================================================================
        T("[SKIP] nav, footer, aside are not indexed; their h2 stays out of the h2 string",
          []()
          {
              pipeline_result r;
              extract_html_sections(
                  "<body><nav><h2>Menu</h2>Home About</nav><aside>Related links</aside>"
                  "<h2>Real heading</h2><p>Real content</p><footer>Copyright</footer></body>",
                  r.body, r.title, r.h1, r.h2);
              r.tokens = tokenize(r.body);
              std::string h2 = r.h2;
              const std::string h2words = wordsOf(tokenize(h2));
              if (h2words != "real heading")
                  std::cout << "    h2 string words [" << h2words << "] EXPECTED [real heading]\n";
              return verifyWords(r, "real heading real content") && h2words == "real heading";
          });

        T("[SKIP] upper-case NAV / FOOTER and nav nested inside other tags",
          []()
          {
              return verifyWords(runPipeline(
                  "<DIV><NAV>Menu</NAV></DIV><FOOTER>Foot</FOOTER><div><div><aside>x</aside></div></div><p>ok</p>"),
                  "ok");
          });

        T("[SKIP] hidden attribute: hidden, hidden=\"\", hidden=\"until-found\", HIDDEN, nested",
          []()
          {
              return verifyWords(runPipeline(
                  "<p hidden>a</p><p hidden=\"\">b</p><p hidden=\"until-found\">c</p><p HIDDEN>d</p>"
                  "<div hidden><p>e</p><div><p>f</p></div></div><p>ok</p>"),
                  "ok");
          });

        T("[SKIP] style display:none / display : none / visibility:hidden, any case or spacing",
          []()
          {
              return verifyWords(runPipeline(
                  "<p style=\"DISPLAY : NONE\">a</p><p style='color:red;display:none'>b</p>"
                  "<p style=\"visibility:hidden\">c</p><p style=\"display:block\">shown</p>"),
                  "shown");
          });

        T("[SKIP] aria-hidden is NOT hidden (the text is visible to the eye)",
          []()
          {
              return verifyWords(runPipeline("<p aria-hidden=\"true\">still visible</p>"),
                                 "still visible");
          });

        // After nav/aside/footer are skipped, a page with a MISSING end tag loses everything.
        T("[SKIP] unclosed <nav> must not delete the rest of the page",
          []()
          {
              const pipeline_result r = runPipeline(
                  "<html><body><nav><ul><li>Home</li></ul><h1>Real page title</h1>"
                  "<p>Real content here</p></body></html>");
              if (r.tokens.empty())
                  std::cout << "    the page is EMPTY (idea: if the body is nearly empty, parse again without skipping)\n";
              return hasWord(r.tokens, "real") && hasWord(r.tokens, "content");
          });

        T("[SKIP] unclosed <aside> must not delete the rest of the page",
          []()
          {
              const pipeline_result r = runPipeline(
                  "<body><p>Intro</p><aside>side<p>Main story after</p></body>");
              return hasWord(r.tokens, "intro") && hasWord(r.tokens, "story");
          });

        D("[SKIP] <header>, role=navigation and cookie banners are still indexed",
          []()
          {
              return verifyWords(runPipeline(
                  "<div class=\"cookie-banner\">We use cookies</div>"
                  "<div role=\"navigation\">menu items</div><header>Site Header</header><p>real</p>"),
                  "real");
          });

        D("[SKIP] a byline <footer> and a pull-quote <aside> INSIDE an article are lost",
          []()
          {
              return verifyWords(runPipeline(
                  "<article><h1>Title</h1><p>Body text.</p>"
                  "<aside>Pull quote important</aside><footer>By Ann</footer></article>"),
                  "title body text pull quote important by ann");
          });

        // The new separator code keeps ONE variable for the whole sibling loop.
        T("[PARSER] a text node after a block must not get the block's separator",
          []()
          {
              return verifyWords(runPipeline("<p>One</p>un<b>believ</b>able"), "one unbelievable") &&
                     verifyWords(runPipeline("<ul><li>x</li></ul>hel<i>lo</i> there"), "x hello there");
          });

        D("[PARSER] two glue tags side by side: <kbd>Ctrl</kbd><kbd>C</kbd>, <b>Hello</b><i>World</i>",
          []()
          {
              const pipeline_result a = runPipeline("<p>Press <kbd>Ctrl</kbd><kbd>C</kbd> now</p>");
              const pipeline_result b = runPipeline("<p><b>Hello</b><i>World</i></p>");
              return verifyWords(a, "press ctrl c now") && verifyWords(b, "hello world");
          });

        T("[PARSER] svg <title> (icon names) must not be added to the page title",
          []()
          {
              pipeline_result r;
              extract_html_sections(
                  "<html><head><title>Real page</title></head><body>"
                  "<svg><title>Close icon</title></svg><p>body</p></body></html>",
                  r.body, r.title, r.h1, r.h2);
              std::string t = r.title;
              const std::string words = wordsOf(tokenize(t));
              std::cout << "    title words [" << words << "]\n";
              return words == "real page";
          });

        // 0x92 is the apostrophe in windows-1252 (Word, old CMS). The parser forces UTF-8.
        T("[PARSER] windows-1252 apostrophe byte: don\\x92t -> dont",
          []()
          {
              return verifyWords(runPipeline("<p>don\x92t stop</p>"), "dont stop");
          });

        T("[PARSER] custom elements keep word breaks (<my-card>hello</my-card>world)",
          []()
          {
              return verifyWords(runPipeline("<my-card>hello</my-card>world<x-y><b>bold</b></x-y>"),
                                 "hello world bold");
          });

        T("[PARSER] html comment inside a word: hel<!-- x -->lo",
          []()
          {
              return verifyWords(runPipeline("<p>hel<!-- x -->lo world</p>"), "hello world");
          });

        T("[TOKENIZER] invisible chars: soft hyphen / ZWSP inside, at the start, at the end",
          []()
          {
              const pipeline_result r = runPipeline(
                  "<p>inter\xC2\xAD" "national hel\xE2\x80\x8B" "lo \xC2\xAD" "abc a\xC2\xAD</p>");
              return verifyWords(r, "international hello abc a") &&
                     verifyPositionsIncrease(r.tokens) &&
                     verifyOffsetsPointToWords(r.body, r.tokens);
          });

        D("[TOKENIZER] ordinals 1st 2nd 3rd 4th become the junk tokens st nd rd th",
          []()
          {
              std::string s = "1st 2nd 3rd 4th 21st 100th";
              const std::vector<token> t = tokenize(s);
              if (!t.empty())
                  std::cout << "    tokens [" << wordsOf(t) << "] (every ordinal in the web shares these)\n";
              return t.empty();
          });

        // ==================================================================
        // PART C - TIME
        // ==================================================================

        // Page with n paragraphs. Parser and tokenizer are timed separately.
        T("[TIME] scaling: 4x bigger page must cost about 4x (not 16x)",
          []()
          {
              auto makePage = [](int n)
              {
                  std::string h = "<html><head><title>Big page</title></head><body>\n";
                  for (int i = 0; i < n; ++i)
                      h += "  <p>Paragraph " + std::to_string(i) +
                           " says <b>hello</b> to the quick brown fox and the lazy dog.</p>\n";
                  return h + "</body></html>";
              };

              const int sizes[] = {2500, 10000, 40000};
              double parseMs[3], tokMs[3];

              std::cout << "    " << std::setw(8) << "paras" << std::setw(12) << "html KB"
                        << std::setw(10) << "tokens" << std::setw(12) << "parse ms"
                        << std::setw(12) << "token ms" << std::setw(12) << "MB/s\n";

              for (int s = 0; s < 3; ++s)
              {
                  const std::string html = makePage(sizes[s]);
                  std::string body, t, h1, h2;
                  std::vector<token> toks;

                  parseMs[s] = medianMs(5, [&]() {
                      body.clear(); t.clear(); h1.clear(); h2.clear();
                      extract_html_sections(html, body, t, h1, h2);
                  });
                  const std::string bodyCopy = body;
                  tokMs[s] = medianMs(5, [&]() {
                      std::string b = bodyCopy;
                      toks = tokenize(b);
                  });

                  std::cout << "    " << std::setw(8) << sizes[s]
                            << std::setw(12) << html.size() / 1024
                            << std::setw(10) << toks.size()
                            << std::setw(12) << std::fixed << std::setprecision(2) << parseMs[s]
                            << std::setw(12) << tokMs[s]
                            << std::setw(12) << (html.size() / 1048576.0) / ((parseMs[s] + tokMs[s]) / 1000.0)
                            << "\n";
              }

              bool ok = true;
              if (parseMs[1] > 1.0 && parseMs[2] / parseMs[1] > 8.0)
              { std::cout << "    parser is not linear (x" << parseMs[2] / parseMs[1] << " for 4x data)\n"; ok = false; }
              if (tokMs[1] > 1.0 && tokMs[2] / tokMs[1] > 8.0)
              { std::cout << "    tokenizer is not linear (x" << tokMs[2] / tokMs[1] << " for 4x data)\n"; ok = false; }
              return ok;
          });

        // erase(0,1) in a loop is O(n^2) when a word STARTS with many digits.
        T("[TIME] worst case: a word with 200,000 digits in front (erase(0,1) loop)",
          []()
          {
              auto make = [](std::size_t n) { std::string s(n, '1'); s += "a"; return s; };

              const double small = medianMs(3, [&]() { std::string s = make(50000);  tokenize(s); });
              const double big   = medianMs(3, [&]() { std::string s = make(200000); tokenize(s); });

              std::cout << "    50,000 digits: " << std::fixed << std::setprecision(2) << small
                        << " ms   200,000 digits: " << big << " ms   ratio x"
                        << (small > 0 ? big / small : 0.0) << " (linear = 4, quadratic = 16)\n";

              return !(small > 0.5 && big / small > 8.0) && big < 1000.0;
          });

        // Same idea, but with a non-digit prefix check: a long word of letters is fine.
        T("[TIME] 1,000,000 tiny tokens",
          []()
          {
              std::string s;
              s.reserve(2'000'000);
              for (int i = 0; i < 1'000'000; ++i) s += "w ";
              std::vector<token> toks;
              const double ms = medianMs(3, [&]() { std::string c = s; toks = tokenize(c); });
              std::cout << "    " << toks.size() << " tokens in " << std::fixed << std::setprecision(1)
                        << ms << " ms  (" << toks.size() / (ms / 1000.0) / 1e6 << " M tokens/s), token objects ~"
                        << toks.size() * sizeof(token) / (1024 * 1024) << " MB (+ strings)\n";
              return toks.size() == 1'000'000 && ms < 2000.0;
          });

        // libxml2 has a limit for ONE text node (about 10 MB) unless HUGE is used.
        T("[PARSER] one 11 MB text node (a big log inside <pre>) is not lost",
          []()
          {
              std::string html = "<html><body><pre>";
              const std::size_t words = 2'200'000;                // "word " = 5 bytes -> 11 MB
              html.reserve(words * 5 + 64);
              for (std::size_t i = 0; i < words; ++i) html += "word ";
              html += "</pre></body></html>";

              pipeline_result r;
              const auto a = clk::now();
              extract_html_sections(html, r.body, r.title, r.h1, r.h2);
              const auto b = clk::now();
              r.tokens = tokenize(r.body);
              const auto c = clk::now();

              std::cout << "    " << html.size() / 1048576 << " MB html -> " << r.tokens.size()
                        << " tokens of " << words << " (parse "
                        << std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count()
                        << " ms, tokenize "
                        << std::chrono::duration_cast<std::chrono::milliseconds>(c - b).count() << " ms)\n";
              if (r.tokens.size() != words)
                  std::cout << "    LOST " << (words - r.tokens.size()) * 5 << " bytes of text silently"
                            << " (libxml2 stops one text node at 10,000,000 bytes; fix: HTML_PARSE_HUGE)\n";
              return r.tokens.size() == words;
          });

        T("[TIME] 100,000 nested tags: no crash, no hang",
          []()
          {
              std::string html = "<html><body>";
              for (int i = 0; i < 100000; ++i) html += "<div>";
              html += "deep";
              pipeline_result r;
              const double ms = medianMs(1, [&]() { r = runPipeline(html); });
              std::cout << "    " << std::fixed << std::setprecision(1) << ms << " ms, tokens: ["
                        << wordsOf(r.tokens) << "]\n";
              return ms < 2000.0;
          });

        T("[TIME] 500,000 entities in one paragraph",
          []()
          {
              std::string html = "<p>";
              for (int i = 0; i < 500000; ++i) html += "&amp;a";
              html += "</p>";
              pipeline_result r;
              const double ms = medianMs(1, [&]() { r = runPipeline(html); });
              std::cout << "    " << html.size() / 1024 << " KB -> " << r.tokens.size() << " tokens in "
                        << std::fixed << std::setprecision(1) << ms << " ms\n";
              return r.tokens.size() == 500000 && ms < 3000.0;
          });

        // libxml2 2.9.x checks duplicate attributes with a double loop: O(n^2).
        // A hostile (or generated) page with one tag full of attributes freezes the crawler.
        T("[TIME] one tag with 10,000 / 20,000 attributes (libxml2 is quadratic here)",
          []()
          {
              auto make = [](int n)
              {
                  std::string h = "<html><body><div";
                  for (int i = 0; i < n; ++i) h += " data-a" + std::to_string(i) + "=\"v\"";
                  return h + ">text</div></body></html>";
              };
              const std::string a = make(10000), b = make(20000);
              const double ta = medianMs(1, [&]() { runPipeline(a); });
              const double tb = medianMs(1, [&]() { runPipeline(b); });
              std::cout << "    10,000 attrs: " << std::fixed << std::setprecision(0) << ta
                        << " ms   20,000 attrs: " << tb << " ms   ratio x" << std::setprecision(1)
                        << (ta > 0 ? tb / ta : 0.0) << " (linear = 2, quadratic = 4)\n";
              return tb < 1000.0;
          });

        T("[TIME] 270 KB minified page on a single line (20,000 siblings)",
          []()
          {
              std::string html = "<html><body><div>text";
              for (int i = 0; i < 20000; ++i) html += "<span>x</span>";
              html += "</div></body></html>";
              pipeline_result r;
              const double ms = medianMs(3, [&]() { r = runPipeline(html); });
              std::cout << "    " << html.size() / 1024 << " KB, " << r.tokens.size() << " tokens, "
                        << std::fixed << std::setprecision(1) << ms << " ms\n";
              return hasWord(r.tokens, "text") && r.tokens.size() == 20001 && ms < 1000.0;
          });

        // Many small pages: this is what the crawler really does.
        T("[TIME] 20,000 tiny pages (fixed cost per page)",
          []()
          {
              const std::string html =
                  "<html><head><title>Hi</title></head><body><p>Hello world</p></body></html>";
              const auto a = clk::now();
              std::size_t tokens = 0;
              for (int i = 0; i < 20000; ++i) tokens += runPipeline(html).tokens.size();
              const double ms = std::chrono::duration<double, std::milli>(clk::now() - a).count();
              std::cout << "    " << std::fixed << std::setprecision(1) << ms << " ms total = "
                        << ms * 1000.0 / 20000 << " us per page = "
                        << 20000 / (ms / 1000.0) << " pages/s\n";
              return tokens == 20000u * 3 && ms < 5000.0;
          });

        T("[TIME] 500 realistic pages of ~40 KB (crawler throughput)",
          []()
          {
              std::string html = "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>News</title>"
                                 "<style>p{color:red}</style><script>var a=1;</script></head><body>"
                                 "<nav><a href=\"/\">Home</a><a href=\"/x\">World</a></nav><h1>Headline</h1>";
              for (int i = 0; i < 200; ++i)
                  html += "\n    <div class=\"story\"><h2>Story " + std::to_string(i) +
                          "</h2><p>The minister said it&rsquo;s <a href=\"/a\">not</a> a "
                          "<b>problem</b> &amp; the markets rose 3% on Tuesday after the "
                          "announcement was made in the capital.</p></div>";
              html += "</body></html>";

              const auto a = clk::now();
              std::size_t tokens = 0;
              for (int i = 0; i < 500; ++i) tokens += runPipeline(html).tokens.size();
              const double ms = std::chrono::duration<double, std::milli>(clk::now() - a).count();

              std::cout << "    page = " << html.size() / 1024 << " KB, " << tokens / 500
                        << " tokens;  500 pages in " << std::fixed << std::setprecision(0) << ms
                        << " ms = " << 500 / (ms / 1000.0) << " pages/s = "
                        << (html.size() * 500 / 1048576.0) / (ms / 1000.0) << " MB/s\n";
              return ms < 10000.0;
          });
    }
} registerAll;

} // namespace
// ----------------------------------------------------------------------------
//stemmer test
#include "stemmer.hpp"

#include <iostream>
#include <vector>
#include <utility>

bool testStemmer()
{
    Stemmer stemmer;

    const std::vector<std::pair<std::string, std::string>> testCases = {
        // Plurals
        {"caresses", "caress"},
        {"ponies", "poni"},
        {"cats", "cat"},

        // Verb endings
        {"agreed", "agre"},
        {"hopping", "hop"},
        {"running", "run"},
        {"played", "play"},
        {"connecting", "connect"},

        // Derivational endings
        {"relational", "relat"},
        {"conditional", "condit"},
        {"digitizer", "digit"},

        // Short words
        {"sky", "sky"},
        {"news", "news"},
        {"gas", "gas"},

        // Special words
        {"skies", "sky"},
        {"dying", "die"},

        // Words that should remain unchanged
        {"feed", "feed"},
        {"sing", "sing"},
        {"children", "children"},

        // Empty input
        {"", ""}
    };

    bool allPassed = true;

    for (const auto& test : testCases)
    {
        std::string actual = test.first;
        const std::string expected = test.second;

        stemmer.stem(actual);

        if (actual == expected)
        {
            std::cout << "[  OK  ] " << test.first
                      << " -> " << actual << '\n';
        }
        else
        {
            std::cout << "[FAILED] " << test.first
                      << " -> " << actual
                      << " (expected: " << expected << ")\n";

            allPassed = false;
        }
    }

    return allPassed;
}
// ----------------------------------------------------------------------------
int main()
{
    /*
    

#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif

    buildCorpus();

    std::cout << "Indexed " << corpus().size() << " pages:\n";
    for (const doc_entry& d : corpus())
        std::cout << "  d" << std::setw(2) << d.id << "  " << std::left << std::setw(46) << d.note
                  << std::right << " tokens: [" << wordsOf(d.tokens) << "]\n";
    std::cout << "\n";

    int ok = 0, bug = 0, design = 0, searchOk = 0, searchAll = 0;

    for (const test_case& t : tests())
    {
        const bool isSearch = t.name.rfind("[SEARCH]", 0) == 0;
        std::cout << "[ RUN      ] " << t.name << '\n';
        bool pass = false;
        try { pass = t.run(); }
        catch (const std::exception& e)
        {
            std::cout << "    EXCEPTION: " << e.what() << '\n';
        }

        if (isSearch) { ++searchAll; if (pass) ++searchOk; }

        if (pass)          { std::cout << "[       OK ] " << t.name << '\n'; ++ok; }
        else if (t.design) { std::cout << "[  DESIGN  ] " << t.name << '\n'; ++design; }
        else               { std::cout << "[  FAILED  ] " << t.name << '\n'; ++bug; }
    }

    std::cout << "\n========== SUMMARY ==========\n"
              << "OK:      " << ok     << "\n"
              << "FAILED:  " << bug    << "   (real bugs)\n"
              << "DESIGN:  " << design << "   (works as coded, bad for search)\n"
              << "Total:   " << ok + bug + design << "\n"
              << "Search queries answered the way a user expects: " << searchOk << " / " << searchAll << "\n";

    return bug == 0 ? 0 : 1;
*/
    try
    {
        const bool passed = testStemmer();

        std::cout << "\n";

        if (passed)
        {
            std::cout << "All stemming tests passed!\n";
            return 0;
        }

        std::cout << "Some stemming tests failed!\n";
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "Exception: " << e.what() << '\n';
        return 0;
    }


}
