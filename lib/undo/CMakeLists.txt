# Undo: a document's history, as steps of the actions that each transaction recorded, which every library that edits
# the document records in, and which undo reverts and redo applies again.
pr_library(undo INCLUDE include
    src/undo.cpp
)
target_link_libraries(pr_undo PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(undo
        tests/test_undo.cpp
        tests/test_undo_c.c
    )
endif()
