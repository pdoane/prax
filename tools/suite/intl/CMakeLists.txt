# The harness of the intl-calendars suite (tools/suite/intl/calendars.py): the dates of lib/intl's calendars, which
# the runner compares with ICU's.
pr_harness(intl_calendars prax::intl intl_calendars.cpp)
target_link_libraries(intl_calendars PRIVATE prax::core_cpp prax::date_time prax::locale)

# The harness of the intl-collation suite (tools/suite/intl/collation.py): CLDR's conformance files of the root
# collation, against lib/intl's collator.
pr_harness(intl_collation prax::intl intl_collation.cpp)
target_link_libraries(intl_collation PRIVATE prax::core_cpp)

# The harness of the intl-tailorings suite (tools/suite/intl/tailorings.py): each collation's words, as ICU sorts them.
pr_harness(intl_tailoring prax::intl intl_tailoring.cpp)
target_link_libraries(intl_tailoring PRIVATE prax::core_cpp prax::locale)
