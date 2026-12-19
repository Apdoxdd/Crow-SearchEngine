#include "HTML_Parser.hpp"
#include <libxml/HTMLtree.h>

#include <cstring>
#include <limits>
#include <string>
#include <string_view>

// ============================================================================
// UTF-8 helpers
// ============================================================================

// How UTF-8 stores characters
// A char("code point") is a number (0 :21 bit) -->(0 : 0x10FFFF)
// UTF-8 stores it in 1 to 4 bytes
//  and the first byte tells you how many
//  and each byte execpt the first one are startes as 10xxxxxx

// decode_utf8 --> is there a valid character there at s[i] ?
// if yes returns its length in bytes
// or 0 if the bytes at i are not valid UTF-8
static size_t decode_utf8(const unsigned char *s // array of char, html string that we parse
                          , size_t n // html.size()
                          , size_t i // the lead byte s[i]
                          , char32_t &cp) { // It is an output parameter.
                                            // On success it holds the decoded Unicode number,
                                            // such as 0x20AC for €,
                                            // not the raw 1 to 4 bytes
    const unsigned char c = s[i];
    if (c < 0x80) // a byte below 0x80 is ASCII,so the len=1
    { cp = c;  return 1; }

    size_t len;
    char32_t min_cp;
    // cp --> first byte & mask that will used to remove the prefix
    if (c >= 0xC2 && c <= 0xDF)
    { len = 2; cp = c & 0x1F; min_cp = 0x80; }
    else if (c >= 0xE0 && c <= 0xEF)
    { len = 3; cp = c & 0x0F;min_cp = 0x800; }
    else if (c >= 0xF0 && c <= 0xF4)
    { len = 4; cp = c & 0x07; min_cp = 0x10000; }
    else return 0;

    if (i + len > n)
        return 0; // means the sequence is truncated
    for (size_t k = 1; k < len; ++k)
    {
        const unsigned char b = s[i + k];
        if ((b & 0xC0) != 0x80)
            return 0;                // each byte except the first byte should start with 10xxxxxx otherwise its invaid
        cp = (cp << 6) | (b & 0x3F); // glue all bits and put thim into cp
        // It shifts cp left 6 places to make room  , It takes the low 6 bits of the byte and ORs them in
    }
    if (cp < min_cp                       // Overlong The number was stored in more bytes than needed
        || cp > 0x10FFFF                  // Too big: cp > 0x10FFFF. Unicode ends there.
        || (cp >= 0xD800 && cp <= 0xDFFF) // nmbers are reserved for UTF-16 and are not real characters.
    )
        return 0;
    return len;
}

// true = this ASCII byte is allowed to stay in the text
static bool is_allowed_ascii(unsigned char c)
{
    if (c >= 0x20)        // space and everything printable
        return c != 0x7F; // ...except DEL a contro char

    // below 0x20 are control characters: keep only the useful whitespace ones
    return c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

// Step 1, BEFORE libxml2: make the input valid UTF-8.
// Drops the BOM, invalid bytes, NUL and control characters (keeps \t \n \r \f).
// dropped    : how many bad bytes it removed + NULs (used to detect "this is not text")
// Return value: the cleaned std::string

// a NUL byte is a byte with 0 value we will count them to detect if this html is text or not
static std::string make_valid_utf8(std::string_view html, size_t &dropped)
{
    std::string out;
    out.reserve(html.size());
    dropped = 0;

    const unsigned char *s = reinterpret_cast<const unsigned char *>(html.data());
    const size_t n = html.size(); // allocate memory once, so appending never has to reallocate
    size_t i = 0;

    // BOM: some files start with the three bytes EF BB BF.
    // They are the UTF-8 byte order mark,
    // which is invisible and not part of the text.
    // Setting i = 3 starts reading after it
    if (n >= 3 && s[0] == 0xEF && s[1] == 0xBB && s[2] == 0xBF)
        i = 3; // BOM

    // For each position, one of two things happens
    // Branch 1: ASCII byte
    while (i < n)
    {
        const unsigned char c = s[i];
        if (c < 0x80) // plain ASCII byte
        {
            if (c == 0)
            {
                ++dropped; // NUL: count it (sign of binary data) and skip it not cpied
            }
            else if (is_allowed_ascii(c))
            {
                out += static_cast<char>(c);
            }
            // any other byte is simply not copied
            ++i;
            continue;
        }

        char32_t cp;
        const size_t len = decode_utf8(s, n, i, cp);
        if (len == 0)
        {
            ++dropped;
            ++i;
            continue;
        }                                 // drop ONE bad byte
        if (cp != 0xFFFE && cp != 0xFFFF) // not allowed by libxml2 (non-char)
            out.append(html.data() + i, len);
        i += len;
    }
    return out;
}

// Step 2, on every text we output: normalize one code point.
// true  = this function appended the replacement (an empty replacement = drop)
// false = the code point is fine, the caller copies it unchanged
static bool normalize_cp(char32_t cp, std::string &out)
{
    // ---- all kinds of spaces -> ' ' ----
    if (cp == 0x00A0 || cp == 0x0085 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) ||
        cp == 0x202F || cp == 0x205F || cp == 0x3000)
    {
        out += ' ';
        return true;
    }
    if (cp == 0x2028 || cp == 0x2029)
    {
        out += '\n';
        return true;
    }

    // ---- invisible / formatting / icon-font junk -> dropped ----
    if ((cp >= 0x0080 && cp <= 0x009F) ||                               // C1 controls
        cp == 0x00AD || cp == 0x034F || cp == 0x061C || cp == 0x180E || // soft hyphen ...
        (cp >= 0x200B && cp <= 0x200F) ||                               // zero-width space/joiners, LRM/RLM
        (cp >= 0x202A && cp <= 0x202E) ||                               // bidi embeddings
        (cp >= 0x2060 && cp <= 0x206F) ||                               // word joiner, bidi isolates
        (cp >= 0xFE00 && cp <= 0xFE0F) ||                               // variation selectors
        (cp >= 0xE000 && cp <= 0xF8FF) ||                               // private use = icon fonts (Font Awesome ...)
        cp >= 0xF0000 ||                                                // private use planes
        cp == 0xFEFF || (cp >= 0xFFF0 && cp <= 0xFFFF))                 // BOM-in-text, U+FFFD, specials
        return true;

    switch (cp)
    {
    case 0x00B4:
    case 0x02BC:
    case 0x2018:
    case 0x2019:
    case 0x201B:
    case 0x2032:
        out += '\'';
        return true; // curly apostrophes -> '
    case 0x201C:
    case 0x201D:
    case 0x201E:
    case 0x201F:
    case 0x2033:
        out += '"';
        return true;
    case 0x2010:
    case 0x2011:
    case 0x2012:
    case 0x2212:
        out += '-';
        return true; // hyphen variants, minus
    case 0x2013:
    case 0x2014:
    case 0x2015: // en/em dash: "a—b" are two words
    case 0x2026: // ellipsis
    case 0x2022:
    case 0x2023:
    case 0x00B7:
    case 0x2219: // bullets
        out += ' ';
        return true;
    case 0xFB00:
        out += "ff";
        return true; // ligatures (PDF-converted pages)
    case 0xFB01:
        out += "fi";
        return true;
    case 0xFB02:
        out += "fl";
        return true;
    case 0xFB03:
        out += "ffi";
        return true;
    case 0xFB04:
        out += "ffl";
        return true;
    case 0xFB05:
    case 0xFB06:
        out += "st";
        return true;
    default:
        break;
    }

    if (cp >= 0xFF01 && cp <= 0xFF5E) // full-width ASCII -> ASCII
    {
        out += static_cast<char>(cp - 0xFEE0);
        return true;
    }

    return false;
}

// Appends `text` to `out`, normalized. Returns how many non-space bytes were added.
static size_t append_text(std::string &out, const char *text)
{
    const unsigned char *s = reinterpret_cast<const unsigned char *>(text);
    const size_t n = std::strlen(text);
    size_t added = 0;

    for (size_t i = 0; i < n;)
    {
        const unsigned char c = s[i];
        if (c < 0x80)
        {
            if (c > 0x20 && c != 0x7F)
            {
                out += static_cast<char>(c);
                ++added;
            }
            else if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f')
                out += static_cast<char>(c);
            ++i;
            continue;
        }

        char32_t cp;
        const size_t len = decode_utf8(s, n, i, cp);
        if (len == 0)
        {
            ++i;
            continue;
        }

        const size_t before = out.size();
        if (!normalize_cp(cp, out))
            out.append(text + i, len);
        for (size_t k = before; k < out.size(); ++k)
            if (static_cast<unsigned char>(out[k]) > 0x20)
                ++added;
        i += len;
    }
    return added;
}

// ============================================================================
// Tag tables
// ============================================================================

// glue tag: formatting INSIDE a word, no separator     un<b>believ</b>able -> unbelievable
static const char *const GLUE_TAGS[] = {
    "b", "strong", "i", "em", "u", "mark", "small", "big", "sub", "sup",
    "abbr", "acronym", "cite", "code", "kbd", "samp", "var", "tt", "s",
    "strike", "del", "ins", "font", "bdi", "bdo", "wbr", "q", "dfn",
    "data", "time"};

// block tag: new line.  Any other tag: a space (<span>Home</span><span>About</span>).
static const char *const BLOCK_TAGS[] = {
    "address", "article", "aside", "blockquote", "body", "br", "caption", "center",
    "dd", "details", "div", "dl", "dt", "fieldset", "figcaption", "figure",
    "footer", "form", "h1", "h2", "h3", "h4", "h5", "h6", "head", "header", "hgroup",
    "hr", "html", "legend", "li", "main", "menu", "nav", "ol", "option", "p", "pre",
    "section", "select", "summary", "table", "tbody", "textarea", "tfoot", "thead",
    "title", "tr", "ul"};

// Never text a user reads: skipped with everything inside.
static const char *const NON_CONTENT_TAGS[] = {
    "script", "style", "noscript", "template", "iframe", "svg", "math", "canvas",
    "object", "embed", "applet", "audio", "video", "map",
    "select", "datalist", "textarea" // dropdown lists (country lists!), form inputs
};

// Page chrome: skipped with everything inside.
static const char *const CHROME_TAGS[] = {"nav", "footer", "aside", "dialog"};

// "Guess" rules (disabled in the fallback pass, see extract_html_sections).
static const char *const SKIP_ROLES[] = {
    "navigation", "contentinfo", "complementary", "dialog", "alertdialog", "menu", "menubar"};
static const char *const SKIP_NAME_PATTERNS[] = {// matched inside id / class
                                                 "cookie-banner", "cookie_banner", "cookiebanner", "cookie-consent", "cookie_consent",
                                                 "cookieconsent", "cookie-notice", "cookie_notice", "cookienotice", "cookie-bar",
                                                 "cookiebar", "cookie-law", "cookielaw", "cookie-popup", "cookie-modal", "cc-window",
                                                 "cc-banner", "onetrust", "cookiebot", "didomi", "qc-cmp", "consent-banner",
                                                 "consent_banner", "gdpr-banner", "gdpr-consent", "gdpr-notice", "gdpr-popup"};

template <size_t N>
static bool tag_in(const xmlChar *name, const char *const (&list)[N])
{
    for (size_t i = 0; i < N; ++i)
        if (xmlStrcasecmp(name, BAD_CAST list[i]) == 0)
            return true;
    return false;
}

static bool name_is(const xmlChar *name, const char *expected)
{
    return xmlStrcasecmp(name, BAD_CAST expected) == 0;
}

// 0 = no separator (glue), '\n' = block, ' ' = everything else
static char separator_for(const xmlChar *tag)
{
    if (tag_in(tag, GLUE_TAGS))
        return 0;
    if (tag_in(tag, BLOCK_TAGS))
        return '\n';
    return ' ';
}

// ============================================================================
// Skipping rules
// ============================================================================

static std::string lower_ascii(std::string s)
{
    for (char &c : s)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c + 32);
    return s;
}

static std::string attr_value(xmlAttr *a)
{
    xmlChar *v = xmlNodeListGetString(a->doc, a->children, 1);
    std::string s = v ? reinterpret_cast<const char *>(v) : "";
    if (v)
        xmlFree(v);
    return s;
}

// One pass over the attributes of an element.
static bool hidden_or_boilerplate(xmlNode *node, bool guess_rules)
{
    for (xmlAttr *a = node->properties; a != nullptr; a = a->next)
    {
        if (a->name == nullptr)
            continue;

        if (name_is(a->name, "hidden"))
            return true; // always

        const bool is_aria = name_is(a->name, "aria-hidden");
        const bool is_style = name_is(a->name, "style");
        const bool is_role = guess_rules && name_is(a->name, "role");
        const bool is_name = guess_rules && (name_is(a->name, "id") || name_is(a->name, "class"));
        if (!is_aria && !is_style && !is_role && !is_name)
            continue;

        const std::string v = lower_ascii(attr_value(a));

        if (is_aria && v == "true")
            return true;

        if (is_style)
        {
            std::string compact;
            for (char c : v)
                if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
                    compact += c;
            if (compact.find("display:none") != std::string::npos ||
                compact.find("visibility:hidden") != std::string::npos)
                return true;
        }
        if (is_role)
            for (const char *role : SKIP_ROLES)
                if (v == role)
                    return true;

        if (is_name)
            for (const char *p : SKIP_NAME_PATTERNS)
                if (v.find(p) != std::string::npos)
                    return true;
    }
    return false;
}

static bool should_skip(xmlNode *node, bool guess_rules)
{
    if (tag_in(node->name, NON_CONTENT_TAGS))
        return true;
    if (tag_in(node->name, CHROME_TAGS))
        return true;

    // <html> and <body> are never skipped because of their attributes
    // (<body class="cookie-consent-open"> is real and would delete the page).
    if (name_is(node->name, "html") || name_is(node->name, "body"))
        return false;

    return hidden_or_boilerplate(node, guess_rules);
}

// ============================================================================
// Single tree walk that fills body / title / h1 / h2
// ============================================================================

struct Sink
{
    std::string &body;
    std::string &title;
    std::string &h1;
    std::string &h2;
    bool guess_rules;
    int in_title = 0, in_h1 = 0, in_h2 = 0;
    bool title_done = false;  // only the FIRST <title> is the title
    size_t content_bytes = 0; // non-space bytes of real content (outside <title>)

    Sink(std::string &b, std::string &t, std::string &a, std::string &c, bool guess)
        : body(b), title(t), h1(a), h2(c), guess_rules(guess) {}
};

static void emit_text(Sink &sk, const xmlChar *content)
{
    const size_t start = sk.body.size();
    const size_t added = append_text(sk.body, reinterpret_cast<const char *>(content));
    if (sk.in_title == 0)
        sk.content_bytes += added;

    if (sk.in_title || sk.in_h1 || sk.in_h2)
    {
        const std::string_view piece(sk.body.data() + start, sk.body.size() - start);
        if (sk.in_title)
            sk.title.append(piece);
        if (sk.in_h1)
            sk.h1.append(piece);
        if (sk.in_h2)
            sk.h2.append(piece);
    }
}

static void emit_sep(Sink &sk, char sep)
{
    if (sep == 0)
        return;
    sk.body += sep;
    if (sk.in_title)
        sk.title += sep;
    if (sk.in_h1)
        sk.h1 += sep;
    if (sk.in_h2)
        sk.h2 += sep;
}

static void walk(xmlNode *node, Sink &sk)
{
    for (xmlNode *cur = node; cur != nullptr; cur = cur->next)
    {
        if (cur->type == XML_TEXT_NODE || cur->type == XML_CDATA_SECTION_NODE)
        {
            if (cur->content != nullptr)
                emit_text(sk, cur->content);
            continue;
        }
        if (cur->type != XML_ELEMENT_NODE)
            continue; // comments, <?php ?>, doctype

        if (should_skip(cur, sk.guess_rules))
            continue;

        const char sep = separator_for(cur->name);
        const bool is_title = !sk.title_done && name_is(cur->name, "title");
        const bool is_h1 = name_is(cur->name, "h1");
        const bool is_h2 = name_is(cur->name, "h2");

        emit_sep(sk, sep);
        if (is_title)
            ++sk.in_title;
        if (is_h1)
            ++sk.in_h1;
        if (is_h2)
            ++sk.in_h2;

        walk(cur->children, sk);

        if (is_title)
        {
            --sk.in_title;
            sk.title_done = true;
            sk.title += ' ';
        }
        if (is_h1)
        {
            --sk.in_h1;
            sk.h1 += ' ';
        } // keeps two H1s apart
        if (is_h2)
        {
            --sk.in_h2;
            sk.h2 += ' ';
        }
        emit_sep(sk, sep);
    }
}

// ============================================================================
// Public function (same interface as before)
// ============================================================================

void extract_html_sections(
    const std::string &html,
    std::string &body_text,
    std::string &title_text,
    std::string &header1_text,
    std::string &header2_text)
{
    body_text.clear();
    title_text.clear();
    header1_text.clear();
    header2_text.clear();

    if (html.empty() || html.size() > static_cast<size_t>(std::numeric_limits<int>::max()))
        return;

    size_t dropped = 0;
    const std::string clean = make_valid_utf8(html, dropped);

    // Mostly invalid bytes = not UTF-8 text (PDF, image, cp1251 page ...): nothing to index.
    if (clean.empty() || dropped * 10 > html.size())
        return;

    // Encoding is forced to UTF-8 and IGNORE_ENC makes libxml2 ignore <meta charset>.
    constexpr int options =
        HTML_PARSE_RECOVER | HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING |
        HTML_PARSE_NONET | HTML_PARSE_IGNORE_ENC;

    htmlDocPtr doc = htmlReadMemory(clean.data(), static_cast<int>(clean.size()),
                                    nullptr, "UTF-8", options);
    if (!doc)
        return;

    if (xmlNode *root = xmlDocGetRootElement(doc))
    {
        // Pass 0: with the id/class/role guesses. If they deleted the WHOLE page
        // (e.g. <div class="page cookie-bar-active"> wraps everything), run again
        // without the guesses. A wrong guess must never cost us a page.
        for (int pass = 0; pass < 2; ++pass)
        {
            body_text.clear();
            title_text.clear();
            header1_text.clear();
            header2_text.clear();
            Sink sk(body_text, title_text, header1_text, header2_text, /*guess_rules=*/pass == 0);
            walk(root, sk);
            if (sk.content_bytes > 0)
                break;
        }
    }
    xmlFreeDoc(doc);
}

//////////   TESTS  (they only PRINT )

/*
#include "HTML_Parser.hpp"
#include <libxml/HTMLtree.h>

#include <string_view>
#include <limits>
#include <cctype>

// ----------------------------------------------------------------------------
// KNOWN LIMITATIONS (not handled yet), most important first.
// Each one has a test below (search "KNOWN BUG") that shows the current behavior.
//
//  1. Words split by inline tags: "un<b>believ</b>able" -> "un believ able"
//     (a ' ' is added after every text node). Hurts search. Fix: add the
//     space only at block-level tags (p, div, h1, li, br, td ...).    ---> fixed
//  2. Page/menu/footer/cookie-banner text goes into body_text with the real
//     content (no <nav>, <header>, <footer>, <aside> filtering).
//  3. Deep nesting (> ~256 levels): libxml2 stops parsing, the page text is
//     lost. Fix: HTML_PARSE_HUGE + our own depth limit (the recursion below
//     can overflow the stack on very deep pages).                          --> i do not need this deep
//  4. Charset is forced to UTF-8: pages in windows-1252 / windows-1256 come out
//     garbled. Fix: pass the charset from the HTTP Content-Type header.     ---> fixed
//  5. Whitespace is not cleaned: newlines/indentation from the source stay.
//  6. A NUL byte ('\0') in the page becomes a corrupted character.           --> handled at tokenizer.cpp
//  9. Not extracted: alt/title attributes, <noscript>, <iframe>, <template>.
//
// ----------------------------------------------------------------------------


//fix limitatoin n.1

// ----------------------------------------------------------------------------
// SEPARATORS between pieces of text. Every tag is one of three kinds:
//
//   glue tag  : formatting INSIDE a word, no separator
//               un<b>believ</b>able  ->  unbelievable
//   block tag : starts a new line
//               <p>One</p><p>Two</p> ->  One\nTwo
//   any other : a space (links, spans, table cells ... are usually separate items)
//               <a>Home</a><a>About</a> -> Home About
//
// NOTE: <span> and <a> are NOT glue tags on purpose. Menus are often written
// as <span>Home</span><span>About</span> and would become "HomeAbout".
// ----------------------------------------------------------------------------
// ----------------------------------------------------------------------------
// ENCODING DETECTION
// ----------------------------------------------------------------------------

// Checks whether the entire byte sequence is valid UTF-8.
static bool is_valid_utf8(std::string_view text)
{
    size_t i = 0;

    while (i < text.size())
    {
        unsigned char c = static_cast<unsigned char>(text[i]);

        // ASCII: 0xxxxxxx
        if (c <= 0x7F)
        {
            ++i;
            continue;
        }

        // Determine the number of bytes in this UTF-8 character.
        size_t length = 0;

        if (c >= 0xC2 && c <= 0xDF)
            length = 2;
        else if (c >= 0xE0 && c <= 0xEF)
            length = 3;
        else if (c >= 0xF0 && c <= 0xF4)
            length = 4;
        else
            return false;

        // Check that enough bytes remain.
        if (i + length > text.size())
            return false;

        // Every continuation byte must have the form 10xxxxxx.
        for (size_t j = 1; j < length; ++j)
        {
            unsigned char next =
                static_cast<unsigned char>(text[i + j]);

            if (next < 0x80 || next > 0xBF)
                return false;
        }

        unsigned char second =
            static_cast<unsigned char>(text[i + 1]);

        // Reject overlong sequences, UTF-16 surrogates,
        // and code points above U+10FFFF.
        if (c == 0xE0 && second < 0xA0) return false;
        if (c == 0xED && second > 0x9F) return false;
        if (c == 0xF0 && second < 0x90) return false;
        if (c == 0xF4 && second > 0x8F) return false;

        i += length;
    }

    return true;
}


// Looks for  charset=XXXX  in the first 4 KB (works for both meta styles).
static std::string find_meta_charset(std::string_view html)
{
    std::string head(html.substr(0, 4096));
    std::transform(head.begin(), head.end(), head.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    size_t pos = 0;
    while ((pos = head.find("charset", pos)) != std::string::npos)
    {
        pos += 7;
        while (pos < head.size() && std::isspace((unsigned char)head[pos])) ++pos;
        if (pos >= head.size() || head[pos] != '=') continue;
        ++pos;
        while (pos < head.size() && std::isspace((unsigned char)head[pos])) ++pos;
        if (pos < head.size() && (head[pos] == '"' || head[pos] == '\'')) ++pos;

        size_t end = pos;
        while (end < head.size() &&
               !std::isspace((unsigned char)head[end]) &&
               std::string_view("\"';>/").find(head[end]) == std::string_view::npos)
            ++end;

        if (end > pos) return head.substr(pos, end - pos);
    }
    return "";
}

// Main encoding detection function.
EncodingResult detect_html_encoding(std::string_view html)
{
    // 1. Check UTF-8 BOM.
    if (html.size() >= 3 &&
        static_cast<unsigned char>(html[0]) == 0xEF &&
        static_cast<unsigned char>(html[1]) == 0xBB &&
        static_cast<unsigned char>(html[2]) == 0xBF)
    {
        return {"UTF-8", EncodingSource::UTF8_BOM};
    }

    // libxml2's htmlReadMemory takes an int size.
    if (html.size() > static_cast<size_t>(
                          std::numeric_limits<int>::max()))
    {
        return {"", EncodingSource::UNKNOWN};
    }

    // 2. Look for a charset declaration in the first bytes.
    std::string meta = find_meta_charset(html);
    if (!meta.empty())
        return {meta, EncodingSource::HTML_META};

    // 3. No meta declaration: check whether the bytes are valid UTF-8.
    if (is_valid_utf8(html))
    {
        return {"UTF-8", EncodingSource::UTF8_VALIDATION};
    }

    // 4. We cannot safely determine the encoding.
    return {"", EncodingSource::UNKNOWN};
}
static const char* const GLUE_TAGS[] = {
    "b", "strong", "i", "em", "u", "mark", "small", "big", "sub", "sup",
    "abbr", "acronym", "cite", "code", "kbd", "samp", "var", "tt", "s",
    "strike", "del", "ins", "font", "bdi", "bdo", "wbr", "q", "dfn",
    "data", "time"
};

static const char* const BLOCK_TAGS[] = {
    "address", "article", "aside", "blockquote", "body", "br", "caption",
    "dd", "details", "div", "dl", "dt", "fieldset", "figcaption", "figure",
    "footer", "form", "h1", "h2", "h3", "h4", "h5", "h6", "head", "header",
    "hr", "html", "li", "main", "nav", "ol", "option", "p", "pre", "section",
    "select", "summary", "table", "tbody", "textarea", "tfoot", "thead",
    "title", "tr", "ul"
};

static bool tag_in_list(const xmlChar* name, const char* const* list, size_t count)
{
    for (size_t i = 0; i < count; ++i)
    {
        if (xmlStrcasecmp(name, BAD_CAST list[i]) == 0)
            return true;
    }
    return false;
}

// 0 = no separator (glue tag), '\n' = block tag, ' ' = every other tag
static char separator_for(const xmlChar* tag)
{
    if (tag_in_list(tag, GLUE_TAGS, sizeof(GLUE_TAGS) / sizeof(GLUE_TAGS[0])))
        return 0;

    if (tag_in_list(tag, BLOCK_TAGS, sizeof(BLOCK_TAGS) / sizeof(BLOCK_TAGS[0])))
        return '\n';

    return ' ';
}

// Adds the separator. Extra spaces and blank lines are fine here:
// tokenize() cleans them (clean_whitespace), so cleaning happens in ONE place.
static void add_separator(std::string& output, char separator)
{
    if (separator != 0)
        output += separator;
}

//fix limitatoin n.1

static bool should_skip(xmlNode* node)
{
    // unwanted tags
    if (xmlStrcasecmp(node->name, BAD_CAST "script") == 0
        || xmlStrcasecmp(node->name, BAD_CAST "style")  == 0
      || xmlStrcasecmp(node->name, BAD_CAST "nav")    == 0
      || xmlStrcasecmp(node->name, BAD_CAST "footer") == 0
      || xmlStrcasecmp(node->name, BAD_CAST "aside")  == 0
       )
        return true;

    // attribute hidden
    if (xmlHasProp(node, BAD_CAST "hidden") != nullptr)
        return true;

    return false;
}

static void append_clean_text(xmlNode* node, std::string& output)
{
    for (xmlNode* current = node;
         current != nullptr;
         current = current->next)
    {
        char separator = 0;
        if (current->type == XML_ELEMENT_NODE)
        {
            // Skip script and style completely
            if (should_skip(current)) // skip script, style, nav, footer, aside and hidden
                continue;

            separator = separator_for(current->name);
            add_separator(output, separator);   // before the tag's content
        }

        // Extract text nodes
        if (current->type == XML_TEXT_NODE ||
            current->type == XML_CDATA_SECTION_NODE)
        {
            if (current->content != nullptr)
            {
                output += reinterpret_cast<const char*>(current->content);

            }
        }

        // Continue recursively into children
        append_clean_text(current->children, output);
        add_separator(output, separator);       // after the tag's content
    }
}

static void collect_text(
    xmlNode* node,
    std::string& body_text,
    std::string& title_text,
    std::string& header1_text,
    std::string& header2_text)
{


    for (xmlNode* current = node;
         current != nullptr;
         current = current->next)
    {
        char separator = 0;
        if (current->type == XML_ELEMENT_NODE)
        {
            // Skip script and style completely
            if (should_skip(current)) // skip script, style, nav, footer, aside and hidden
                continue;

            // before the tag's content
            separator = separator_for(current->name);
            add_separator(body_text, separator);

            // Extract title
            if (xmlStrcasecmp(current->name, BAD_CAST "title") == 0)
            {
                append_clean_text(current->children, title_text);
                add_separator(title_text, ' ');    // keeps two titles apart
            }

            // Extract all H1
            else if (xmlStrcasecmp(current->name, BAD_CAST "h1") == 0)
            {
                append_clean_text(current->children, header1_text);
                add_separator(header1_text, ' ');    // keeps two H1s apart
            }

            // Extract all H2
            else if (xmlStrcasecmp(current->name, BAD_CAST "h2") == 0)
            {
                append_clean_text(current->children, header2_text);
                add_separator(header2_text, ' ');    // keeps two H2s apart
            }
        }

        // Extract body text include the title and H1/H2
        if (current->type == XML_TEXT_NODE ||
            current->type == XML_CDATA_SECTION_NODE)
        {
            if (current->content != nullptr)
            {
                body_text += reinterpret_cast<const char*>(current->content);
            }
        }

        // Recursive traversal
        collect_text(
            current->children,
            body_text,
            title_text,
            header1_text,
            header2_text);

            add_separator(body_text, separator);       // after the tag's content
    }
}

void extract_html_sections(
    const std::string& html,
    std::string& body_text,
    std::string& title_text,
    std::string& header1_text,
    std::string& header2_text)
{
    // Clear outputs first, even if encoding detection fails.
    body_text.clear();
    title_text.clear();
    header1_text.clear();
    header2_text.clear();

    // Detect the input encoding.
    EncodingResult encoding = detect_html_encoding(html);

    // Do not let libxml2 guess when the encoding is unknown.
    if (!encoding.found())
    {
        //std::cerr << "[HTML Parser] Unknown or unsupported encoding. "
                 // << "Skipping page.\n";
        return;
    }

    constexpr int options =
        HTML_PARSE_RECOVER |
        HTML_PARSE_NOERROR |
        HTML_PARSE_NOWARNING |
        HTML_PARSE_NONET;

    // Parse using the detected encoding.
    htmlDocPtr doc = htmlReadMemory(
        html.data(),
        static_cast<int>(html.size()),
        nullptr,
        encoding.name.c_str(),
        options
    );

    if (!doc)
    {
        //std::cerr << "[HTML Parser] Failed to parse HTML using encoding: "
        //          << encoding.name << '\n';
        return;
    }

    xmlNode* root = xmlDocGetRootElement(doc);

    if (root)
    {
        collect_text(
            root,
            body_text,
            title_text,
            header1_text,
            header2_text
        );
    }

    xmlFreeDoc(doc);
}
*/
/*
void extract_html_sections(
    const std::string& html,
    std::string& body_text,
    std::string& title_text,
    std::string& header1_text,
    std::string& header2_text)
{
    // Force UTF-8 when the page doesn't declare a charset. Without it libxml2
    // guesses Latin-1, so English text with  ’ “ ” – é  gets corrupted:
    // "don’t" becomes "donâ€™t" and a search for "don't" finds nothing.
    htmlDocPtr doc = htmlReadMemory(
        html.data(),
        static_cast<int>(html.size()),
        nullptr,
        "UTF-8",
        HTML_PARSE_RECOVER | HTML_PARSE_NOERROR |
        HTML_PARSE_NOWARNING | HTML_PARSE_NONET
    );

    if (!doc) return;
    body_text.clear();
    title_text.clear();
    header1_text.clear();
    header2_text.clear();


    xmlNode* root = xmlDocGetRootElement(doc);

    if (root)
        collect_text(root,
                     body_text,
                     title_text,
                     header1_text,
                     header2_text);
    xmlFreeDoc(doc);
}
*/
//////////   TESTS  (they only PRINT )

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <sstream>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace
{

    struct Case
    {
        std::string name, html;
        bool has_expected;
        ExpectedSections expected;
    };

    std::vector<Case> &cases()
    {
        static std::vector<Case> c;
        return c;
    }

    struct Output
    {
        std::string body, title, h1, h2;
        long long us = 0; // parse time in microseconds (median of 5 runs)
    };

    void init_console()
    {
#ifdef _WIN32
        SetConsoleOutputCP(CP_UTF8); // so Arabic prints correctly on Windows
#endif
    }

    // Runs the parser 5 times and keeps the median time (the first run is often slower).
    Output run_parser(const std::string &html)
    {
        const int RUNS = 5;
        std::vector<long long> times;
        Output r;
        for (int i = 0; i < RUNS; ++i)
        {
            r.body.clear();
            r.title.clear();
            r.h1.clear();
            r.h2.clear();
            auto t0 = std::chrono::steady_clock::now();
            extract_html_sections(html, r.body, r.title, r.h1, r.h2);
            auto t1 = std::chrono::steady_clock::now();
            times.push_back(std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
        }
        std::sort(times.begin(), times.end());
        r.us = times[RUNS / 2];
        return r;
    }

    // Prints the text exactly as it is. [ ] only mark where it starts and ends.
    // The byte count catches things the console hides (like a NUL byte).
    void print_raw(const char *label, const std::string &text)
    {
        std::cout << label << " (" << text.size() << " bytes) = [" << text << "]\n";
    }

    // One section: OUTPUT, and below it EXPECTED (only if given).
    void print_section(const char *name, const std::string &out,
                       const ExpectedSections *exp, const std::string *exp_field)
    {
        std::string l1 = std::string("  ") + name + " OUTPUT  ";
        print_raw(l1.c_str(), out);
        if (exp)
        {
            std::string l2 = std::string("  ") + name + " EXPECTED";
            print_raw(l2.c_str(), *exp_field);
        }
    }

    void print_case(const std::string &name, const std::string &html,
                    const Output &out, const ExpectedSections *exp)
    {
        std::cout << "\n========================================\n"
                  << "CASE: " << name << "\n";
        print_raw("  INPUT ", html);
        print_section("body ", out.body, exp, exp ? &exp->body : nullptr);
        print_section("title", out.title, exp, exp ? &exp->title : nullptr);
        print_section("h1   ", out.h1, exp, exp ? &exp->h1 : nullptr);
        print_section("h2   ", out.h2, exp, exp ? &exp->h2 : nullptr);
        std::cout << "  time  = " << out.us << " us (" << out.us / 1000.0 << " ms)\n";
    }

    // ----------------------------------------------------------------------------
    // Built-in cases
    // ----------------------------------------------------------------------------
    struct Defaults
    {
        Defaults()
        {
            // UTF-8 without a declaration.
            add_html_test("UTF-8 without meta",
                          "<html><body><p>don't stop</p></body></html>",
                          {"don't stop ", "", "", ""});

            // UTF-8 with a BOM.
            add_html_test("UTF-8 BOM",
                          std::string("\xEF\xBB\xBF") +
                              "<html><body><p>Hello</p></body></html>",
                          {"Hello ", "", "", ""});

            // Windows-1252 declaration.
            // The byte E9 represents é in Windows-1252.
            std::string windows1252 =
                "<html><head><meta charset=\"windows-1252\"></head>"
                "<body><p>Caf";
            windows1252 += static_cast<char>(0xE9);
            windows1252 += "</p></body></html>";

            add_html_test("Windows-1252 meta",
                          windows1252,
                          {"Caf\xC3\xA9 ", "", "", ""});

            // Invalid UTF-8 with no declaration: should be rejected.
            std::string invalid_html = "<html><body>";
            invalid_html += static_cast<char>(0xE9);
            invalid_html += "</body></html>";

            add_html_test("Invalid UTF-8 without meta",
                          invalid_html);
            // ===== Normal cases: what the parser should give today =====
            add_html_test("basic page",
                          "<html><head><title>My Title</title></head>"
                          "<body><h1>Main</h1><h2>Sub</h2><p>Hello</p></body></html>",
                          {"My Title Main Sub Hello ", "My Title ", "Main ", "Sub "});

            add_html_test("script/style skipped",
                          "<html><head><title>T</title><style>x{}</style></head>"
                          "<body><script>a()</script><p>Visible</p></body></html>",
                          {"T Visible ", "T ", "", ""});

            add_html_test("many h1 / h2",
                          "<html><body><h1>One</h1><h1>Two</h1><h2>A</h2><h2>B</h2></body></html>",
                          {"One Two A B ", "", "One Two ", "A B "});

            add_html_test("entities",
                          "<html><body><p>Tom &amp; Jerry &#65;</p></body></html>",
                          {"Tom & Jerry A ", "", "", ""});

            add_html_test("malformed html (unclosed tags)",
                          "<p>One<p>Two",
                          {"One Two ", "", "", ""});

            add_html_test("empty input", "", {"", "", "", ""});

            add_html_test("english curly quote, no charset",
                          "<html><body><p>don\xE2\x80\x99t stop</p></body></html>",
                          {"don\xE2\x80\x99t stop ", "", "", ""});

            // NOTE (MSVC): save this file as UTF-8 with BOM, or compile with /utf-8,
            // otherwise the Arabic literal below is mangled before it reaches the parser.
            add_html_test("arabic without charset",
                          "<html><body><h1>مرحبا</h1></body></html>",
                          {"مرحبا ", "", "مرحبا ", ""});

            // No expected value: just look at the output and the time.
            {
                std::string html = "<html><body>";
                for (int i = 0; i < 2000; ++i)
                    html += "<p>Paragraph " + std::to_string(i) + "</p>";
                html += "</body></html>";
                add_html_test("large doc (2000 paragraphs)", html);
            }

            // ===== Unhandled cases: EXPECTED = the CORRECT result we want one day.
            // OUTPUT is what the parser gives now. The numbers match the list at the top.
            add_html_test("[LIMITATION 1] inline tag inside a word: un<b>believ</b>able",
                          "<html><body><p>un<b>believ</b>able</p></body></html>",
                          {"unbelievable ", "", "", ""});

            add_html_test("[LIMITATION 1] inline tag inside h1 gives double spaces",
                          "<html><body><h1>Hello <b>big</b> world</h1></body></html>",
                          {"Hello big world ", "", "Hello big world ", ""});

            add_html_test("[LIMITATION 2] menu/footer text in body",
                          "<html><body><nav>Home About</nav><p>Real content</p><footer>Copyright</footer></body></html>",
                          {"Real content ", "", "", ""});

            {
                std::string html = "<html><body>";
                for (int i = 0; i < 300; ++i)
                    html += "<div>";
                html += "deep text";
                for (int i = 0; i < 300; ++i)
                    html += "</div>";
                html += "</body></html>";
                add_html_test("[LIMITATION 3] 300 nested divs", html,
                              {"deep text ", "", "", ""});
            }

            add_html_test("[LIMITATION 6] NUL byte inside text", std::string("<p>A\0B</p>", 10),
                          {"AB ", "", "", ""});
        }
    } defaults;

} // namespace

// ----------------------------------------------------------------------------
// Functions declared in HTML_Parser.hpp
// ----------------------------------------------------------------------------
void add_html_test(const std::string &name, const std::string &html)
{
    cases().push_back({name, html, false, {}});
}

void add_html_test(const std::string &name, const std::string &html,
                   const ExpectedSections &expected)
{
    cases().push_back({name, html, true, expected});
}

void run_html_tests()
{
    init_console();
    std::cout << "\n=== extract_html_sections: " << cases().size() << " cases ===\n";

    for (const Case &c : cases())
        print_case(c.name, c.html, run_parser(c.html), c.has_expected ? &c.expected : nullptr);

    std::cout << "\n=== end ===\n\n";
}

// Run ANY html string now and print input, outputs and parse time.
void show_html(const std::string &name, const std::string &html)
{
    init_console();
    print_case(name, html, run_parser(html), nullptr);
}

// Same, but the html comes from a file on disk.
bool show_html_file(const std::string &path)
{
    std::ifstream f(path, std::ios::binary); // binary = bytes are not changed
    if (!f)
    {
        std::cout << "Cannot open file: " << path << "\n";
        return false;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    show_html(path, ss.str());
    return true;
}
