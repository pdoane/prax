// The names that a locale displays, from its display data (intl_display_data.h).

#include "intl/src/intl_display.h"

#include "intl/src/intl_display_data.h"
#include "intl/src/intl_entry.h"

namespace pr_impl {

PrStringView intlRegionName(uint16_t data, PrRegion region) {
    uint32_t key = uint32_t(IntlDisplayKind_Region) << 16 | region;
    PrStringView name = intlLocaleText(kIntlDisplayTable, data, key);
    return name.size > 0 ? name : PrStringView{};
}

} // namespace pr_impl
