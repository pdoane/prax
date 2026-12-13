# lib/storage's database beside SQLite's, built from its amalgamation with the compile-time options that SQLite
# recommends for speed, except that a connection may be used from more than one thread, as lib/storage's database may.

pr_dependency_available(sqlite)
add_library(sqlite STATIC ${sqlite_SOURCE_DIR}/sqlite3.c)
target_include_directories(sqlite SYSTEM PUBLIC ${sqlite_SOURCE_DIR})
target_compile_definitions(sqlite PRIVATE
    SQLITE_DQS=0
    SQLITE_THREADSAFE=2
    SQLITE_DEFAULT_MEMSTATUS=0
    SQLITE_LIKE_DOESNT_MATCH_BLOBS
    SQLITE_MAX_EXPR_DEPTH=0
    SQLITE_OMIT_DEPRECATED
    SQLITE_OMIT_SHARED_CACHE
    SQLITE_USE_ALLOCA
)
compare_third_party(sqlite)

compare_program(storage_compare storage_compare.cpp)
target_link_libraries(storage_compare PRIVATE prax::storage prax::file prax::file_select sqlite)
