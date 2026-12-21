# The examples: applications over the public headers, each a window on the platform's backends, composed in its own
# main(). They link the libraries as a consumer does, by their prax:: names. An example includes its own headers from
# the repository's root, as examples/<name>/<header>. An example's target is named for its directory, which
# `./dev.sh example <name>` builds and runs.

# Adds the example `name` for every platform:
#
#   pr_example(<name> <source>... [FONT_BUNDLES <bundle>...] [FONT_FILES <file>...] [DATA <path>...]
#       [INFO_PLIST <file>] [MULTIPLE_SCENES])
#
# The example's resources (pr/resource.h) are the files of FONT_BUNDLES and the FONT_FILES of PR_FONT_BUNDLE_DIR, each
# font_bundle/<file>, and each DATA path, a file or a directory, under its last part. On the web, the example is a page,
# <name>.html, which packages its resources. On macOS, it is an application bundle, org.prax.<name>, which INFO_PLIST
# describes if it is given. On a UIKit platform, it is an application bundle of the same identifier (pr_uikit_bundle),
# which shows several scenes with MULTIPLE_SCENES.
function(pr_example name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "MULTIPLE_SCENES" "INFO_PLIST" "FONT_BUNDLES;FONT_FILES;DATA")
    add_executable(${name} ${arg_UNPARSED_ARGUMENTS})
    target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR})
    target_link_libraries(${name} PRIVATE pr_warnings)
    if (EMSCRIPTEN)
        set_target_properties(${name} PROPERTIES SUFFIX ".html" PR_WEB_PAGE TRUE)
        # The page sets environment variables from its query, through the runtime's ENV (shell.html).
        target_link_options(${name} PRIVATE "--shell-file=${CMAKE_CURRENT_SOURCE_DIR}/shell.html"
            -sEXPORTED_RUNTIME_METHODS=ENV)
        set_property(TARGET ${name} APPEND PROPERTY LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/shell.html)
    endif()
    if (arg_FONT_BUNDLES)
        pr_font_bundle_resources(${name} ${arg_FONT_BUNDLES})
    endif()
    set(resources)
    foreach (file IN LISTS arg_FONT_FILES)
        list(APPEND resources "${PR_FONT_BUNDLE_DIR}/${file}@font_bundle/${file}")
    endforeach()
    foreach (path IN LISTS arg_DATA)
        get_filename_component(packaged "${path}" NAME)
        list(APPEND resources "${path}@${packaged}")
    endforeach()
    if (resources)
        pr_resources(${name} ${resources})
    endif()
    if (PR_UIKIT AND arg_MULTIPLE_SCENES)
        pr_uikit_bundle(${name} MULTIPLE_SCENES)
    elseif (PR_UIKIT)
        pr_uikit_bundle(${name})
    elseif (APPLE)
        set_target_properties(${name} PROPERTIES MACOSX_BUNDLE TRUE MACOSX_BUNDLE_GUI_IDENTIFIER org.prax.${name})
        if (arg_INFO_PLIST)
            set_target_properties(${name} PROPERTIES MACOSX_BUNDLE_INFO_PLIST ${arg_INFO_PLIST})
        endif()
        pr_sign_bundle(${name})
    endif()
endfunction()

# The draw gallery's scenes: vector artwork drawn with lib/draw alone. They are a library of their own, which the
# gallery and draw_bench link. Their fonts are files of the Complete bundle, which are the library's resources under
# font_bundle.
add_library(draw_gallery_scenes STATIC draw_gallery/scenes.cpp)
target_include_directories(draw_gallery_scenes PUBLIC ${PROJECT_SOURCE_DIR})
set(gallery_fonts)
foreach (file IN ITEMS "NotoSans[wdth,wght].ttf" "NotoSerif[wdth,wght].ttf" "NotoSansJP-VF.otf")
    list(APPEND gallery_fonts "${PR_FONT_BUNDLE_DIR}/${file}@font_bundle/${file}")
endforeach()
pr_resources(draw_gallery_scenes ${gallery_fonts})
target_link_libraries(draw_gallery_scenes PUBLIC prax::draw prax::resource prax::text prax::texture prax::core_cpp
                                          PRIVATE prax::font prax::locale pr_warnings)

# The draw gallery: the scenes animated in a window, rendered on the GPU and mapped to the display.
pr_example(draw_gallery draw_gallery/main.cpp)
target_link_libraries(draw_gallery PRIVATE draw_gallery_scenes prax::gpu_select prax::texture prax::app
                                           prax::draw prax::draw_display prax::draw_select
                                           prax::app_select prax::gpu prax::task prax::text prax::core_cpp)
target_link_libraries(draw_gallery PRIVATE prax::text_select)
target_link_libraries(draw_gallery PRIVATE prax::task_select)
target_link_libraries(draw_gallery PRIVATE prax::app_host prax::command prax::compress_select prax::net_select)
target_link_libraries(draw_gallery PRIVATE prax::file prax::file_select prax::resource_select)

# The video example: videos that lib/media decodes and lib/draw draws, with Studio Kit's controls. The device imports
# each frame without a copy where it can. ./dev.sh fetch videos fetches the example's videos into third_party/videos,
# and encodes them in each format; a video that was not fetched is left out.
pr_example(video
    video/main.cpp
    FONT_BUNDLES Complete
)
pr_resources(video
    ${PROJECT_SOURCE_DIR}/third_party/videos/cat.mp4@video/cat.mp4
    ${PROJECT_SOURCE_DIR}/third_party/videos/sintel.mp4@video/sintel.mp4
    ${PROJECT_SOURCE_DIR}/third_party/videos/formats/sintel-hevc.mp4@video/sintel-hevc.mp4
    ${PROJECT_SOURCE_DIR}/third_party/videos/formats/sintel-hevc10.mp4@video/sintel-hevc10.mp4
    ${PROJECT_SOURCE_DIR}/third_party/videos/formats/sintel-av1.mp4@video/sintel-av1.mp4
    ${PROJECT_SOURCE_DIR}/third_party/videos/formats/sintel-av110.mp4@video/sintel-av110.mp4
    ${PROJECT_SOURCE_DIR}/third_party/videos/formats/sintel-vp9.mp4@video/sintel-vp9.mp4
    ${PROJECT_SOURCE_DIR}/third_party/videos/formats/sintel-vp910.mp4@video/sintel-vp910.mp4
    ${PROJECT_SOURCE_DIR}/third_party/videos/formats/cosmos-hevc.mp4@video/cosmos-hevc.mp4
    ${PROJECT_SOURCE_DIR}/third_party/videos/formats/cosmos-av1.mp4@video/cosmos-av1.mp4
    ${PROJECT_SOURCE_DIR}/third_party/videos/formats/cosmos-vp9.mp4@video/cosmos-vp9.mp4)
target_link_libraries(video PRIVATE prax::gpu_select prax::texture prax::app prax::draw
                                    prax::draw_display prax::draw_select
                                    prax::app_select prax::gpu
                                    prax::media prax::components_kit prax::layout prax::ui prax::font_bundle
                                    prax::font prax::text prax::task prax::core_cpp)
target_link_libraries(video PRIVATE prax::media_select)
target_link_libraries(video PRIVATE prax::text_select)
target_link_libraries(video PRIVATE prax::app_host prax::command prax::compress_select prax::net_select)
target_link_libraries(video PRIVATE prax::task_select)
target_link_libraries(video PRIVATE prax::file prax::file_select prax::resource prax::resource_select)

# The feature drawings: a captioned drawing of each feature of lib/draw's list, and dense workloads that measure its
# renderers. They are a library of their own, which the application and draw_bench link. Their fonts are the files of
# third_party/fonts, which are the library's resources under fonts.
add_library(draw_features_drawings STATIC
    draw_features/drawing.cpp
    draw_features/features.cpp
    draw_features/features_boxes.cpp
    draw_features/features_compose.cpp
    draw_features/features_filters.cpp
    draw_features/features_fonts.cpp
    draw_features/features_paint.cpp
    draw_features/features_shapes.cpp
    draw_features/features_text.cpp
    draw_features/limits.cpp
    draw_features/workloads.cpp
)
target_include_directories(draw_features_drawings PUBLIC ${PROJECT_SOURCE_DIR})
pr_resources(draw_features_drawings ${PROJECT_SOURCE_DIR}/third_party/fonts@fonts)
target_link_libraries(draw_features_drawings PUBLIC prax::compress_select prax::image_select prax::texture prax::app prax::file
                                                    prax::draw prax::font prax::text
                                                    prax::core_cpp
                                             PRIVATE prax::color prax::draw_glyph_svg prax::image prax::path
                                                     pr_warnings)
target_link_libraries(draw_features_drawings PRIVATE prax::font_select)
target_link_libraries(draw_features_drawings PRIVATE prax::compress_builtin)
target_link_libraries(draw_features_drawings PRIVATE prax::resource)

# The feature drawings in a window, rendered on the GPU and mapped to the display, with bitmap and SVG glyphs drawn by
# lib/draw's glyph decoders.
pr_example(draw_features draw_features/main.cpp)
target_link_libraries(draw_features PRIVATE prax::compress_select prax::image_select prax::gpu_select prax::texture
                                            draw_features_drawings prax::app
                                            prax::app_select prax::gpu
                                            prax::draw prax::draw_display prax::draw_select
                                            prax::draw_glyph_bitmap prax::draw_glyph_svg prax::task prax::text
                                            prax::core_cpp)
target_link_libraries(draw_features PRIVATE prax::text_select)
target_link_libraries(draw_features PRIVATE prax::task_select)
target_link_libraries(draw_features PRIVATE prax::app_host prax::command prax::compress_select prax::net_select)
target_link_libraries(draw_features PRIVATE prax::file prax::file_select prax::resource_select)

# The page editor: an HTML page edited through commands, each a step of the page's undo history. Its document and its
# commands are a library of their own, which the editor and its tests link.
add_library(page_editor_model STATIC page_editor/document.cpp page_editor/editor.cpp)
target_include_directories(page_editor_model PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(page_editor_model PUBLIC prax::html prax::dom prax::css prax::undo prax::command prax::app
                                               prax::file prax::json prax::core prax::core_cpp
                                        PRIVATE pr_warnings)
if (PR_DEVELOP)
    pr_module_tests(page_editor_model page_editor/tests/test_page_editor.cpp)
    target_link_libraries(page_editor_model_tests PRIVATE prax::command prax::dom prax::html)
endif()
# The editor's window, over its model, which the application and the tests of what a person does in it build.
add_library(page_editor_view STATIC page_editor/view.cpp)
target_include_directories(page_editor_view PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(page_editor_view PUBLIC page_editor_model prax::components_kit prax::ui prax::ui_cpp prax::layout
                                              prax::geom
                                       PRIVATE prax::css prax::json pr_warnings)
if (PR_DEVELOP)
    pr_module_tests(page_editor_view page_editor/tests/test_page_editor_view.cpp)
    target_link_libraries(page_editor_view_tests PRIVATE kit_fixture prax::command prax::dom prax::html prax::semantic
                                                         prax::ui)
endif()
pr_example(page_editor
    page_editor/main.cpp
    FONT_BUNDLES Complete
)
target_link_libraries(page_editor PRIVATE page_editor_view page_editor_model prax::html prax::dom)
target_link_libraries(page_editor PRIVATE prax::app prax::app_select
                                          prax::draw prax::draw_display prax::draw_select
                                          prax::gpu prax::gpu_select prax::font_bundle prax::components_kit
                                          prax::layout prax::ui prax::semantic prax::text prax::font
                                          prax::core_cpp prax::task)
target_link_libraries(page_editor PRIVATE prax::text_select)
target_link_libraries(page_editor PRIVATE prax::task_select)
target_link_libraries(page_editor PRIVATE prax::app_host prax::command prax::compress_select prax::net_select)
target_link_libraries(page_editor PRIVATE prax::file prax::file_select prax::resource_select)

# The application features: each feature of lib/app in windows of the platform, with a log of their events, to try by
# hand. Its bundle on macOS opens documents and a URL scheme.
pr_example(app_features
    app_features/main.cpp
    app_features/features.cpp
    app_features/pages_application.cpp
    app_features/pages_window.cpp
    app_features/pages_input.cpp
    app_features/pages_data.cpp
    app_features/pages_menus.cpp
    app_features/pages_device.cpp
    FONT_BUNDLES Standard14
    INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/app_features/Info.plist.in
    MULTIPLE_SCENES
)
target_link_libraries(app_features PRIVATE prax::compress_select prax::image_select prax::font_bundle prax::font
                                           prax::app_select prax::gpu prax::gpu_select
                                           prax::draw prax::draw_display prax::draw_select
                                           prax::components_kit prax::layout
                                           prax::draw_glyph_bitmap prax::draw_glyph_svg prax::text prax::texture
                                           prax::ui prax::app prax::color prax::core_cpp)
target_link_libraries(app_features PRIVATE prax::font_select)
target_link_libraries(app_features PRIVATE prax::text_select)
target_link_libraries(app_features PRIVATE prax::app_host prax::command prax::compress_select prax::net_select)
target_link_libraries(app_features PRIVATE prax::task_select)
target_link_libraries(app_features PRIVATE prax::file prax::file_select prax::resource_select)
if (TARGET pr_app_web)
    target_link_libraries(app_features PRIVATE prax::app_web)
endif()

# The internationalization features: each service of lib/locale, lib/intl and lib/date_time for a locale that the user
# names, built with lib/ui's elements.
pr_example(intl_features
    intl_features/main.cpp
    intl_features/features.cpp
    intl_features/pages_dates.cpp
    intl_features/pages_locale.cpp
    intl_features/pages_numbers.cpp
    intl_features/pages_region.cpp
    intl_features/pages_text.cpp
    FONT_BUNDLES Complete
)
target_link_libraries(intl_features PRIVATE prax::app prax::app_select prax::date_time
                                            prax::gpu
                                            prax::draw prax::draw_display prax::draw_select
                                            prax::gpu_select prax::font prax::font_bundle prax::layout
                                            prax::components_kit prax::text prax::ui prax::ui_cpp prax::intl prax::locale
                                            prax::date_time prax::core_cpp prax::task)
target_link_libraries(intl_features PRIVATE prax::text_select)
target_link_libraries(intl_features PRIVATE prax::task_select)
target_link_libraries(intl_features PRIVATE prax::clock)
target_link_libraries(intl_features PRIVATE prax::app_host prax::command prax::compress_select prax::net_select)
target_link_libraries(intl_features PRIVATE prax::file prax::file_select prax::resource_select)

# The UI features: each group of the element's style calls, a sample of each beside the call that styles it, built with
# lib/ui's elements.
pr_example(ui_features
    ui_features/main.cpp
    ui_features/features.cpp
    ui_features/pages_box.cpp
    ui_features/pages_decoration.cpp
    ui_features/pages_effects.cpp
    ui_features/pages_elements.cpp
    ui_features/pages_input.cpp
    ui_features/pages_interactivity.cpp
    ui_features/pages_layout.cpp
    ui_features/pages_motion.cpp
    ui_features/pages_typography.cpp
    FONT_BUNDLES Plex
)
target_link_libraries(ui_features PRIVATE prax::app prax::app_select prax::draw prax::draw_display prax::draw_select
                                          prax::gpu prax::gpu_select prax::font prax::font_bundle prax::layout
                                          prax::components_kit prax::locale prax::text prax::texture prax::ui
                                          prax::ui_cpp prax::core_cpp prax::task prax::clock)
target_link_libraries(ui_features PRIVATE prax::text_select)
target_link_libraries(ui_features PRIVATE prax::task_select)
target_link_libraries(ui_features PRIVATE prax::app_host prax::command prax::compress_select prax::net_select)
target_link_libraries(ui_features PRIVATE prax::file prax::file_select prax::resource_select)

# The Forma features: each of Forma's widgets on a page of its own, and its theme's tokens, in each scheme and density.
pr_example(forma_features
    forma_features/main.cpp
    forma_features/pages.cpp
    FONT_BUNDLES Plex
)
target_link_libraries(forma_features PRIVATE prax::app prax::app_select prax::draw prax::draw_display prax::draw_select
                                             prax::gpu prax::gpu_select prax::font prax::font_bundle prax::layout
                                             prax::forma prax::semantic prax::text prax::ui
                                             prax::ui_cpp prax::core_cpp prax::task prax::date_time prax::clock
                                             prax::texture)
target_link_libraries(forma_features PRIVATE prax::text_select)
target_link_libraries(forma_features PRIVATE prax::task_select)
target_link_libraries(forma_features PRIVATE prax::app_host prax::command prax::compress_select prax::net_select)
target_link_libraries(forma_features PRIVATE prax::file prax::file_select prax::resource_select)

# The Studio Kit gallery: every widget of the kit, live, over a model of its own.
pr_example(studio_gallery
    studio_gallery/main.cpp
    studio_gallery/gallery_state.cpp
    studio_gallery/gallery_parts.cpp
    studio_gallery/gallery_view.cpp
    studio_gallery/section_foundations.cpp
    studio_gallery/section_controls.cpp
    studio_gallery/section_components.cpp
    studio_gallery/section_feedback.cpp
    studio_gallery/section_data.cpp
    FONT_BUNDLES Complete
)
target_link_libraries(studio_gallery PRIVATE prax::app prax::app_select prax::gpu
                                             prax::draw prax::draw_display prax::draw_select
                                             prax::gpu_select prax::font prax::font_bundle prax::text prax::text_edit
                                             prax::components_kit prax::texture
                                             prax::layout prax::ui prax::color prax::core_cpp prax::task)
target_link_libraries(studio_gallery PRIVATE prax::text_select)
target_link_libraries(studio_gallery PRIVATE prax::task_select)
target_link_libraries(studio_gallery PRIVATE prax::app_host prax::command prax::compress_select prax::net_select)
target_link_libraries(studio_gallery PRIVATE prax::file prax::file_select prax::resource_select)

# The perspective example: Kit panels standing in 3D over a background that the application draws with its own
# pipeline, their backdrops reading its pixels through the projection.
pr_example(perspective
    perspective/perspective.cpp
    perspective/perspective_gpu.cpp
    FONT_BUNDLES Complete
    DATA ${CMAKE_CURRENT_SOURCE_DIR}/perspective/picture.png
)
pr_slang(perspective perspective/perspective_gpu.slang VARIABLE kPerspectiveShaders)
target_link_libraries(perspective PRIVATE prax::compress_select prax::image_select prax::gpu_select prax::texture
                                          prax::app prax::components_kit
                                          prax::draw prax::draw_display prax::draw_select
                                          prax::app_select
                                          prax::gpu prax::layout prax::task prax::text prax::font_bundle
                                          prax::image prax::compress prax::core_cpp)
target_link_libraries(perspective PRIVATE prax::text_select)
target_link_libraries(perspective PRIVATE prax::task_select)
target_link_libraries(perspective PRIVATE prax::app_host prax::command prax::compress_select prax::net_select)
target_link_libraries(perspective PRIVATE prax::file prax::file_select prax::resource_select)

# The agent harness example: an agent harness's shape, on the session transcripts of Claude Code. Its conversation and
# its transcripts are a library of their own, which the harness and its tests link.
add_library(agent_harness_conversation STATIC agent_harness/conversation.cpp agent_harness/transcript.cpp)
target_include_directories(agent_harness_conversation PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(agent_harness_conversation PUBLIC prax::date_time prax::file prax::components_kit prax::ui
                                                        prax::json prax::html prax::html_js prax::fetch
                                                        prax::fetch_select prax::net prax::http prax::tls
                                                        prax::storage prax::dom prax::css prax::markdown prax::layout
                                                        prax::text prax::draw prax::app prax::core prax::core_cpp
                                                 PRIVATE pr_warnings)
target_link_libraries(agent_harness_conversation PRIVATE prax::date_time prax::tls_select)
target_link_libraries(agent_harness_conversation PUBLIC prax::clock PRIVATE prax::net_select)
target_link_libraries(agent_harness_conversation PRIVATE prax::http_select)
pr_example(agent_harness
    agent_harness/agent_harness.cpp
    FONT_BUNDLES Complete
)
target_link_libraries(agent_harness PRIVATE agent_harness_conversation prax::app prax::app_select
                                      prax::gpu prax::gpu_select prax::layout prax::components_kit
                                      prax::draw prax::draw_cpu prax::draw_display prax::draw_select
                                      prax::text prax::ui prax::font_bundle prax::image_select
                                      prax::compress_select prax::image prax::compress prax::task)
target_link_libraries(agent_harness PRIVATE prax::date_time prax::text_select)
target_link_libraries(agent_harness PRIVATE prax::task_select)
target_link_libraries(agent_harness PRIVATE prax::app_host prax::command prax::compress_select prax::net_select)
target_link_libraries(agent_harness PRIVATE prax::file prax::file_select prax::resource_select)
if (PR_DEVELOP)
    pr_module_tests(agent_harness_conversation agent_harness/tests/test_conversation.cpp)
    target_link_libraries(agent_harness_conversation_tests PRIVATE kit_fixture prax::text)
    target_link_libraries(agent_harness_conversation_tests PRIVATE prax::file harness_files)
endif()

# The incremental example: Markdown and HTML rendered as they arrive in pieces, beside Kit's controls for the stream.
pr_example(incremental
    incremental/incremental.cpp
    FONT_BUNDLES Complete
)
target_link_libraries(incremental PRIVATE prax::compress_select prax::image_select prax::font_bundle
                                          prax::app prax::app_select prax::gpu prax::gpu_select
                                          prax::draw prax::draw_display prax::draw_select
                                          prax::draw_glyph_bitmap prax::draw_glyph_svg prax::ui
                                          prax::components_kit prax::layout
                                          prax::text prax::html prax::dom prax::css prax::markdown prax::core_cpp
                                          prax::image prax::png prax::texture prax::media prax::audio)
target_link_libraries(incremental PRIVATE prax::media_select prax::audio_select)
target_link_libraries(incremental PRIVATE prax::text_select)
target_link_libraries(incremental PRIVATE prax::task_select)
target_link_libraries(incremental PRIVATE prax::app_host prax::command prax::compress_select prax::net_select)
target_link_libraries(incremental PRIVATE prax::file prax::file_select prax::resource_select)
# The pictures that the example streams, which ./dev.sh fetch incremental fetches into third_party/incremental, the
# movie, which ./dev.sh fetch videos fetches, and the small ones of the repository that stand in for them until then.
pr_resources(incremental
    ${PROJECT_SOURCE_DIR}/third_party/incremental/baseline.jpg@pictures/baseline.jpg
    ${PROJECT_SOURCE_DIR}/third_party/incremental/progressive.jpg@pictures/progressive.jpg
    ${PROJECT_SOURCE_DIR}/third_party/incremental/wave.gif@pictures/wave.gif
    ${PROJECT_SOURCE_DIR}/third_party/videos/cat.mp4@movie/movie.mp4
    ${PROJECT_SOURCE_DIR}/lib/media/tests/data/mp4/progressive.mp4@movie/small/movie.mp4
    ${PROJECT_SOURCE_DIR}/suites/prax/workloads/support/landscape.jpg@pictures/small/progressive.jpg
    ${PROJECT_SOURCE_DIR}/suites/prax/html-04-the-elements-of-html/support/flag-exif-144dpi.jpg@pictures/small/baseline.jpg
    ${PROJECT_SOURCE_DIR}/suites/prax/svg2-03-rendering-model/support/cycle.gif@pictures/small/cycle.gif)

# The word guess game: six guesses at a hidden five-letter word, built with lib/ui's elements (pr/ui_element.h) in the
# system's fonts, or on the web in a font that it packages. Its rules are a library of their own, which the game and
# its tests link.
add_library(word_guess_game STATIC word_guess/word_guess_game.cpp)
target_include_directories(word_guess_game PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(word_guess_game PUBLIC prax::clock prax::core_cpp PRIVATE pr_warnings)
pr_example(word_guess
    word_guess/main.cpp
    word_guess/word_guess_view.cpp
    FONT_FILES "NotoSans[wdth,wght].ttf"
)
target_link_libraries(word_guess PRIVATE word_guess_game prax::app prax::app_select
                                         prax::draw prax::draw_display prax::draw_select
                                         prax::gpu prax::gpu_select prax::layout prax::components_kit prax::text prax::ui
                                         prax::font prax::ui_cpp prax::core_cpp prax::task)
target_link_libraries(word_guess PRIVATE prax::font_select)
target_link_libraries(word_guess PRIVATE prax::text_select)
target_link_libraries(word_guess PRIVATE prax::app_host prax::command prax::compress_select prax::net_select)
target_link_libraries(word_guess PRIVATE prax::task_select)
target_link_libraries(word_guess PRIVATE prax::file prax::file_select prax::resource_select)
if (PR_DEVELOP)
    pr_module_tests(word_guess_game word_guess/tests/test_word_guess_game.cpp)
endif()

# The crossword: clued answers to fill in a grid, built with lib/ui's elements (pr/ui_element.h) with Studio Kit's
# icons, in the system's fonts, or on the web in a font that it packages. Its rules and its puzzles are a library of
# their own, which the game and its tests link.
add_library(crossword_game STATIC crossword/crossword_game.cpp crossword/puzzles.cpp)
target_include_directories(crossword_game PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(crossword_game PUBLIC prax::core_cpp PRIVATE pr_warnings)
pr_example(crossword
    crossword/main.cpp
    crossword/crossword_view.cpp
    FONT_FILES "NotoSans[wdth,wght].ttf"
)
target_link_libraries(crossword PRIVATE crossword_game prax::app prax::app_select prax::gpu
                                        prax::draw prax::draw_display prax::draw_select
                                        prax::gpu_select prax::layout prax::components_kit prax::icons prax::text
                                        prax::ui prax::font prax::ui_cpp prax::core_cpp prax::task)
target_link_libraries(crossword PRIVATE prax::font_select)
target_link_libraries(crossword PRIVATE prax::text_select)
target_link_libraries(crossword PRIVATE prax::app_host prax::command prax::compress_select prax::net_select)
target_link_libraries(crossword PRIVATE prax::task_select)
target_link_libraries(crossword PRIVATE prax::file prax::file_select prax::resource_select)
if (PR_DEVELOP)
    pr_module_tests(crossword_game crossword/tests/test_crossword_game.cpp)
endif()
