# lib/vterm beside libvterm, on the workloads of Prax's vterm benchmark (tools/bench/vterm_bench), whose harness this
# builds with libvterm (vterm_others.cpp).

# libvterm, built from its sources, as its Makefile builds them.
pr_dependency_available(libvterm)
file(GLOB COMPARE_LIBVTERM_SOURCES CONFIGURE_DEPENDS ${libvterm_SOURCE_DIR}/src/*.c)
add_library(libvterm STATIC ${COMPARE_LIBVTERM_SOURCES})
target_include_directories(libvterm SYSTEM PUBLIC ${libvterm_SOURCE_DIR}/include)
target_include_directories(libvterm PRIVATE ${libvterm_SOURCE_DIR}/src)
set_target_properties(libvterm PROPERTIES C_STANDARD 99)
compare_third_party(libvterm)

set(VTERM_BENCH ${PRAX_ROOT}/tools/bench/vterm_bench)

# Speed: the workloads written to each terminal.
compare_program(vterm_compare
    ${VTERM_BENCH}/vterm_bench.cpp
    ${VTERM_BENCH}/vterm_workloads.cpp
    ${VTERM_BENCH}/prax_engine.cpp
    vterm_others.cpp
    libvterm_engine.cpp
)
target_link_libraries(vterm_compare PRIVATE prax::vterm libvterm)
target_compile_definitions(vterm_compare PRIVATE PR_VTERM_CAPTURES_DIR="${PRAX_ROOT}/lib/vterm/tests/captures")

# Agreement: the adapters of lib/vterm and libvterm hold the same text after the same input.
compare_program(vterm_libvterm_check vterm_libvterm_check.cpp ${VTERM_BENCH}/prax_engine.cpp libvterm_engine.cpp)
target_link_libraries(vterm_libvterm_check PRIVATE prax::vterm prax::core_cpp libvterm)
