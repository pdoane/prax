# Text shaping: the interface, the backends that the build enables, and their selector.
pr_library(text INCLUDE include
    src/text.cpp
    src/text_backend.cpp
    src/text_break.cpp
    src/text_estimate.cpp
    src/text_font.cpp
    src/text_geometry.cpp
    src/text_grid.cpp
    src/text_hyphen.cpp
    src/text_layout.cpp
    src/text_motion.cpp
    src/text_selection.cpp
    src/text_shaping.cpp
    src/text_transform.cpp
    src/text_itemize.cpp
    src/text_unit.cpp
    # The built-in hyphenation rules, which tools/gen/gen_hyphen.py generates from hyph-utf8 for the languages that the
    # build keeps (PR_TEXT_HYPHEN_LANGUAGES).
    GENERATED hyphen
    src/text_hyphen_data.cpp
)
target_link_libraries(pr_text PUBLIC prax::font prax::geom prax::unicode prax::locale PRIVATE prax::core_cpp)

# Code shared by Prax's shapers: the face and font state that a shaper keeps.
pr_backend_shared(text font_cache SOURCES backends/shared/src/text_shared_font_cache.cpp LINK prax::text)

pr_backend(text kb SHARED font_cache INCLUDE backends/kb/include SOURCES backends/kb/src/text_kb.cpp
    LINK prax::unicode)
if (TARGET pr_text_kb)
    pr_dependency_available(kb)
    target_include_directories(pr_text_kb SYSTEM PRIVATE ${kb_SOURCE_DIR})
endif()

# Prax's own shaper.
pr_backend(text builtin SHARED font_cache INCLUDE backends/builtin/include SOURCES
    backends/builtin/src/aat_face.cpp
    backends/builtin/src/aat_kern.cpp
    backends/builtin/src/aat_morph.cpp
    backends/builtin/src/aat_table.cpp
    backends/builtin/src/ot_arabic.cpp
    backends/builtin/src/ot_face.cpp
    backends/builtin/src/ot_glyphs.cpp
    backends/builtin/src/ot_indic.cpp
    backends/builtin/src/ot_khmer.cpp
    backends/builtin/src/ot_lookup.cpp
    backends/builtin/src/ot_mark.cpp
    backends/builtin/src/ot_myanmar.cpp
    backends/builtin/src/ot_normalize.cpp
    backends/builtin/src/ot_plan.cpp
    backends/builtin/src/ot_position.cpp
    backends/builtin/src/ot_script.cpp
    backends/builtin/src/ot_shape.cpp
    backends/builtin/src/ot_stretch.cpp
    backends/builtin/src/ot_substitute.cpp
    backends/builtin/src/ot_syllable.cpp
    backends/builtin/src/ot_table.cpp
    backends/builtin/src/ot_universal.cpp
    backends/builtin/src/text_builtin.cpp
    LINK prax::font prax::locale prax::unicode)
if (TARGET pr_text_builtin)
    pr_generated(pr_text_builtin shaping backends/builtin/src/ot_syllable_data.cpp)
endif()

# HarfBuzz, built as its single-source amalgamation, and the backend built on it.
if (PR_TEXT_HARFBUZZ)
    pr_dependency_available(harfbuzz)
    add_library(pr_harfbuzz STATIC ${harfbuzz_SOURCE_DIR}/src/harfbuzz.cc)
    add_library(prax::harfbuzz ALIAS pr_harfbuzz)
    set_target_properties(pr_harfbuzz PROPERTIES EXPORT_NAME harfbuzz)
    target_include_directories(pr_harfbuzz SYSTEM PUBLIC $<BUILD_INTERFACE:${harfbuzz_SOURCE_DIR}/src>)
    target_compile_options(pr_harfbuzz PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-fno-exceptions -fno-rtti>)
    pr_third_party(pr_harfbuzz)
    set_property(GLOBAL APPEND PROPERTY PR_LIBRARIES pr_harfbuzz)

endif()
pr_backend(text harfbuzz SHARED font_cache INCLUDE backends/harfbuzz/include SOURCES
    backends/harfbuzz/src/text_harfbuzz.cpp LINK prax::harfbuzz)

pr_backend(text coretext SHARED font_cache INCLUDE backends/coretext/include SOURCES
    backends/coretext/src/text_coretext.cpp
    LINK prax::unicode "-framework CoreText" "-framework CoreFoundation" "-framework CoreGraphics")

# The shaper selector, which only programs link.
pr_select(text INCLUDE select/include SOURCES select/src/text_select.cpp)

if (PR_DEVELOP)
    pr_module_tests(text
        tests/test_text.cpp
        tests/test_text_break.cpp
        tests/test_text_c.c
        tests/test_text_estimate.cpp
        tests/test_text_geometry.cpp
        tests/test_text_grid.cpp
        tests/test_text_hyphen.cpp
        tests/test_text_shaping.cpp
        tests/test_text_transform.cpp
        tests/test_text_unit.cpp
        backends/builtin/tests/test_text_builtin.cpp
        backends/builtin/tests/test_text_builtin_c.c
    )
    target_link_libraries(text_tests PRIVATE prax::font prax::locale prax::text_harfbuzz prax::text_kb prax::text_select
                                             prax::text_builtin)
    target_link_libraries(text_tests PRIVATE prax::font_freetype prax::font_select)
    if (TARGET pr_text_coretext)
        target_link_libraries(text_tests PRIVATE prax::text_coretext)
    endif()
    target_compile_definitions(text_tests PRIVATE PR_FONTS_DIR="${PR_TEST_FONTS_DIR}")
    target_link_libraries(text_tests PRIVATE harness_files test_files)
    pr_module_stress(text backends/builtin/tests/stress_text_builtin.cpp)
    target_link_libraries(text_stress PRIVATE prax::font prax::text_builtin prax::text_harfbuzz harness_files test_files)
    target_compile_definitions(text_stress PRIVATE PR_FONTS_DIR="${PROJECT_SOURCE_DIR}/third_party/fonts"
                                                    PR_TEST_FONTS_DIR="${PR_TEST_FONTS_DIR}")
    # The compiled rules that the hyphenation tests read, which tools/gen/gen_hyphen.py generates.
    pr_generated(text_tests hyphen tests/text_hyphen_fixtures.cpp)
    # The harness of the harfbuzz suite, which tools/suite/harfbuzz.py drives.
    pr_harness(text_shape_suite prax::text tests/text_shape_suite.cpp)
    target_link_libraries(text_shape_suite PRIVATE prax::file prax::font prax::unicode prax::text_select harness_files test_files)
    # The harness of the hyphen suite, which tools/suite/hyphen.py drives.
    pr_harness(text_hyphen_suite prax::text tests/text_hyphen_suite.cpp)
    pr_generated(text_hyphen_suite hyphen tests/text_hyphen_fixtures.cpp)
    target_link_libraries(text_hyphen_suite PRIVATE prax::core_cpp)
endif()
