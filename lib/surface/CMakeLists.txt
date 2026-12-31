# Surfaces, and immersive sessions that provide the surfaces of a headset's displays, through the backends that the
# build enables, and their selector.
pr_library(surface INCLUDE include src/surface.cpp)
target_link_libraries(pr_surface PUBLIC prax::clock prax::core prax::geom PRIVATE prax::core_cpp)
if (EMSCRIPTEN)
    pr_js_library(pr_surface src/surface_web.js)
endif()

# The CompositorServices backend: a SwiftUI CompositorLayer's layer renderer, and ARKit's world tracking, on visionOS.
pr_backend(surface compositor_services INCLUDE backends/compositor_services/include SOURCES
    backends/compositor_services/src/surface_compositor_services.mm)
if (TARGET pr_surface_compositor_services)
    set_source_files_properties(backends/compositor_services/src/surface_compositor_services.mm
        PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(pr_surface_compositor_services PUBLIC "-framework CompositorServices" "-framework ARKit"
                                                         "-framework QuartzCore" "-framework Metal")
endif()

# The session selector, which only programs link.
pr_select(surface INCLUDE select/include SOURCES select/src/surface_select.cpp)

if (PR_DEVELOP)
    pr_module_tests(surface
        tests/test_surface.cpp
    )
endif()
