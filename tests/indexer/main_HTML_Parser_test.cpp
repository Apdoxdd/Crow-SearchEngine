#include "HTML_Parser.hpp"

#include <algorithm>
#include <chrono>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <string>
#include <vector>

// ============================================================
// ASSERTION HELPERS
// ============================================================

#define REQUIRE(condition)                                              \
    do {                                                                \
        if (!(condition)) {                                             \
            std::cerr << "\n[ASSERTION FAILED] Line " << __LINE__       \
                      << ": " << #condition << '\n';                    \
            return false;                                               \
        }                                                               \
    } while (0)

#define REQUIRE_EQ(actual, expected)                                    \
    do {                                                                \
        const std::string a_ = (actual);                                \
        const std::string e_ = (expected);                              \
        if (a_ != e_) {                                                 \
            std::cerr << "\n[MISMATCH] Line " << __LINE__ << ": "       \
                      << #actual << "\n   got      [" << a_              \
                      << "]\n   expected [" << e_ << "]\n";              \
            return false;                                               \
        }                                                               \
    } while (0)

#define REQUIRE_CONTAINS(haystack, needle)                              \
    do {                                                                \
        const std::string h_ = (haystack);                              \
        const std::string n_ = (needle);                                \
        if (h_.find(n_) == std::string::npos) {                         \
            std::cerr << "\n[NOT FOUND] Line " << __LINE__ << ": "      \
                      << #haystack << "\n   looking for [" << n_         \
                      << "]\n   in (first 300 bytes) ["                 \
                      << h_.substr(0, 300) << "]\n";                     \
            return false;                                               \
        }                                                               \
    } while (0)

struct test_case
{
    std::string name;
    std::function<bool()> run;
};

// ============================================================
// TEST HELPERS
// ============================================================

// Collapse every run of whitespace to ONE space and trim both ends.
// The next pipeline stage cleans whitespace, so we only compare words + order.
static std::string norm(const std::string& s)
{
    std::string out;
    bool pending = false;
    for (unsigned char c : s)
    {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v')
            pending = !out.empty();
        else
        {
            if (pending) out += ' ';
            pending = false;
            out += static_cast<char>(c);
        }
    }
    return out;
}

struct Parsed
{
    std::string body, title, h1, h2;
};

// ---- THE CONTRACT: checked on EVERY parse of EVERY test ----
// Output must always be valid UTF-8 and must never contain things the
// tokenizer should not see (NUL, control chars, nbsp, zero-width, curly quotes ...).

static bool g_bad_output = false;

static bool valid_utf8(const std::string& s)
{
    const unsigned char* p = reinterpret_cast<const unsigned char*>(s.data());
    const size_t n = s.size();
    for (size_t i = 0; i < n;)
    {
        const unsigned char c = p[i];
        const size_t len = c < 0x80 ? 1 : (c >= 0xC2 && c <= 0xDF) ? 2 :
                           (c >= 0xE0 && c <= 0xEF) ? 3 : (c >= 0xF0 && c <= 0xF4) ? 4 : 0;
        if (len == 0 || i + len > n) return false;
        for (size_t k = 1; k < len; ++k) if ((p[i + k] & 0xC0) != 0x80) return false;
        if (c == 0xE0 && p[i + 1] < 0xA0) return false;
        if (c == 0xED && p[i + 1] > 0x9F) return false;
        if (c == 0xF0 && p[i + 1] < 0x90) return false;
        if (c == 0xF4 && p[i + 1] > 0x8F) return false;
        i += len;
    }
    return true;
}

static bool has_banned(const std::string& s)
{
    for (unsigned char c : s)
        if ((c < 0x20 && c != '\t' && c != '\n' && c != '\r' && c != '\f') || c == 0x7F) return true;

    static const char* const banned[] = {
        "\xC2\xA0",          // nbsp
        "\xC2\xAD",          // soft hyphen
        "\xE2\x80\x8B", "\xE2\x80\x8C", "\xE2\x80\x8D",   // zero-width
        "\xEF\xBB\xBF",      // BOM
        "\xEF\xBF\xBD",      // replacement char
        "\xE2\x80\x98", "\xE2\x80\x99",                   // curly single quotes
        "\xE2\x80\x9C", "\xE2\x80\x9D"                    // curly double quotes
    };
    for (const char* b : banned)
        if (s.find(b) != std::string::npos) return true;
    return false;
}

static Parsed parse(const std::string& html)
{
    Parsed p;
    extract_html_sections(html, p.body, p.title, p.h1, p.h2);

    for (const std::string* s : {&p.body, &p.title, &p.h1, &p.h2})
    {
        if (!valid_utf8(*s) || has_banned(*s))
        {
            g_bad_output = true;
            std::cerr << "\n[CONTRACT BROKEN] output is not clean UTF-8: ["
                      << s->substr(0, 200) << "]\n";
        }
    }
    return p;
}

static long long elapsed_ms(std::chrono::steady_clock::time_point t0)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - t0).count();
}

static size_t count_occurrences(const std::string& text, const std::string& word)
{
    size_t n = 0, pos = 0;
    while ((pos = text.find(word, pos)) != std::string::npos) { ++n; pos += word.size(); }
    return n;
}

static const size_t MAX_DOC = 5 * 1024 * 1024;   // crawler rejects anything bigger

// ============================================================
// B. ENCODING POLICY (UTF-8 only, bad bytes dropped, page kept)
// ============================================================

// A legacy byte is dropped, the rest of the page is kept.
bool testLegacyByteIsDropped()
{
    const Parsed p = parse(
        "<html><head><meta charset=\"windows-1252\"></head><body><p>Caf" +
        std::string(1, static_cast<char>(0xE9)) + "</p></body></html>");
    REQUIRE_EQ(norm(p.body), "Caf");
    return true;
}

bool testBadByteKeepsPage()
{
    const Parsed p = parse(
        std::string("<html><body><p>alpha ") + static_cast<char>(0xFF) + " bravo</p></body></html>");
    REQUIRE_EQ(norm(p.body), "alpha bravo");
    return true;
}

// A page can be ABOUT charsets. Visible text must never change how the page is decoded.
bool testCharsetWordInsideTextIsNotAMeta()
{
    const Parsed p = parse("<html><body><p>don\xE2\x80\x99t write charset=windows-1252 here</p></body></html>");
    REQUIRE_EQ(norm(p.body), "don't write charset=windows-1252 here");
    return true;
}

// A document cut in the middle of a multi-byte character keeps the page.
bool testTruncatedUtf8AtEndKeepsPage()
{
    const Parsed p = parse("<html><body><p>hello world</p><p>caf\xC3");
    REQUIRE_CONTAINS(p.body, "hello world");
    return true;
}

bool testTruncatedInsideTag()
{
    const Parsed p = parse("<html><body><p>hello world</p><di");
    REQUIRE_CONTAINS(p.body, "hello world");
    return true;
}

bool testTruncatedInsideAttribute()
{
    const Parsed p = parse("<html><body><p>hello world</p><a href=\"http://exa");
    REQUIRE_CONTAINS(p.body, "hello world");
    return true;
}

// Cut the same page at EVERY byte. The contract must hold for all cuts,
// and text that is complete before the cut must survive.
bool testTruncateAtEveryByte()
{
    const std::string html =
        "<html><head><title>T\xC3\xA9st</title></head><body><h1>Head</h1>"
        "<p>caf\xC3\xA9 &amp; na\xC3\xAFve &#8217; <b>bold</b> \xF0\x9F\x98\x80 end</p>"
        "<a href=\"http://example.com/x?a=1&b=2\">link</a></body></html>";
    const size_t after_h1 = html.find("</h1>") + 5;

    for (size_t i = 0; i <= html.size(); ++i)
    {
        const Parsed p = parse(html.substr(0, i));
        if (g_bad_output)
        {
            std::cerr << "   cut at byte " << i << "\n";
            return false;
        }
        if (i >= after_h1 && norm(p.body).find("Head") == std::string::npos)
        {
            std::cerr << "\n[LOST TEXT] cut at byte " << i << "\n";
            return false;
        }
    }
    return true;
}

// Not text at all (PDF, image, wrong encoding): empty output.
bool testBinaryInputRejected()
{
    std::string junk = "%PDF-1.4 ";
    for (int i = 0; i < 4000; ++i) junk += static_cast<char>(0x80 + (i % 64));   // always invalid UTF-8
    const Parsed p = parse(junk);
    REQUIRE(p.body.empty());
    REQUIRE(p.title.empty());
    REQUIRE(p.h1.empty());
    REQUIRE(p.h2.empty());
    return true;
}

// ============================================================
// C. OUTPUT HYGIENE
// ============================================================

bool testOutputsAreClearedFirst()
{
    std::string body = "junk", title = "junk", h1 = "junk", h2 = "junk";
    extract_html_sections("<p>x</p>", body, title, h1, h2);
    REQUIRE_EQ(norm(body), "x");
    REQUIRE(title.empty());
    REQUIRE(h1.empty());
    REQUIRE(h2.empty());
    return true;
}

bool testOutputsClearedOnRejectedPage()
{
    std::string junk = "%PDF-1.4 ";
    for (int i = 0; i < 4000; ++i) junk += static_cast<char>(0x80 + (i % 64));
    std::string body = "junk", title = "junk", h1 = "junk", h2 = "junk";
    extract_html_sections(junk, body, title, h1, h2);
    REQUIRE(body.empty());
    REQUIRE(title.empty());
    REQUIRE(h1.empty());
    REQUIRE(h2.empty());
    return true;
}

bool testDeterministic()
{
    const std::string html =
        "<html><head><title>T</title></head><body><h1>A</h1><p>x<b>y</b> z</p></body></html>";
    const Parsed a = parse(html);
    const Parsed b = parse(html);
    REQUIRE_EQ(a.body, b.body);
    REQUIRE_EQ(a.title, b.title);
    REQUIRE_EQ(a.h1, b.h1);
    REQUIRE_EQ(a.h2, b.h2);
    return true;
}

// ============================================================
// D. ROBUSTNESS
// ============================================================

bool testNulByte()
{
    REQUIRE_EQ(norm(parse(std::string("<p>A\0B</p>", 10)).body), "AB");
    return true;
}

bool testMisnestedTags()
{
    const Parsed p = parse("<div><b>bold<i>italic</b>text</i></div>more");
    REQUIRE_CONTAINS(p.body, "bold");
    REQUIRE_CONTAINS(p.body, "italic");
    REQUIRE_CONTAINS(p.body, "text");
    REQUIRE_CONTAINS(p.body, "more");
    return true;
}

bool testGarbageDoesNotCrash()
{
    parse("<<<<>>>>");
    parse("<p");
    parse("</p></div></body></html>");
    parse("<!DOCTYPE");
    parse("<!-- never closed");
    parse("<script>never closed");
    parse("&&&&;;;;&#99999999999;&#xZZ;");
    return true;
}

// ============================================================
// E. SIZE AND DEPTH
// ============================================================

bool testModerateNestingKeepsText()
{
    std::string html = "<html><body>";
    for (int i = 0; i < 100; ++i) html += "<div>";
    html += "deep text";
    for (int i = 0; i < 100; ++i) html += "</div>";
    html += "</body></html>";
    REQUIRE_EQ(norm(parse(html).body), "deep text");
    return true;
}

// libxml2 defaults may stop parsing here. We only require: no crash, no hang.
bool testPathologicalNestingDoesNotCrash()
{
    std::string html = "<html><body>";
    for (int i = 0; i < 10000; ++i) html += "<div>";
    html += "x";
    auto t0 = std::chrono::steady_clock::now();
    const Parsed p = parse(html);
    const long long ms = elapsed_ms(t0);
    std::cout << "    (info) 10000 unclosed divs: " << ms << " ms, body bytes = " << p.body.size() << '\n';
    REQUIRE(ms < 10000);
    return true;
}

bool testManyUnclosedInlineTags()
{
    std::string html = "<html><body>";
    for (int i = 0; i < 100000; ++i) html += "<b>x";
    auto t0 = std::chrono::steady_clock::now();
    const Parsed p = parse(html);
    const long long ms = elapsed_ms(t0);
    std::cout << "    (info) 100000 unclosed <b>: " << ms << " ms, body bytes = " << p.body.size() << '\n';
    REQUIRE(ms < 10000);
    return true;
}

bool testFiveMbManyParagraphs()
{
    std::string html = "<html><body>";
    size_t n = 0;
    while (html.size() < MAX_DOC - 64)
    {
        html += "<p>Paragraph " + std::to_string(n) + " lorem ipsum dolor</p>";
        ++n;
    }
    html += "</body></html>";
    REQUIRE(html.size() <= MAX_DOC);

    auto t0 = std::chrono::steady_clock::now();
    const Parsed p = parse(html);
    const long long ms = elapsed_ms(t0);
    std::cout << "    (info) 5MB paragraphs (" << n << "): " << ms << " ms\n";

    REQUIRE(ms < 10000);
    REQUIRE_CONTAINS(p.body, "Paragraph 0 lorem");
    REQUIRE_CONTAINS(p.body, "Paragraph " + std::to_string(n - 1) + " lorem");
    REQUIRE(count_occurrences(p.body, "Paragraph ") == n);   // nothing lost
    return true;
}

bool testFiveMbSingleTextNode()
{
    const size_t words = (MAX_DOC - 32) / 5;
    std::string html = "<html><body><p>";
    for (size_t i = 0; i < words; ++i) html += "word ";
    html += "</p></body></html>";
    REQUIRE(html.size() <= MAX_DOC);

    auto t0 = std::chrono::steady_clock::now();
    const Parsed p = parse(html);
    const long long ms = elapsed_ms(t0);
    std::cout << "    (info) 5MB single text node: " << ms << " ms\n";

    REQUIRE(ms < 10000);
    REQUIRE_EQ(std::to_string(norm(p.body).size()), std::to_string(words * 5 - 1));
    return true;
}

// 650k glue tags: every letter must be joined with no separator at this scale.
bool testFiveMbManyTinyGlueTags()
{
    const size_t n = (MAX_DOC - 64) / 8;   // "<b>a</b>" = 8 bytes
    std::string html = "<html><body><p>";
    for (size_t i = 0; i < n; ++i) html += "<b>a</b>";
    html += "</p></body></html>";
    REQUIRE(html.size() <= MAX_DOC);

    auto t0 = std::chrono::steady_clock::now();
    const Parsed p = parse(html);
    const long long ms = elapsed_ms(t0);
    std::cout << "    (info) 5MB tiny glue tags: " << ms << " ms\n";

    REQUIRE(ms < 10000);
    REQUIRE(norm(p.body) == std::string(n, 'a'));
    return true;
}

// ============================================================
// F. THE INDEXER LOOP NEVER STOPS
// ============================================================

bool testRepeatedCallsStayCorrect()
{
    const std::string html =
        "<html><head><title>T</title></head><body><h1>H</h1><p>un<b>believ</b>able</p></body></html>";
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 20000; ++i)
    {
        const Parsed p = parse(html);
        if (norm(p.body) != "T H unbelievable" || norm(p.title) != "T" || norm(p.h1) != "H")
        {
            std::cerr << "\n[FAILED] iteration " << i << " body=[" << p.body << "]\n";
            return false;
        }
    }
    std::cout << "    (info) 20000 parses: " << elapsed_ms(t0)
              << " ms. Watch Task Manager: memory should stay flat.\n";
    return true;
}

// ============================================================
// G. CONTENT TABLE  (html -> body / title / h1 / h2, whitespace normalized)
// NOTE: a hex escape like \xA9 swallows following hex digits (a-f, 0-9),
// so write "\xA9" "b" (split literal) when the next character is one.
// ============================================================

struct Row
{
    std::string name, html, body, title, h1, h2;
};

static std::vector<Row> content_rows()
{
    return {
        // ---- structure ----
        {"basic page",
         "<html><head><title>My Title</title></head><body><h1>Main</h1><h2>Sub</h2><p>Hello</p></body></html>",
         "My Title Main Sub Hello", "My Title", "Main", "Sub"},
        {"empty input", "", "", "", "", ""},
        {"whitespace only", "   \n\t  ", "", "", "", ""},
        {"plain text, no tags", "just some text", "just some text", "", "", ""},
        {"fragment without html/body", "<p>One</p><p>Two</p>", "One Two", "", "", ""},
        {"only head", "<head><title>X</title></head>", "X", "X", "", ""},
        {"uppercase tags", "<HTML><BODY><H1>Big</H1><SCRIPT>x</SCRIPT></BODY></HTML>", "Big", "", "Big", ""},
        {"unclosed paragraphs", "<p>One<p>Two", "One Two", "", "", ""},

        // ---- separators ----
        {"glue: b inside word", "<p>un<b>believ</b>able</p>", "unbelievable", "", "", ""},
        {"glue: em + strong + code", "<p>a<em>b</em>c<strong>d</strong>e<code>f</code>g</p>", "abcdefg", "", "", ""},
        {"glue inside h1", "<h1>Hello <b>big</b> world</h1>", "Hello big world", "", "Hello big world", ""},
        {"links are separate words", "<a>Home</a><a>About</a>", "Home About", "", "", ""},
        {"spans are separate words", "<span>Home</span><span>About</span>", "Home About", "", "", ""},
        {"br splits", "<p>one<br>two</p>", "one two", "", "", ""},
        {"table cells", "<table><tr><td>A</td><td>B</td></tr><tr><td>C</td></tr></table>", "A B C", "", "", ""},
        {"list items", "<ul><li>x</li><li>y</li></ul>", "x y", "", "", ""},
        {"list item with glue", "<ul><li>one</li><li>two<b>2</b></li></ul>", "one two2", "", "", ""},
        {"select is skipped", "<select><option>A</option><option>B</option></select>", "", "", "", ""},
        {"pre keeps words apart", "<pre>a  b\nc</pre>", "a b c", "", "", ""},

        // ---- headings ----
        {"many h1 / h2",
         "<h1>One</h1><h1>Two</h1><h2>A</h2><h2>B</h2>",
         "One Two A B", "", "One Two", "A B"},
        {"h3 is body only", "<h3>Third</h3>", "Third", "", "", ""},
        {"empty h1", "<h1></h1><p>x</p>", "x", "", "", ""},
        {"h1 inside section", "<section><h1>S</h1><p>t</p></section>", "S t", "", "S", ""},
        {"title with entity", "<title>A &amp; B</title>", "A & B", "A & B", "", ""},
        {"h1 with newlines", "<h1>\n   Hello\n</h1>", "Hello", "", "Hello", ""},
        {"first title only", "<title>One</title><title>Two</title>", "One Two", "One", "", ""},

        // ---- skipping ----
        {"script and style",
         "<html><head><title>T</title><style>x{color:red}</style></head>"
         "<body><script>var a='<p>no</p>';</script><p>Visible</p></body></html>",
         "T Visible", "T", "", ""},
        {"nav footer aside",
         "<nav>Home About</nav><p>Real</p><aside>Ad</aside><footer>Copyright</footer>",
         "Real", "", "", ""},
        {"h1 inside nav is skipped", "<nav><h1>Menu</h1></nav><h1>Real</h1>", "Real", "", "Real", ""},
        {"hidden attribute", "<p>shown</p><div hidden>secret</div><p hidden='hidden'>x</p>", "shown", "", "", ""},
        {"html comment", "<p>a</p><!-- secret --><p>b</p>", "a b", "", "", ""},

        // ---- entities and unicode ----
        {"named + numeric entities", "<p>Tom &amp; Jerry &#65; &lt;b&gt;</p>", "Tom & Jerry A <b>", "", "", ""},
        {"numeric entity curly quote", "<p>don&#8217;t</p>", "don't", "", "", ""},
        {"named entity eacute", "<p>caf&eacute;</p>", "caf\xC3\xA9", "", "", ""},
        {"raw curly quote, no meta", "<p>don\xE2\x80\x99t stop</p>", "don't stop", "", "", ""},
        {"raw accents, no meta", "<p>na\xC3\xAFve caf\xC3\xA9</p>", "na\xC3\xAFve caf\xC3\xA9", "", "", ""},
        {"4-byte emoji", "<p>hi \xF0\x9F\x98\x80</p>", "hi \xF0\x9F\x98\x80", "", "", ""},
        {"arabic stays intact", "<h1>\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7</h1>",
         "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7", "", "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7", ""},

        // parser must NOT drop numbers (the tokenizer does that)
        {"numbers survive parser", "<p>2024 hello 3.14 42</p>", "2024 hello 3.14 42", "", "", ""},

        // current behavior: alt text is not extracted
        {"img alt not extracted", "<img alt='logo'><p>x</p>", "x", "", "", ""},

        // ---- encoding / normalization (done in the parser, not the tokenizer) ----
        {"nbsp is a space", "<p>a&nbsp;b&nbsp;&nbsp;c</p>", "a b c", "", "", ""},
        {"soft hyphen dropped", "<p>un&shy;believ&shy;able</p>", "unbelievable", "", "", ""},
        {"zero-width space dropped", "<p>zero&#8203;width</p>", "zerowidth", "", "", ""},
        {"BOM inside text dropped", "<p>a\xEF\xBB\xBF" "b</p>", "ab", "", "", ""},
        {"curly quotes", "<p>&lsquo;hi&rsquo; &ldquo;yo&rdquo;</p>", "'hi' \"yo\"", "", "", ""},
        {"dashes and ellipsis split words",
         "<p>2010&ndash;2020 a&mdash;b wait&hellip;what</p>", "2010 2020 a b wait what", "", "", ""},
        {"ligature", "<p>\xEF\xAC\x81" "sh</p>", "fish", "", "", ""},
        {"full-width letters", "<p>\xEF\xBC\xA1\xEF\xBC\xA2</p>", "AB", "", "", ""},
        {"icon-font glyph dropped", "<p><i class=\"fa\">&#xF015;</i> Home</p>", "Home", "", "", ""},
        {"wrong meta, real UTF-8 bytes",
         "<meta charset=\"windows-1252\"><p>don\xE2\x80\x99t</p>", "don't", "", "", ""},
        {"xhtml prolog with wrong encoding",
         "<?xml version=\"1.0\" encoding=\"ISO-8859-1\"?><html><body><p>caf\xC3\xA9</p></body></html>",
         "caf\xC3\xA9", "", "", ""},
        {"BOM at start", "\xEF\xBB\xBF<p>Hello</p>", "Hello", "", "", ""},
        {"legacy byte dropped", "<p>caf\xE9 time</p>", "caf time", "", "", ""},
        {"lone continuation byte", "<p>a\x80" "b</p>", "ab", "", "", ""},

        // ---- hidden content ----
        {"display:none variants",
         "<div style=\"display:none\">x</div><div style=\"color:red; display: none !important\">y</div>"
         "<div style=\"visibility: hidden\">z</div><p>shown</p>",
         "shown", "", "", ""},
        {"aria-hidden true", "<p aria-hidden=\"true\">icon</p><p>shown</p>", "shown", "", "", ""},
        {"aria-hidden false is kept", "<p aria-hidden=\"false\">kept</p>", "kept", "", "", ""},
        {"role navigation/contentinfo",
         "<div role=\"navigation\">menu</div><div role=\"contentinfo\">foot</div><p>x</p>", "x", "", "", ""},

        // ---- non-content tags ----
        {"noscript template iframe",
         "<noscript>enable javascript</noscript><template><p>t</p></template><iframe>f</iframe><p>x</p>",
         "x", "", "", ""},
        {"svg is skipped, its title is not the page title",
         "<svg><title>icon</title><text>t</text></svg><p>x</p>", "x", "", "", ""},
        {"textarea and select skipped",
         "<textarea>draft</textarea><select><option>Egypt</option></select><p>x</p>", "x", "", "", ""},

        // ---- cookie banners ----
        {"cookie banner", "<div class=\"cookie-banner\">We use cookies</div><p>Real</p>", "Real", "", "", ""},
        {"body class must not delete the page",
         "<body class=\"cookie-consent-open\"><p>text</p></body>", "text", "", "", ""},
        {"wrapper matched by guess: fallback keeps page",
         "<div class=\"page cookie-bar-active\"><p>real article</p></div>", "real article", "", "", ""},
        {"cookie recipe is content",
         "<div class=\"cookie-recipe\"><p>Mix flour</p></div>", "Mix flour", "", "", ""},
        {"cookie policy page is content",
         "<div id=\"cookie-policy\"><p>Policy text</p></div>", "Policy text", "", "", ""},
        {"page that is only a nav stays empty", "<nav><p>only menu</p></nav>", "", "", "", ""},

        // ---- structure seen on real sites ----
        {"js-only page",
         "<html><head><title>App</title></head><body><div id=\"root\"></div><script>x()</script></body></html>",
         "App", "App", "", ""},
        {"conditional comment", "<!--[if IE]><p>old</p><![endif]--><p>x</p>", "x", "", "", ""},
        {"php block", "<?php echo 1; ?><p>x</p>", "x", "", "", ""},
        {"word o:p tags", "<p>Hello<o:p></o:p> world</p>", "Hello world", "", "", ""},
        {"content after </html>", "<html><body><p>a</p></body></html><p>b</p>", "a b", "", "", ""},
        {"two body tags", "<body><p>a</p></body><body><p>b</p></body>", "a b", "", "", ""},
        {"xhtml br", "<p>a<br/>b</p>", "a b", "", "", ""},
    };
}

// ============================================================
// MAIN
// ============================================================

int main()
{
    std::vector<test_case> tests{
        // B. Encoding policy
        {"Encoding: legacy byte dropped, page kept", testLegacyByteIsDropped},
        {"Encoding: bad byte keeps page", testBadByteKeepsPage},
        {"Encoding: 'charset=' in visible text is not a meta", testCharsetWordInsideTextIsNotAMeta},
        {"Encoding: doc cut inside a UTF-8 character keeps page", testTruncatedUtf8AtEndKeepsPage},
        {"Encoding: doc cut inside a tag", testTruncatedInsideTag},
        {"Encoding: doc cut inside an attribute", testTruncatedInsideAttribute},
        {"Encoding: cut at every byte", testTruncateAtEveryByte},
        {"Encoding: binary input rejected", testBinaryInputRejected},

        // C. Output hygiene
        {"Output: cleared before parsing", testOutputsAreClearedFirst},
        {"Output: cleared when page is rejected", testOutputsClearedOnRejectedPage},
        {"Output: deterministic", testDeterministic},

        // D. Robustness
        {"Robust: NUL byte", testNulByte},
        {"Robust: misnested tags", testMisnestedTags},
        {"Robust: garbage input", testGarbageDoesNotCrash},

        // E. Size and depth
        {"Depth: 100 nested divs keep text", testModerateNestingKeepsText},
        {"Depth: 10000 unclosed divs no crash", testPathologicalNestingDoesNotCrash},
        {"Depth: 100000 unclosed <b> no crash", testManyUnclosedInlineTags},
        {"Size: 5MB many paragraphs", testFiveMbManyParagraphs},
        {"Size: 5MB single text node", testFiveMbSingleTextNode},
        {"Size: 5MB tiny glue tags", testFiveMbManyTinyGlueTags},

        // F. Infinite loop
        {"Loop: 20000 repeated parses", testRepeatedCallsStayCorrect},
    };

    // G. Table rows become individual tests
    for (const Row& row : content_rows())
    {
        tests.push_back({"Content: " + row.name, [row]() -> bool {
            const Parsed p = parse(row.html);
            REQUIRE_EQ(norm(p.body),  row.body);
            REQUIRE_EQ(norm(p.title), row.title);
            REQUIRE_EQ(norm(p.h1),    row.h1);
            REQUIRE_EQ(norm(p.h2),    row.h2);
            return true;
        }});
    }

    int passed = 0, failed = 0;
    std::vector<std::string> failed_names;

    for (const auto& test : tests)
    {
        std::cout << "\n[ RUN      ] " << test.name << std::endl;

        g_bad_output = false;
        bool ok = false;
        try { ok = test.run(); }
        catch (const std::exception& e) { std::cout << "    exception: " << e.what() << '\n'; }
        if (ok && g_bad_output) ok = false;   // the output contract was broken somewhere

        if (ok) { std::cout << "[       OK ] " << test.name << '\n'; ++passed; }
        else    { std::cout << "[  FAILED  ] " << test.name << '\n'; ++failed; failed_names.push_back(test.name); }
    }

    std::cout << "\n================================\n"
              << "Tests passed: " << passed << '\n'
              << "Tests failed: " << failed << '\n';
    for (const auto& n : failed_names) std::cout << "  FAILED: " << n << '\n';
    std::cout << "================================\n";

    return failed == 0 ? 0 : 1;
}