# A Qt application, on macOS, Windows and Linux.
add_executable(embed_qt main.cpp)
target_link_libraries(embed_qt PRIVATE embed_view Qt6::Widgets)
if (APPLE)
    set_target_properties(embed_qt PROPERTIES MACOSX_BUNDLE TRUE MACOSX_BUNDLE_GUI_IDENTIFIER org.prax.embed_qt)
endif()
