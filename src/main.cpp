
#include "HTML_Parser.hpp"
#include <iostream>
#include <curl/curl.h>
#include <libxml/xmlversion.h>
#include <SQLiteCpp/SQLiteCpp.h>
#include <libxml/HTMLparser.h>
#include <libstemmer.h>
#include <zlib.h>

int main() {
    std::cout << "libcurl:   " << curl_version() << '\n';
    std::cout << "libxml2:   " << LIBXML_DOTTED_VERSION << '\n';
    std::cout << "SQLiteCpp: " << SQLITECPP_VERSION << " (SQLite " << SQLite::getLibVersion() << ")\n";
    sb_stemmer* s = sb_stemmer_new("english", "UTF_8");
std::cout << "snowball: " << (s ? "OK" : "FAILED") << "\n";
sb_stemmer_delete(s);
std::cout << "zlib: " << zlibVersion() << "\n";
    return 0;
}
