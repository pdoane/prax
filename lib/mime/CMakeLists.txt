# MIME: media types, their essences and parameters, mimesniff's type groups, and format detection from a resource's
# first bytes; and messages, with their header fields and transfer encodings, for reading and writing.
pr_library(mime INCLUDE include
    src/mime.cpp
    src/mime_format.cpp
    src/mime_header.cpp
    src/mime_message.cpp
    src/mime_sniff.cpp
    src/mime_text.cpp
    src/mime_transfer.cpp
)
target_link_libraries(pr_mime PUBLIC prax::core prax::charset prax::date_time PRIVATE prax::core_cpp prax::digest
    prax::unicode)

if (PR_DEVELOP)
    pr_module_tests(mime
        tests/test_mime.cpp
        tests/test_mime_c.c
        tests/test_mime_format.cpp
        tests/test_mime_header.cpp
        tests/test_mime_message.cpp
        tests/test_mime_sniff.cpp
        tests/test_mime_transfer.cpp
    )
endif()
