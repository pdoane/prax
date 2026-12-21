# Terminal: runs a program on a pseudoterminal, and draws its screen in cells of a monospaced font, with input,
# selection and scrollback.
pr_library(terminal INCLUDE include
    src/terminal.cpp
    src/terminal_draw.cpp
    src/terminal_link.cpp
    src/terminal_shell.cpp
)
pr_embed(pr_terminal shell VARIABLE kTerminalShellScripts FILES
    zsh/.zshenv
    zsh/prax.zsh
    bash/prax.bash
    fish/vendor_conf.d/prax-shell-integration.fish
)
target_link_libraries(pr_terminal PUBLIC prax::texture prax::app prax::color prax::file prax::layout prax::process prax::text
                                         prax::clock prax::ui prax::vterm
                                  PRIVATE prax::core_cpp prax::compress prax::draw prax::image prax::url)
# The version that the terminal sets in TERM_PROGRAM_VERSION.
target_compile_definitions(pr_terminal PRIVATE PR_TERMINAL_VERSION="${PROJECT_VERSION}")

# Its tests run programs, so they build where lib/process starts them.
if (PR_DEVELOP AND (PR_PROCESS_POSIX OR PR_PROCESS_WINDOWS))
    pr_module_tests(terminal
        tests/test_terminal.cpp
        tests/test_terminal_c.c
    )
    target_link_libraries(terminal_tests PRIVATE kit_fixture harness_draw prax::app prax::draw prax::layout
                                                 prax::text prax::ui prax::process prax::url prax::vterm prax::components_kit)
    target_link_libraries(terminal_tests PRIVATE prax::font_select)
    target_link_libraries(terminal_tests PRIVATE prax::file harness_files test_files)
    target_link_libraries(terminal_tests PRIVATE prax::process_select)
endif()
