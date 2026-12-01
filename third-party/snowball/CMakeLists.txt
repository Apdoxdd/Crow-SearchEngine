cmake_minimum_required(VERSION 3.20)
project(snowball_stemmer LANGUAGES C)

# UTF-8-only build: libstemmer_utf8.c + every stem_UTF_8_*.c algorithm
file(GLOB SNOWBALL_ALGO_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src_c/stem_UTF_8_*.c)

add_library(snowball STATIC
    ${SNOWBALL_ALGO_SOURCES}
    runtime/api.c
    runtime/snowball_runtime.c
    libstemmer/libstemmer_utf8.c
)
add_library(Snowball::libstemmer ALIAS snowball)

target_include_directories(snowball
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include   # libstemmer.h
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/runtime
            ${CMAKE_CURRENT_SOURCE_DIR}/src_c
            ${CMAKE_CURRENT_SOURCE_DIR}/libstemmer
)
set_target_properties(snowball PROPERTIES POSITION_INDEPENDENT_CODE ON)
