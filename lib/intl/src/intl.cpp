// The available locales, the matching of requested locales to them (ECMA-402 #sec-locale-and-parameter-negotiation),
// and formatted values.

#include "pr/intl.h"
#include "intl/src/intl.h"

#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/locale_id.h"
#include "pr/memory.h"
#include "pr/search.h"
#include "pr/string_ops.h"

#include "intl/src/intl_locale_data.h"

namespace pr_impl {

namespace {

// The names of the part kinds, as formatToParts writes them.
constexpr const char* kPartNames[] = {
    "literal", "integer", "group", "decimal", "fraction", "minusSign", "plusSign", "percentSign", "currency", "unit",
    "compact", "exponentSeparator", "exponentMinusSign", "exponentInteger", "nan", "infinity", "approximatelySign",
    "era", "year", "relatedYear", "month", "weekday", "day", "dayPeriod", "hour", "minute", "second",
    "fractionalSecond", "timeZoneName", "element",
};
static_assert(countOf(kPartNames) == PrIntlPartKind_Count);

constexpr const char* kSourceNames[] = {"shared", "startRange", "endRange"};

constexpr const char* kTimeUnitNames[] = {
    "", "year", "quarter", "month", "week", "day", "hour", "minute", "second", "millisecond", "microsecond", "nanosecond",
};
static_assert(countOf(kTimeUnitNames) == PrIntlTimeUnit_Count);

// Appends `text` as a part of `kind` from `source` and of `unit`, which joins the last part if both are literals of one
// source and unit.
void appendPart(PrIntlFormatted* formatted, PrIntlPartKind kind, PrIntlPartSource source, PrIntlTimeUnit unit,
        PrStringView text) {
    if (text.size == 0)
        return;
    uint32_t start = formatted->text.size;
    prTextBufferAppend(&formatted->text, text);
    if (formatted->partCount > 0 && kind == PrIntlPartKind_Literal) {
        PrIntlPart& last = formatted->parts[formatted->partCount - 1];
        if (last.kind == PrIntlPartKind_Literal && last.source == source && last.unit == unit) {
            last.end = formatted->text.size;
            return;
        }
    }
    if (formatted->partCount == formatted->partCapacity) {
        formatted->partCapacity = formatted->partCapacity == 0 ? 8 : formatted->partCapacity * 2;
        formatted->parts = static_cast<PrIntlPart*>(
            prMemoryRealloc(formatted->parts, formatted->partCapacity * sizeof(PrIntlPart)));
    }
    formatted->parts[formatted->partCount++] = {start, formatted->text.size, kind, source, unit};
}

// Returns the available locale whose tag is `tag`, or kPrIntlLocaleMissing.
PrIntlLocale exact(PrStringView tag) {
    uint32_t at = partitionPoint(0, kIntlAvailableLocaleCount, [&](uint32_t i) {
        return prStringCompare(kIntlAvailableLocales[i].tag, tag) < 0;
    });
    if (at < kIntlAvailableLocaleCount && tag == kIntlAvailableLocales[at].tag)
        return PrIntlLocale(at);
    return kPrIntlLocaleMissing;
}

} // namespace

uint16_t intlDataLocale(PrIntlLocale locale) {
    if (locale == kPrIntlLocaleMissing)
        return kIntlRootLocale;
    PR_ASSERT(locale < kIntlAvailableLocaleCount);
    return kIntlAvailableLocales[locale].data;
}

} // namespace pr_impl

using namespace pr_impl;

uint32_t prIntlLocaleCount(void) {
    return kIntlAvailableLocaleCount;
}

PrStringView prIntlLocaleTag(PrIntlLocale locale) {
    PR_ASSERT(locale < kIntlAvailableLocaleCount);
    return kIntlAvailableLocales[locale].tag;
}

PrIntlLocale prIntlLocaleFromId(PrStringView id) {
    // The available tags have no extensions, so the language identifier is the longest candidate that can match, and
    // the prefixes of the whole identifier that are longer reach it only by dropping its extensions.
    PrStringView candidate = prLocaleIdParts(id).base;
    for (;;) {
        PrIntlLocale locale = exact(candidate);
        if (locale != kPrIntlLocaleMissing)
            return locale;
        size_t at = candidate.size;
        while (at > 0 && candidate.data[at - 1] != '-')
            --at;
        if (at == 0)
            return kPrIntlLocaleMissing;
        size_t end = at - 1;
        if (end >= 2 && candidate.data[end - 2] == '-')
            end -= 2;
        candidate = prStringSlice(candidate, 0, end);
    }
}

PrIntlLocale prIntlDefaultLocale(PrStringView languages) {
    for (size_t start = 0; start < languages.size;) {
        size_t end = start;
        while (end < languages.size && languages.data[end] != ',')
            ++end;
        PrIntlLocale locale = prIntlLocaleFromId(prStringSlice(languages, start, end - start));
        if (locale != kPrIntlLocaleMissing)
            return locale;
        start = end + 1;
    }
    PR_ASSERT(PrStringView(kIntlAvailableLocales[kIntlFallbackLocale].tag) == "en-US");
    return kIntlFallbackLocale;
}

PrIntlLocaleMatch prIntlLocaleLookup(const PrStringView* PR_NULLABLE requested, uint32_t count,
        PrIntlLocale defaultLocale) {
    for (uint32_t i = 0; i < count; ++i) {
        PrIntlLocale locale = prIntlLocaleFromId(requested[i]);
        if (locale != kPrIntlLocaleMissing)
            return {locale, i};
    }
    return {defaultLocale, kPrIntlRequestedNone};
}

uint32_t prIntlLocaleSupported(const PrStringView* PR_NULLABLE requested, uint32_t count, uint32_t* PR_NULLABLE out,
        uint32_t capacity) {
    uint32_t total = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (prIntlLocaleFromId(requested[i]) == kPrIntlLocaleMissing)
            continue;
        if (out != nullptr && total < capacity)
            out[total] = i;
        ++total;
    }
    return total;
}

PrStringView prIntlPartKindName(PrIntlPartKind kind) {
    PR_ASSERT(kind < PrIntlPartKind_Count);
    return kPartNames[kind];
}

PrStringView prIntlPartSourceName(PrIntlPartSource source) {
    PR_ASSERT(source < countOf(kSourceNames));
    return kSourceNames[source];
}

PrStringView prIntlTimeUnitName(PrIntlTimeUnit unit) {
    PR_ASSERT(unit < PrIntlTimeUnit_Count);
    return kTimeUnitNames[unit];
}

void prIntlFormattedAppend(PrIntlFormatted* formatted, PrIntlPartKind kind, PrStringView text) {
    appendPart(formatted, kind, PrIntlPartSource_Shared, PrIntlTimeUnit_None, text);
}

void prIntlFormattedAppendParts(PrIntlFormatted* formatted, const PrIntlFormatted* other, PrIntlPartSource source,
        PrIntlTimeUnit unit) {
    for (uint32_t i = 0; i < other->partCount; ++i) {
        const PrIntlPart& part = other->parts[i];
        appendPart(formatted, part.kind, source, unit != PrIntlTimeUnit_None ? unit : part.unit,
            prIntlFormattedPart(other, i));
    }
}

void prIntlFormattedClear(PrIntlFormatted* formatted) {
    prTextBufferClear(&formatted->text);
    formatted->partCount = 0;
}

void prIntlFormattedReset(PrIntlFormatted* formatted) {
    prTextBufferReset(&formatted->text);
    prMemoryFree(formatted->parts);
    *formatted = {};
}

PrStringView prIntlFormattedPart(const PrIntlFormatted* formatted, uint32_t index) {
    PR_ASSERT(index < formatted->partCount);
    const PrIntlPart& part = formatted->parts[index];
    return PrStringView{formatted->text.data + part.start, part.end - part.start};
}
