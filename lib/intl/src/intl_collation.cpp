// The collations of locales, from CLDR's collation data (intl_collation_data.cpp).

#include "pr/intl_collation.h"

#include "intl/src/intl.h"
#include "intl/src/intl_collation_data.h"

using namespace pr_impl;

uint32_t prIntlLocaleCollations(PrIntlLocale locale, PrCollation* PR_NULLABLE out, uint32_t capacity) {
    const IntlLocaleCollations& collations = kIntlLocaleCollations[intlDataLocale(locale)];
    for (uint32_t i = 0; i < collations.count && i < capacity; ++i)
        out[i] = kIntlCollationList[collations.offset + i].collation;
    return collations.count;
}

uint32_t prIntlCollations(PrCollation* PR_NULLABLE out, uint32_t capacity) {
    for (uint32_t i = 0; i < kIntlAvailableCollationCount && i < capacity; ++i)
        out[i] = kIntlAvailableCollations[i];
    return kIntlAvailableCollationCount;
}
