# Internationalization: the locales whose CLDR data the module holds, the matching of requested locales to them, and
# the services that format and compare for a locale. Its binding to lib/js, intl_js, is ECMA-402's Intl.
pr_library(intl INCLUDE include
    src/intl.cpp
    src/intl_calendar.cpp
    src/intl_collation.cpp
    src/intl_collator.cpp
    src/intl_currency.cpp
    src/intl_date_format.cpp
    src/intl_decimal.cpp
    src/intl_display.cpp
    src/intl_display_names.cpp
    src/intl_duration_format.cpp
    src/intl_entry.cpp
    src/intl_list_format.cpp
    src/intl_number.cpp
    src/intl_number_format.cpp
    src/intl_plural.cpp
    src/intl_region.cpp
    src/intl_relative_time_format.cpp
    src/intl_segmenter.cpp
    src/intl_time_zone.cpp
    src/intl_unit.cpp
    src/intl_zone_names.cpp
    # The locale data, which tools/gen/gen_intl.py generates from CLDR for the languages that the build keeps
    # (PR_INTL_LANGUAGES).
    GENERATED intl
    src/intl_calendar_data.cpp
    src/intl_collation_data.cpp
    src/intl_collation_root_data.cpp
    src/intl_currency_data.cpp
    src/intl_date_data.cpp
    src/intl_display_data.cpp
    src/intl_list_data.cpp
    src/intl_locale_data.cpp
    src/intl_number_data.cpp
    src/intl_plural_data.cpp
    src/intl_region_data.cpp
    src/intl_relative_data.cpp
    src/intl_time_zone_data.cpp
    src/intl_unit_data.cpp
    src/intl_zone_data.cpp
)
target_link_libraries(pr_intl PUBLIC prax::core prax::date_time prax::locale PRIVATE prax::core_cpp prax::unicode)

# ECMA-402's Intl in lib/js.
pr_library(intl_js INCLUDE js/include
    js/src/intl_js.cpp
    js/src/intl_js_collator.cpp
    js/src/intl_js_date.cpp
    js/src/intl_js_display.cpp
    js/src/intl_js_duration.cpp
    js/src/intl_js_list.cpp
    js/src/intl_js_number.cpp
    js/src/intl_js_segmenter.cpp
    js/src/intl_js_shared.cpp
)
target_link_libraries(pr_intl_js PUBLIC prax::js PRIVATE prax::core_cpp prax::date_time prax::intl prax::locale
                                 prax::unicode)

if (PR_DEVELOP)
    pr_module_tests(intl
        tests/test_intl.cpp
        tests/test_intl_calendar.cpp
        tests/test_intl_collator.cpp
        tests/test_intl_date_format.cpp
        tests/test_intl_display_names.cpp
        tests/test_intl_duration_format.cpp
        tests/test_intl_list_format.cpp
        tests/test_intl_relative_time_format.cpp
        tests/test_intl_segmenter.cpp
        tests/test_intl_info.cpp
        tests/test_intl_number.cpp
        tests/test_intl_c.c
    )
    target_link_libraries(intl_tests PRIVATE prax::date_time prax::locale)
    pr_module_tests(intl_js
        js/tests/test_intl_js.cpp
    )
    target_link_libraries(intl_js_tests PRIVATE prax::date_time prax::intl prax::js)
endif()
