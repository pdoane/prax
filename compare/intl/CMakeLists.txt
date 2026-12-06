# lib/intl's services beside the platform's ICU: Apple's libicucore, with the headers of its release.

pr_dependency_available(icu)
compare_program(intl_compare intl_compare.cpp)
target_include_directories(intl_compare SYSTEM PRIVATE ${icu_SOURCE_DIR}/source/common ${icu_SOURCE_DIR}/source/i18n)
target_link_libraries(intl_compare PRIVATE prax::intl prax::core_cpp prax::date_time prax::locale
                                           prax::unicode icucore)
