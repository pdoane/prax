# An Android application whose activity is its own.
add_library(embed_android SHARED embed_android.cpp)
target_link_libraries(embed_android PRIVATE embed_view prax::core prax::core_cpp android)
pr_java_sources(embed_android java/org/prax/embed/EmbedActivity.java java/org/prax/embed/PraxView.java)
pr_android_package(embed_android MANIFEST ${CMAKE_CURRENT_SOURCE_DIR}/AndroidManifest.xml.in)
