# Dates and times: the dates of the proleptic Gregorian calendar and the text of their common formats, and the time
# zones of the IANA Time Zone Database, whose names and offsets the build includes.
pr_library(date_time INCLUDE include
    src/date_time.cpp
    src/time_zone.cpp
    src/time_zone_tzif.cpp
    GENERATED time_zone
    src/time_zone_data.cpp
    src/time_zone_tzif_data.cpp
)
target_link_libraries(pr_date_time PUBLIC prax::core PRIVATE prax::core_cpp)

if (PR_DEVELOP)
    pr_module_tests(date_time
        tests/test_date_time.cpp
        tests/test_time_zone.cpp
        tests/test_time_zone_tzif.cpp
        tests/test_date_time_c.c
    )
endif()
