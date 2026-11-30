// The tables of texts that each data locale holds.

#include "intl/src/intl_entry.h"

#include "pr/perfect_hash.h"
#include "pr/search.h"

#include "intl/src/intl_locale_data.h"

namespace pr_impl {

PrStringView intlLocaleText(const IntlLocaleTable& table, uint16_t data, uint32_t key) {
    uint64_t hash = perfectHashMix(table.seed ^ key);
    uint32_t rank = table.slots[perfectHashSlot(hash, table.displace, table.bucketMask, table.slotMask)];
    if (table.keys[rank] != key)
        return {};
    for (uint16_t at = data;; at = kIntlDataParents[at]) {
        uint32_t end = table.runs[at + 1];
        uint32_t found = partitionPoint(table.runs[at], end, [&](uint32_t i) { return table.entryKeys[i] < rank; });
        if (found < end && table.entryKeys[found] == rank)
            return intlTableText(table, table.texts[found]);
        if (at == kIntlRootLocale)
            return {};
    }
}

PrStringView intlTableText(const IntlLocaleTable& table, uint32_t text) {
    return PrStringView{table.strings + (text >> kIntlTextSizeBits), text & ((1u << kIntlTextSizeBits) - 1)};
}

} // namespace pr_impl
