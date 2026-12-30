# An ordinary web page. The program is a module that the page imports, and the page, its script and the font that it
# gives the view are files beside it.
add_executable(embed_web embed_web.cpp)
target_link_libraries(embed_web PRIVATE embed_view)
target_link_options(embed_web PRIVATE -lembind -sMODULARIZE=1 -sEXPORT_ES6=1 -sENVIRONMENT=web)

pr_dependency_available(font_NotoSans)
set(files ${CMAKE_CURRENT_SOURCE_DIR}/index.html ${CMAKE_CURRENT_SOURCE_DIR}/page.js)
add_custom_command(TARGET embed_web POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${files} $<TARGET_FILE_DIR:embed_web>
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${font_notosans_SOURCE_DIR}/NotoSans[wdth,wght].ttf"
        $<TARGET_FILE_DIR:embed_web>/NotoSans.ttf
    VERBATIM)
set_property(TARGET embed_web APPEND PROPERTY LINK_DEPENDS ${files})
