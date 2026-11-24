# The examples: applications over the public headers, each a window on the platform's backends, composed in its own
# main(). They link the libraries as a consumer does, by their prax:: names. An example includes its own headers from
# the repository's root, as examples/<name>/<header>. An example's target is named for its directory, which
# `./dev.sh example <name>` builds and runs.

# A page reads only the files that it packages, not the host's files as the tests under Node.js do.
if (EMSCRIPTEN)
    get_directory_property(PR_EXAMPLE_LINK_OPTIONS LINK_OPTIONS)
    list(REMOVE_ITEM PR_EXAMPLE_LINK_OPTIONS -sNODERAWFS=1)
    set_directory_properties(PROPERTIES LINK_OPTIONS "${PR_EXAMPLE_LINK_OPTIONS}")
endif()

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
target_link_libraries(draw_gallery_scenes PUBLIC prax::draw prax::text prax::texture prax::core_cpp
                                          PRIVATE prax::font prax::locale pr_warnings)

# The draw gallery: the scenes animated in a window, rendered on the GPU and mapped to the display.
pr_example(draw_gallery draw_gallery/main.cpp)
target_link_libraries(draw_gallery PRIVATE draw_gallery_scenes prax::gpu_select prax::texture prax::app prax::draw
                                           prax::draw_select prax::app_select prax::gpu prax::task prax::text
                                           prax::core_cpp)

# The video example: a video that lib/media decodes and lib/draw draws. The device imports each frame without a copy
# where it can. ./dev.sh fetch videos fetches the example's video into third_party/videos.
pr_example(video
    video/main.cpp
    FONT_FILES "NotoSans[wdth,wght].ttf"
    DATA ${PROJECT_SOURCE_DIR}/third_party/videos/cat.mp4
)
target_link_libraries(video PRIVATE prax::gpu_select prax::texture prax::app prax::draw prax::draw_select
                                    prax::app_select prax::gpu
                                    prax::media
                                    prax::font prax::text prax::task prax::core_cpp)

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
target_link_libraries(draw_features_drawings PUBLIC prax::compress_select prax::image_select prax::texture prax::app
                                                    prax::draw prax::font prax::text
                                                    prax::core_cpp
                                             PRIVATE prax::color prax::compress prax::image prax::path prax::svg
                                                     pr_warnings)

# The feature drawings in a window, rendered on the GPU and mapped to the display, with the glyphs that are pictures
# decoded by lib/svg's decoder.
pr_example(draw_features draw_features/main.cpp)
target_link_libraries(draw_features PRIVATE prax::compress_select prax::image_select prax::gpu_select prax::texture
                                            draw_features_drawings prax::app
                                            prax::draw
                                            prax::draw_select prax::app_select prax::gpu
                                            prax::svg prax::task prax::text prax::core_cpp)

# The editor example: Studio Kit's widgets and a HUD library of its own over an editor's model, composed in one tree.
pr_example(editor
    editor/main.cpp
    editor/editor_state.cpp
    editor/editor_view.cpp
    editor/hud.cpp
    FONT_BUNDLES Complete
)
target_link_libraries(editor PRIVATE prax::compress_select prax::image_select prax::studio_app prax::font_bundle
                                     prax::studio_kit prax::draw
                                     prax::layout prax::ui
                                     prax::ui_cpp prax::text prax::font prax::color prax::core_cpp)

# The application features: each feature of lib/app in Studio's windows, with a log of their events, to try by hand.
# Its bundle on macOS opens documents and a URL scheme.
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
target_link_libraries(app_features PRIVATE prax::compress_select prax::image_select prax::studio_app prax::font_bundle
                                           prax::font
                                           prax::studio_kit prax::layout
                                           prax::ui prax::app prax::color prax::core_cpp)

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
target_link_libraries(studio_gallery PRIVATE prax::compress_select prax::image_select prax::studio_app prax::font_bundle
                                             prax::text_edit
                                             prax::studio_kit prax::texture
                                             prax::layout prax::ui prax::color prax::core_cpp)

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
                                          prax::app prax::studio_kit prax::draw
                                          prax::draw_select
                                          prax::app_select
                                          prax::gpu prax::layout prax::task prax::text prax::font_bundle
                                          prax::image prax::compress prax::core_cpp)

# The agent harness example: an agent harness's shape, on the session transcripts of Claude Code.
pr_example(agent_harness
    agent_harness/agent_harness.cpp
    agent_harness/conversation.cpp
    agent_harness/transcript.cpp
    FONT_BUNDLES Complete
)
target_link_libraries(agent_harness PRIVATE prax::studio_app prax::font_bundle prax::app prax::studio_kit prax::ui prax::json
                                      prax::html prax::html_quickjs prax::svg_quickjs prax::mathml_quickjs
                                      prax::url_quickjs prax::charset_quickjs prax::xhr_quickjs prax::quickjs
                                      prax::fetch prax::net prax::http prax::tls prax::storage prax::dom prax::css
                                      prax::markdown prax::layout prax::text prax::draw prax::image_select
                                      prax::compress_select prax::image prax::compress prax::core prax::core_cpp)

# The incremental example: Markdown and HTML rendered as they arrive in pieces, beside Kit's controls for the stream.
pr_example(incremental
    incremental/incremental.cpp
    FONT_BUNDLES Complete
)
target_link_libraries(incremental PRIVATE prax::compress_select prax::image_select prax::studio_app prax::font_bundle
                                          prax::app
                                          prax::studio_kit prax::draw prax::layout
                                          prax::text prax::html prax::dom prax::css prax::markdown prax::core_cpp
                                          prax::image prax::png prax::texture)
# The pictures that the example streams, which ./dev.sh fetch incremental fetches into third_party/incremental, and the
# small ones of the repository that stand in for them until then.
pr_resources(incremental
    ${PROJECT_SOURCE_DIR}/third_party/incremental/baseline.jpg@incremental/baseline.jpg
    ${PROJECT_SOURCE_DIR}/third_party/incremental/progressive.jpg@incremental/progressive.jpg
    ${PROJECT_SOURCE_DIR}/third_party/incremental/wave.gif@incremental/wave.gif
    ${PROJECT_SOURCE_DIR}/suites/prax/workloads/support/landscape.jpg@incremental/small/progressive.jpg
    ${PROJECT_SOURCE_DIR}/suites/prax/html-04-the-elements-of-html/support/flag-exif-144dpi.jpg@incremental/small/baseline.jpg
    ${PROJECT_SOURCE_DIR}/suites/prax/svg2-03-rendering-model/support/cycle.gif@incremental/small/cycle.gif)

# The word guess game: six guesses at a hidden five-letter word, built with lib/ui's elements (pr/ui_element.h) in the
# system's fonts, or on the web in a font that it packages. Its rules are a library of their own, which the game and
# its tests link.
add_library(word_guess_game STATIC word_guess/word_guess_game.cpp)
target_include_directories(word_guess_game PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(word_guess_game PUBLIC prax::core_cpp PRIVATE pr_warnings)
pr_example(word_guess
    word_guess/main.cpp
    word_guess/word_guess_view.cpp
    FONT_FILES "NotoSans[wdth,wght].ttf"
)
target_link_libraries(word_guess PRIVATE prax::compress_select prax::image_select word_guess_game prax::studio_app
                                         prax::font prax::ui_cpp prax::core_cpp)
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
target_link_libraries(crossword PRIVATE prax::compress_select prax::image_select crossword_game prax::studio_app
                                        prax::studio_icons prax::font
                                        prax::ui_cpp
                                        prax::app prax::core_cpp)
if (PR_DEVELOP)
    pr_module_tests(crossword_game crossword/tests/test_crossword_game.cpp)
endif()
# The render features: a page for each feature of lib/render, as procedural scenes that sweep its parameters, with
# lib/draw's label of each page over the view. The pages are a library of their own, which the example and its tests
# link, with a shader set that lists the library's OpenPBR type beside the example's own material types, its toon
# shading model and its terrain's geometry.
pr_render_shaders(render_features_shaders RenderFeatures
    SOURCES render_features/features_materials.slang render_features/features_terrain.slang
    MATERIAL OpenPbr STRUCT RenderMaterialOpenPbr
    MATERIAL Checker STRUCT FeaturesChecker
    MATERIAL Pulse STRUCT FeaturesPulse
    MATERIAL Toon STRUCT FeaturesToon
    GEOMETRY Terrain STRUCT FeaturesTerrain TRIANGLES)
# The frame renderers' passes compiled with the set, which the example and its tests draw with.
pr_render_forward_shaders(render_features_forward_shaders SET render_features_shaders)
pr_render_visbuffer_shaders(render_features_visbuffer_shaders SET render_features_shaders)
# The deferred renderer's default layout, with the example's toon model stored beside the library's, as an application
# stores a model of its own in a layout of the renderer's.
pr_render_gbuffer_shaders(render_features_gbuffer_shaders SET render_features_shaders
    SOURCES render_features/features_gbuffer.slang STORES Checker Pulse Toon)
# The debug renderer's shading compiled with the set, which the tests trace the rays page with.
pr_render_trace_shaders(render_features_trace_shaders SET render_features_shaders)
# The path tracer's pass compiled with the set, which --pathtrace and the tests draw the pages with.
pr_render_pathtrace_shaders(render_features_pathtrace_shaders SET render_features_shaders)
# A probe volume's trace compiled with the set, which the probes page's volume updates with.
pr_render_probe_shaders(render_features_probe_shaders SET render_features_shaders)
add_library(render_features_pages STATIC render_features/features.cpp render_features/features_terrain.cpp)
target_include_directories(render_features_pages PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(render_features_pages PUBLIC render_features_shaders render_features_probe_shaders prax::mesh
                                                   prax::render prax::core_cpp
                                            PRIVATE prax::color prax::gpu pr_warnings)
pr_example(render_features render_features/main.cpp FONT_FILES "NotoSans[wdth,wght].ttf")
target_link_libraries(render_features PRIVATE prax::camera prax::compress_select prax::image_select prax::gpu_select
                                              render_features_pages render_features_forward_shaders
                                              render_features_visbuffer_shaders render_features_gbuffer_shaders
                                              render_features_pathtrace_shaders prax::render_pathtrace
                                              prax::app prax::draw
                                              prax::draw_select
                                              prax::app_select prax::font
                                              prax::gpu prax::render prax::render_forward prax::render_visbuffer
                                              prax::render_gbuffer prax::task prax::text prax::image
                                              prax::core_cpp)
# Every page, offscreen, alike with slots and with handles and by every frame renderer: on each backend that the system
# has a device for, and on the web in a page, on its WebGPU.
if (PR_DEVELOP)
    add_executable(render_features_tests render_features/test_render_features.cpp)
    target_link_libraries(render_features_tests PRIVATE prax::camera prax::gpu_select render_features_pages
                                                        render_features_forward_shaders render_features_visbuffer_shaders
                                                        render_features_gbuffer_shaders render_gbuffer_wide_shaders
                                                        prax::gpu prax::render prax::render_forward
                                                        prax::render_visbuffer prax::render_gbuffer prax::core_cpp
                                                        render_features_trace_shaders prax::render_trace harness_png
                                                        render_features_pathtrace_shaders prax::render_pathtrace
                                                        test_main pr_warnings)
    if (PR_GPU_VULKAN)
        target_compile_definitions(render_features_tests PRIVATE PR_RENDER_TEST_VULKAN)
    endif()
    pr_add_tests(render_features_tests)
    if (PR_GPU_WEBGPU)
        pr_page_tests(render_features render_features/test_render_features.cpp)
        target_link_libraries(render_features_page_tests PRIVATE prax::camera prax::gpu_select render_features_pages
                                                                render_features_forward_shaders
                                                                render_features_visbuffer_shaders
                                                                render_features_gbuffer_shaders
                                                                render_gbuffer_wide_shaders prax::gpu prax::render
                                                                prax::render_forward prax::render_visbuffer
                                                                prax::render_gbuffer render_features_trace_shaders
                                                                prax::render_trace render_features_pathtrace_shaders
                                                                prax::render_pathtrace)
        target_compile_definitions(render_features_page_tests PRIVATE PR_RENDER_TEST_WEBGPU)
    endif()
endif()

# The model viewer: a browser of glTF files, each loaded by lib/model and drawn by lib/render, with lib/draw's text over
# it.
# A model on screen in one file, in a Studio window: lib/stage, lib/camera, lib/render and lib/model.
pr_example(model_minimal model_minimal/main.cpp)
target_link_libraries(model_minimal PRIVATE prax::camera prax::compress_select prax::image_select prax::model_select
                                            prax::render prax::render_forward prax::stage prax::studio_app
                                            prax::studio_kit prax::texture_select prax::core_cpp)

# The viewer draws with lib/model's shader set, which holds every material type that a model's format draws with.
pr_example(model_viewer
    model_viewer/main.cpp
    model_viewer/viewer_list.cpp
    model_viewer/viewer_overlay.cpp
    model_viewer/viewer_stage.cpp
    FONT_FILES "NotoSans[wdth,wght].ttf"
)
target_link_libraries(model_viewer PRIVATE prax::camera prax::stage prax::compress_select prax::image_select
                                           prax::gpu_select prax::app
                                           prax::color prax::draw prax::draw_select
                                           prax::app_select
                                           prax::font prax::geom
                                           prax::gpu
                                           prax::model prax::model_select prax::model_shaders prax::render
                                           prax::render_forward prax::render_visbuffer prax::render_gbuffer
                                           prax::render_pathtrace prax::task prax::text prax::texture
                                           prax::texture_select prax::image prax::core_cpp)
