# Locales: languages, scripts and regions, the language tags and identifiers that name them, and the preferences of
# their keywords.
pr_library(locale INCLUDE include
    src/locale.cpp
    src/locale_id.cpp
    src/locale_id_parse.cpp
    src/locale_likely.cpp
    src/locale_preferences.cpp
    GENERATED locale
    src/locale_data.cpp
    src/locale_id_data.cpp
)
target_link_libraries(pr_locale PUBLIC prax::core prax::date_time PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(locale
        tests/test_locale.cpp
        tests/test_locale_id.cpp
        tests/test_locale_c.c
    )
endif()
