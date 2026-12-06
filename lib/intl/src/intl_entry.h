// The tables of texts that each data locale holds, as the dates, the names of time zones and the display names do: a
// locale's run of entries holds what it changes of its parent's (kIntlDataParents).

#pragma once

#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The bits of a text that hold its size in bytes, below its offset in its table's strings.
constexpr uint32_t kIntlTextSizeBits = 9;

// A table: where each data locale's run of entries begins, by data locale, root's last, and where the last run ends;
// each entry's key, by its index in the table's keys, and its text, an empty one being the locale's way of having none,
// which its children inherit; its strings; and the keys of its entries, sorted, at most 1 << 16 of them, with a perfect
// hash over them (tools/gen/perfect_hash.py) that gives a key's index: of the hash perfectHashMix(seed ^ key), the high
// half picks a bucket's displacement and the low half a slot, which holds the index.
struct IntlLocaleTable {
    const uint32_t* runs;
    const uint16_t* entryKeys;  // each entry's key
    const uint32_t* texts;      // each entry's text
    const char* strings;
    const uint32_t* keys;
    const uint16_t* displace;   // each bucket's displacement
    const uint16_t* slots;      // each slot's key, or zero for none
    uint64_t seed;
    uint32_t bucketMask;        // the number of buckets less one, a power of two less one
    uint32_t slotMask;          // the number of slots less one, a power of two less one
};

// Returns the text of `key` that a data locale's run, or its nearest parent's, holds, or the null view if none holds
// it. A text that is none is empty, and not null.
PrStringView intlLocaleText(const IntlLocaleTable& table, uint16_t data, uint32_t key);

// Returns a text of a table's strings, as an entry or the table's own data names it, such as a skeleton of the dates.
PrStringView intlTableText(const IntlLocaleTable& table, uint32_t text);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
