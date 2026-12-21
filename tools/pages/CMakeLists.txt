# The checks of the captured pages.

# Changes over a captured page, each checked against a full recomputation (tools/pages/invalidation.py).
add_executable(invalidation invalidation.cpp)
target_link_libraries(invalidation PRIVATE page_host prax::html harness prax::dom prax::css prax::layout
                                           pr_warnings)
target_link_libraries(invalidation PRIVATE prax::text_builtin)
target_link_libraries(invalidation PRIVATE harness_textures)
target_link_libraries(invalidation PRIVATE prax::task_select)
