// The sets of code points that classes hold, as ranges, and what is done with them.

#include "regex/src/regex_range.h"

#include "pr/search.h"
#include "pr/sort.h"
#include "pr/span.h"
#include "pr/unicode.h"
#include "pr/utf8.h"

namespace pr_impl {

uint32_t regexRangesMerge(RegexRange* ranges, uint32_t count) {
    sortItems(Span(ranges, count), [](const RegexRange& a, const RegexRange& b) { return a.low < b.low; });
    uint32_t out = 0;
    for (uint32_t j = 0; j < count; ++j) {
        RegexRange* last = out != 0 ? &ranges[out - 1] : nullptr;
        if (last != nullptr && (last->high == kPrUtf8MaxCodePoint || ranges[j].low <= last->high + 1)) {
            if (ranges[j].high > last->high)
                last->high = ranges[j].high;
            continue;
        }
        ranges[out++] = ranges[j];
    }
    return out;
}

void regexRangesMerge(RawArray<RegexRange>* ranges) {
    ranges->resize(regexRangesMerge(ranges->data, ranges->count));
}

bool regexRangesHold(const RegexRange* PR_NULLABLE ranges, uint32_t count, uint32_t c) {
    uint32_t after = partitionPoint(0, count, [&](uint32_t i) { return ranges[i].low <= c; });
    return after != 0 && c <= ranges[after - 1].high;
}

bool regexRangesHold(const RawArray<RegexRange>& ranges, uint32_t c) {
    return regexRangesHold(ranges.data, ranges.count, c);
}

void regexRangesIntersect(const RawArray<RegexRange>& a, const RawArray<RegexRange>& b, RawArray<RegexRange>* out) {
    uint32_t i = 0;
    uint32_t j = 0;
    while (i < a.count && j < b.count) {
        uint32_t low = a.data[i].low > b.data[j].low ? a.data[i].low : b.data[j].low;
        uint32_t high = a.data[i].high < b.data[j].high ? a.data[i].high : b.data[j].high;
        if (low <= high)
            out->push({low, high});
        if (a.data[i].high < b.data[j].high)
            ++i;
        else
            ++j;
    }
}

void regexRangesSubtract(const RawArray<RegexRange>& a, const RawArray<RegexRange>& b, RawArray<RegexRange>* out) {
    uint32_t j = 0;
    for (uint32_t i = 0; i < a.count; ++i) {
        uint32_t low = a.data[i].low;
        uint32_t high = a.data[i].high;
        while (j < b.count && b.data[j].high < low)
            ++j;
        bool open = true;
        for (uint32_t k = j; open && k < b.count && b.data[k].low <= high; ++k) {
            if (b.data[k].low > low)
                out->push({low, b.data[k].low - 1});
            if (b.data[k].high >= high)
                open = false;
            else
                low = b.data[k].high + 1;
        }
        if (open)
            out->push({low, high});
    }
}

void regexRangesComplement(RawArray<RegexRange>* ranges) {
    RawArray<RegexRange> all{};
    all.push({0, kPrUtf8MaxCodePoint});
    RawArray<RegexRange> out{};
    regexRangesSubtract(all, *ranges, &out);
    all.reset();
    ranges->reset();
    *ranges = out;
}

void regexRangesAddCaseOrbits(RawArray<RegexRange>* ranges) {
    uint32_t count = 0;
    const uint32_t* sources = prUnicodeSimpleFoldSources(&count);
    uint32_t held = ranges->count;
    auto addOrbit = [&](uint32_t c) {
        uint32_t member = c;
        do {
            ranges->push({member, member});
            member = prUnicodeCaseOrbitNext(member);
        } while (member != c);
    };
    // Ranges of fewer code points than fold look at each of their own, and larger ones at each that folds: an orbit of
    // more than one code point holds one that folds, and the one it folds to.
    uint64_t size = 0;
    for (uint32_t i = 0; i < held && size <= count; ++i)
        size += uint64_t(ranges->data[i].high) - ranges->data[i].low + 1;
    if (size <= count) {
        for (uint32_t i = 0; i < held; ++i) {
            for (uint32_t c = ranges->data[i].low; c <= ranges->data[i].high; ++c) {
                if (prUnicodeCaseOrbitNext(c) != c)
                    addOrbit(c);
            }
        }
    } else {
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t source = sources[i];
            uint32_t target = prUnicodeSimpleFold(source);
            if (regexRangesHold(ranges->data, held, source) || regexRangesHold(ranges->data, held, target))
                addOrbit(source);
        }
    }
    regexRangesMerge(ranges);
}

} // namespace pr_impl
