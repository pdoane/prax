# lib/font's readers beside FreeType's, without any of the optional libraries that FreeType can use.
set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
set(SKIP_INSTALL_ALL ON CACHE BOOL "" FORCE)
pr_dependency_available(freetype)
compare_third_party(freetype)

compare_program(font_compare font_compare.cpp)
target_link_libraries(font_compare PRIVATE freetype prax::font prax::path prax::core_cpp compare_files)
