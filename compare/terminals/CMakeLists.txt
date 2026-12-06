# The program that the terminals comparison runs in each terminal application, which writes the workloads of Prax's
# vterm benchmark (tools/bench/vterm_bench) to its tty.
compare_program(terminal_feed terminal_feed.cpp ${PRAX_ROOT}/tools/bench/vterm_bench/vterm_workloads.cpp)
target_compile_definitions(terminal_feed PRIVATE PR_VTERM_CAPTURES_DIR="${PRAX_ROOT}/lib/vterm/tests/captures")
