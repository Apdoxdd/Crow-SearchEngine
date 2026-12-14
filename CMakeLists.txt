cmake_minimum_required(VERSION 3.25)
project(crow LANGUAGES C CXX)

find_package(Threads REQUIRED)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
option(BUILD_TESTS "Build project tests" ON)

include_directories(${CMAKE_SOURCE_DIR}/src/ranker)

if(MSVC)
  add_compile_options(/utf-8)
  add_compile_definitions($<$<COMPILE_LANGUAGE:CXX>:NOMINMAX>
                          $<$<COMPILE_LANGUAGE:CXX>:WIN32_LEAN_AND_MEAN>)
endif()

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

# libcurl
set(BUILD_CURL_EXE OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(CURL_USE_OPENSSL ON CACHE BOOL "" FORCE)
set(USE_LIBIDN2 OFF CACHE BOOL "" FORCE)
set(CURL_USE_LIBPSL OFF CACHE BOOL "" FORCE)
set(CURL_DISABLE_LDAP ON CACHE BOOL "" FORCE)
set(CURL_DISABLE_LDAPS ON CACHE BOOL "" FORCE)
if(APPLE)
    set(USE_APPLE_IDN ON CACHE BOOL "" FORCE)
endif()

add_subdirectory(third-party/curl EXCLUDE_FROM_ALL)

# libxml2
set(LIBXML2_WITH_PYTHON OFF CACHE BOOL "" FORCE)
if(MSVC)
    set(LIBXML2_WITH_ICONV OFF CACHE BOOL "" FORCE)
else()
    set(LIBXML2_WITH_ICONV ON CACHE BOOL "" FORCE)
endif()
set(LIBXML2_WITH_LZMA OFF CACHE BOOL "" FORCE)
set(LIBXML2_WITH_ZLIB OFF CACHE BOOL "" FORCE)
set(LIBXML2_WITH_TESTS OFF CACHE BOOL "" FORCE)
set(LIBXML2_WITH_PROGRAMS OFF CACHE BOOL "" FORCE)
add_subdirectory(third-party/libxml2 EXCLUDE_FROM_ALL)

# sqlitecpp
set(SQLITECPP_RUN_CPPLINT OFF CACHE BOOL "" FORCE)
set(SQLITECPP_RUN_CPPCHECK OFF CACHE BOOL "" FORCE)
set(SQLITECPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SQLITECPP_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SQLITE_ENABLE_DBSTAT_VTAB ON CACHE BOOL "" FORCE)
add_subdirectory(third-party/sqlite-cpp EXCLUDE_FROM_ALL)

# snowball (stemmer)
add_subdirectory(third-party/snowball EXCLUDE_FROM_ALL)

# zlib
set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)   # for newer zlibl
add_subdirectory(third-party/zlib EXCLUDE_FROM_ALL)
target_include_directories(zlibstatic INTERFACE
    ${CMAKE_SOURCE_DIR}/third-party/zlib
    ${CMAKE_BINARY_DIR}/third-party/zlib
)
add_library(ZLIB::ZLIB ALIAS zlibstatic)

# webview: the GUI window (always built)
set(WEBVIEW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(WEBVIEW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(WEBVIEW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
set(WEBVIEW_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
set(WEBVIEW_BUILD_STATIC_LIBRARY OFF CACHE BOOL "" FORCE)
add_subdirectory(third-party/webview)


# nlohmann-json                            <- add from here
set(JSON_BuildTests OFF CACHE INTERNAL "")
set(JSON_Install OFF CACHE INTERNAL "")
add_subdirectory(third-party/nlohmann-json EXCLUDE_FROM_ALL)




configure_file(
    ${CMAKE_SOURCE_DIR}/db/schema.sql 
    ${CMAKE_BINARY_DIR}/db/schema.sql 
    COPYONLY 
)


add_executable(crow
    src/main.cpp
    src/engine/engine.cpp
    db/database.cpp

    src/crawler/crawler.cpp
    src/crawler/crawler_worker.cpp

    src/indexer/indexer.cpp
    src/indexer/Normalizer.cpp
    src/indexer/HTML_Parser.cpp
    src/indexer/tokenizer.cpp
    src/indexer/stemmer.cpp

    src/ranker/ranker.cpp
    src/ranker/pageranker.cpp
    app/webview/webview_app.cpp

    app/webview/bindings.cpp
)

target_compile_definitions(crow PRIVATE
    CROW_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    CROW_BUILD_DIR="${CMAKE_BINARY_DIR}"
)

target_link_libraries(crow PRIVATE
    CURL::libcurl
    LibXml2::LibXml2
    SQLiteCpp
    Snowball::libstemmer
    ZLIB::ZLIB
    Threads::Threads
    webview::core
    nlohmann_json::nlohmann_json
)

target_include_directories(crow PRIVATE
    ${CMAKE_SOURCE_DIR}/src/indexer
    ${CMAKE_SOURCE_DIR}/src/crawler
    ${CMAKE_SOURCE_DIR}/src/ranker
    ${CMAKE_SOURCE_DIR}/db
    ${CMAKE_SOURCE_DIR}/src/engine
    ${CMAKE_SOURCE_DIR}/app/webview
)

# ============================================================
# TESTING
# ============================================================

if(BUILD_TESTS)

    enable_testing()
    
    # --------------------------------------------------------
    # Database - size report
    # --------------------------------------------------------

    add_executable(db_size_test
        tests/db/db_size_test.cpp
    )

    target_link_libraries(db_size_test PRIVATE
        SQLiteCpp
    )

    # --------------------------------------------------------
    # Database - Crawler Tests
    # --------------------------------------------------------

    add_executable(db_crawler_tests
        tests/db/db_crawler_tests.cpp
        db/database.cpp
    )

    target_link_libraries(db_crawler_tests PRIVATE
        SQLiteCpp
    )

    target_include_directories(db_crawler_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/db
    )

    add_test(
        NAME db_crawler_tests
        COMMAND db_crawler_tests
    )

    set_tests_properties(db_crawler_tests PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    )

    # --------------------------------------------------------
    # Indexer Tests
    # --------------------------------------------------------


    #real_pages_test
    add_executable(real_pages_test
        tests/indexer/real_pages_test.cpp
        src/indexer/HTML_Parser.cpp
        src/indexer/tokenizer.cpp
        src/indexer/stemmer.cpp
        src/indexer/Normalizer.cpp
        src/indexer/indexer.cpp
        db/database.cpp
    )

    target_link_libraries(real_pages_test PRIVATE
        LibXml2::LibXml2
        Snowball::libstemmer
        ZLIB::ZLIB
        SQLiteCpp
    )

    target_include_directories(real_pages_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src/indexer
        ${CMAKE_SOURCE_DIR}/db
    )
   
    #html_parser_test
    add_executable(html_parser_test
    tests/indexer/main_HTML_Parser_test.cpp
    src/indexer/HTML_Parser.cpp
    )

    target_link_libraries(html_parser_test PRIVATE
    LibXml2::LibXml2    
    )
 
    target_include_directories(html_parser_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/indexer
    )

    add_test(
    NAME html_parser_test
    COMMAND html_parser_test
    )

    set_tests_properties(html_parser_test PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    )

    #tokenizer_test
    add_executable(tokenizer_test
    tests/indexer/main_tokenizer_test.cpp
    src/indexer/tokenizer.cpp
    )

    target_link_libraries(tokenizer_test PRIVATE
    LibXml2::LibXml2    
    )
 
    target_include_directories(tokenizer_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/indexer
    )

    add_test(
    NAME tokenizer_test
    COMMAND tokenizer_test
    )

    set_tests_properties(tokenizer_test PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    )

    #pipeline_to_tokenize_test
    add_executable(pipeline_to_tokenize_test
    tests/indexer/pipeline_to_tokenize_test.cpp
    src/indexer/tokenizer.cpp
    src/indexer/HTML_Parser.cpp
    src/indexer/stemmer.cpp
    )

    target_link_libraries(pipeline_to_tokenize_test PRIVATE
    LibXml2::LibXml2
    Snowball::libstemmer
    ZLIB::ZLIB    
    
    )
 
    target_include_directories(pipeline_to_tokenize_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src/indexer
    )

    add_test(
    NAME pipeline_to_tokenize_test
    COMMAND pipeline_to_tokenize_test
    )

    #indexer_integration_test 
    add_executable(indexer_integration_test 
    tests/indexer/indexer_integration_test.cpp
    src/indexer/tokenizer.cpp
    src/indexer/HTML_Parser.cpp
    src/indexer/stemmer.cpp
    src/indexer/Normalizer.cpp
    src/indexer/indexer.cpp
    db/database.cpp
    )

    target_link_libraries(indexer_integration_test  PRIVATE
    LibXml2::LibXml2
    Snowball::libstemmer
    ZLIB::ZLIB
    SQLiteCpp    
    
    )
 
    target_include_directories(indexer_integration_test  PRIVATE
    ${CMAKE_SOURCE_DIR}/src/indexer
    ${CMAKE_SOURCE_DIR}/db
    )

    add_test(
    NAME indexer_integration_test 
    COMMAND indexer_integration_test
    )

    set_tests_properties(indexer_integration_test PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    )


    add_executable(db_indexer_tests
        tests/db/db_indexer_tests.cpp
        db/database.cpp
    )

    target_link_libraries(db_indexer_tests PRIVATE
        SQLiteCpp
    )

    target_include_directories(db_indexer_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/db
    )

    add_test(
        NAME db_indexer_tests
        COMMAND db_indexer_tests
    )

    set_tests_properties(db_indexer_tests PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    )

    add_executable(crawler_tests
    tests/crawler/crawler_tests.cpp
    src/crawler/crawler.cpp
    db/database.cpp
)
target_link_libraries(crawler_tests PRIVATE
    CURL::libcurl LibXml2::LibXml2 SQLiteCpp ZLIB::ZLIB Threads::Threads
)
if(WIN32)
    target_link_libraries(crawler_tests PRIVATE ws2_32)
endif()
target_include_directories(crawler_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src/crawler ${CMAKE_SOURCE_DIR}/db
)
add_test(NAME crawler_tests COMMAND crawler_tests)
set_tests_properties(crawler_tests PROPERTIES WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

    # --------------------------------------------------------
    # Database - PageRank Tests
    # --------------------------------------------------------

    add_executable(db_pageRanker_tests
        tests/db/db_pageRanker_tests.cpp
        db/database.cpp
        src/ranker/pageranker.cpp
    )

    target_link_libraries(db_pageRanker_tests PRIVATE
        SQLiteCpp
        Threads::Threads
    )

    target_include_directories(db_pageRanker_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/db
        ${CMAKE_SOURCE_DIR}/src/ranker
    )

    add_test(
        NAME db_pageRanker_tests
        COMMAND db_pageRanker_tests
    )

    set_tests_properties(db_pageRanker_tests PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    )

endif()


#add_executable(test_name
#    path/to/test.cpp
#    path/to/implementation.cpp
#)

#target_link_libraries(test_name PRIVATE
#    required_libraries
#)

#target_include_directories(test_name PRIVATE
#    required_include_directories
#)

#add_test(
#NAME test_name
#COMMAND test_name
#)

#set_tests_properties(test_name PROPERTIES
#    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
#)
