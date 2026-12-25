# Fonts: fonts loaded from font files and the data that drawing needs from them, the backends that the build enables
# for hinting glyphs and listing the system's fonts, and their selector.
pr_library(font INCLUDE include
    src/cff.cpp
    src/cff_sfnt.cpp
    src/cff_tables.cpp
    src/colr.cpp
    src/font.cpp
    src/font_glyph_name.cpp
    src/font_hinter.cpp
    src/font_math.cpp
    src/font_set.cpp
    src/font_subset.cpp
    src/font_write.cpp
    src/glyf.cpp
    src/glyph_metrics.cpp
    src/hvgl.cpp
    src/outline.cpp
    src/sfnt.cpp
    src/type1.cpp
    src/woff.cpp
    GENERATED mathml
    src/font_math_unicode.cpp
)
pr_generated(pr_font font src/font_glyph_list.cpp)
target_link_libraries(pr_font PUBLIC prax::path prax::compress prax::file prax::geom prax::locale prax::color PRIVATE
                                     prax::core_cpp)

# FreeType, without any of the optional libraries that it can use, and the backend of font hinters built on it.
if (PR_FONT_FREETYPE)
    set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
    set(SKIP_INSTALL_ALL ON CACHE BOOL "" FORCE)
    pr_dependency_available(freetype)
    pr_third_party_directory(${freetype_SOURCE_DIR})
    set_property(GLOBAL APPEND PROPERTY PR_LIBRARIES freetype)
endif()
pr_backend(font freetype INCLUDE backends/freetype/include SOURCES backends/freetype/src/font_freetype.cpp
    LINK freetype)

# The backends of the system's fonts.
pr_backend(font coretext INCLUDE backends/coretext/include SOURCES backends/coretext/src/font_coretext.cpp
    LINK prax::locale "-framework CoreText" "-framework CoreFoundation")
pr_backend(font directwrite INCLUDE backends/directwrite/include SOURCES
    backends/directwrite/src/font_directwrite.cpp LINK prax::locale dwrite)
pr_backend(font android INCLUDE backends/android/include SOURCES
    backends/android/src/font_android.cpp LINK prax::locale prax::xml)
if (TARGET pr_font_android AND ANDROID)
    # On Android, a refused fonts.xml is written to the log.
    target_link_libraries(pr_font_android PRIVATE log)
endif()

# The font system and hinter selector, which only programs link.
pr_select(font INCLUDE select/include SOURCES select/src/font_select.cpp)

if (PR_DEVELOP)
    pr_module_tests(font
        tests/test_font.cpp
        tests/test_font_c.c
        tests/test_font_formats.cpp
        tests/test_font_math.cpp
        tests/test_font_set.cpp
        tests/test_font_subset.cpp
        tests/test_font_subset_c.c
        tests/test_hvgl.cpp
        tests/test_woff.cpp
    )
    target_link_libraries(font_tests PRIVATE prax::compress_select prax::file prax::font_select prax::image_select prax::path
                                             harness_files test_files)
    target_compile_definitions(font_tests PRIVATE PR_FONTS_DIR="${PR_TEST_FONTS_DIR}")

    pr_module_stress(font tests/stress_font_math.cpp)
    target_link_libraries(font_stress PRIVATE prax::file harness_files)
    target_compile_definitions(font_stress PRIVATE PR_TEST_FONTS_DIR="${PR_TEST_FONTS_DIR}")
    if (TARGET pr_font_freetype)
        target_link_libraries(font_tests PRIVATE prax::font_freetype)
        target_sources(font_tests PRIVATE
            backends/freetype/tests/test_font_freetype.cpp
            backends/freetype/tests/test_font_freetype_c.c
        )
    endif()
    if (TARGET pr_font_coretext)
        target_link_libraries(font_tests PRIVATE prax::font_coretext)
        target_sources(font_tests PRIVATE
            backends/coretext/tests/test_font_coretext.cpp
            backends/coretext/tests/test_font_coretext_c.c
        )
    endif()
    if (TARGET pr_font_directwrite)
        target_link_libraries(font_tests PRIVATE prax::font_directwrite)
        target_sources(font_tests PRIVATE
            backends/directwrite/tests/test_font_directwrite.cpp
            backends/directwrite/tests/test_font_directwrite_c.c
        )
    endif()
    if (TARGET pr_font_android)
        target_link_libraries(font_tests PRIVATE prax::font_android)
        target_sources(font_tests PRIVATE
            backends/android/tests/test_font_android.cpp
            backends/android/tests/test_font_android_c.c
        )
        # The tests copy their fonts.xml and fonts into trees of their own under the build directory.
        target_compile_definitions(font_tests PRIVATE
            PR_FONT_ANDROID_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/backends/android/tests/data"
            PR_FONT_ANDROID_TEST_DIR="${CMAKE_CURRENT_BINARY_DIR}/font_android_tests_files")
    endif()
endif()
