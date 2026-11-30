// Date and time formats as lib/intl resolves them: the pattern that the options choose, and where it joins a date's
// pattern and a time's, the two, which a range's interval reads apart.

#pragma once

#include "pr/intl_date_format.h"
#include "pr/raw_string.h"

#include "intl/src/intl_date_data.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The most interval skeletons that a format holds the indices of.
constexpr uint32_t kIntlDateIntervalSkeletons = 8;

// The interval skeletons of a format's fields: those of the same fields in the same forms, in the data's order, whose
// patterns, by the field that differs between a range's ends, are the format's (UTS #35, "intervalFormats"). Where more
// than kIntlDateIntervalSkeletons match, `count` is kIntlDateSkeletonCount, and the range reads every skeleton.
struct IntlDateIntervals {
    uint8_t skeletons[kIntlDateIntervalSkeletons];
    uint32_t count;
};

// A resolved date and time format.
struct IntlDateTimeFormat {
    PrIntlLocale locale;
    uint16_t data;
    PrRegion region;            // the region of the locale or of its likely subtags, whose golden zones name metazones
    PrIntlDateTimeFormatOptions options;
    PrRawString pattern;

    // Where the pattern joins a date's pattern and a time's, the two and the glue that joins them, whose intervals a
    // range reads apart.
    PrRawString datePattern;
    PrRawString timePattern;
    PrRawString glue;

    // The interval skeletons of the fields of the pattern, and of the time's where the pattern joins a date's, whose
    // interval patterns a range reads.
    IntlDateIntervals intervals;
    IntlDateIntervals timeIntervals;
};

} // namespace pr_impl

// A date and time format's handle.
struct PrIntlDateTimeFormat : pr_impl::IntlDateTimeFormat {};

PR_ASSUME_NONNULL_END
