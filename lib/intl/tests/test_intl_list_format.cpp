#include "pr/alloc.h"
#include "pr/intl_list_format.h"
#include "pr/memory.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "intl/tests/intl_test.h"

#include "tools/harness/test.h"

namespace pr_impl {
namespace {

// Returns `items` formatted in `locale`, and its parts' kinds after it.
template <typename... Items>
String list(const char* locale, PrIntlListType type, PrIntlListStyle style, Items... items) {
    PrIntlListFormatOptions options = {.type = type, .style = style};
    PrIntlListFormat* lists = prIntlListFormatCreate(prIntlLocaleFromId(locale), &options);
    const PrStringView views[] = {PrStringView(items)..., PrStringView{}};
    PrIntlFormatted out = {};
    prIntlListFormatAppend(lists, views, uint32_t(sizeof...(items)), &out);
    String text(prTextBufferView(&out.text));
    text.append("|");
    for (uint32_t i = 0; i < out.partCount; ++i) {
        text.append(i > 0 ? "," : "");
        text.append(prIntlPartKindName(out.parts[i].kind));
    }
    prIntlFormattedReset(&out);
    prIntlListFormatDestroy(lists);
    return text;
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a list joins its items in the locale's patterns of its type and style" * intlNeeds("ar", "ja", "zh")) {
    constexpr const char* kThree = "element,literal,element,literal,element";
    CHECK(list("en", PrIntlListType_Conjunction, PrIntlListStyle_Long, "a", "b", "c") == format("a, b, and c|{}", kThree));
    CHECK(list("en", PrIntlListType_Conjunction, PrIntlListStyle_Short, "a", "b", "c") == format("a, b, & c|{}", kThree));
    CHECK(list("en", PrIntlListType_Conjunction, PrIntlListStyle_Narrow, "a", "b", "c") == format("a, b, c|{}", kThree));
    CHECK(list("en", PrIntlListType_Disjunction, PrIntlListStyle_Long, "a", "b", "c", "d") ==
        "a, b, c, or d|element,literal,element,literal,element,literal,element");
    CHECK(list("en", PrIntlListType_Unit, PrIntlListStyle_Narrow, "3 ft", "7 in") == "3 ft 7 in|element,literal,element");
    CHECK(list("ja", PrIntlListType_Conjunction, PrIntlListStyle_Long, "りんご", "みかん", "ぶどう") == format("りんご、みかん、ぶどう|{}", kThree));
    CHECK(list("zh", PrIntlListType_Disjunction, PrIntlListStyle_Long, "甲", "乙") == "甲或乙|element,literal,element");
    CHECK(list("ar", PrIntlListType_Conjunction, PrIntlListStyle_Long, "أ", "ب", "ج") == format("أ وب وج|{}", kThree));
    CHECK(list("en", PrIntlListType_Conjunction, PrIntlListStyle_Long, "a") == "a|element");
    CHECK(list("en", PrIntlListType_Conjunction, PrIntlListStyle_Long) == "|");
    // An empty item has no part.
    CHECK(list("en", PrIntlListType_Conjunction, PrIntlListStyle_Long, "", "a") == " and a|literal,element");
}

TEST_CASE("a list of many items joins each, in as little stack as a short one") {
    constexpr uint32_t kCount = 200000;
    PrStringView* items = allocZeroedArray<PrStringView>(kCount);
    for (uint32_t i = 0; i < kCount; ++i)
        items[i] = "a";
    PrIntlListFormatOptions options = {.type = PrIntlListType_Conjunction, .style = PrIntlListStyle_Narrow};
    PrIntlListFormat* lists = prIntlListFormatCreate(prIntlLocaleFromId("en"), &options);
    PrIntlFormatted out = {};
    prIntlListFormatAppend(lists, items, kCount, &out);
    CHECK(out.partCount == 2 * kCount - 1);
    CHECK(prStringStartsWith(prTextBufferView(&out.text), "a, a, a"));
    CHECK(prStringEndsWith(prTextBufferView(&out.text), "a, a"));
    prIntlFormattedReset(&out);
    prIntlListFormatDestroy(lists);
    prMemoryFree(items);
}

TEST_CASE("a word that joins the last item takes the form that the item calls for" * intlNeeds("he")) {
    // Spanish "y" is "e" before /i/, and "o" is "u" before /o/, 8 and 11.
    CHECK(list("es", PrIntlListType_Conjunction, PrIntlListStyle_Long, "agua", "hielo", "iglesia") ==
        "agua, hielo e iglesia|element,literal,element,literal,element");
    CHECK(list("es", PrIntlListType_Conjunction, PrIntlListStyle_Long, "a", "hijo") == "a e hijo|element,literal,element");
    CHECK(list("es", PrIntlListType_Conjunction, PrIntlListStyle_Long, "a", "hiato") == "a y hiato|element,literal,element");
    CHECK(list("es", PrIntlListType_Disjunction, PrIntlListStyle_Long, "siete", "ocho") ==
        "siete u ocho|element,literal,element");
    CHECK(list("es", PrIntlListType_Disjunction, PrIntlListStyle_Long, "a", "11 gatos") ==
        "a u 11 gatos|element,literal,element");
    CHECK(list("es", PrIntlListType_Disjunction, PrIntlListStyle_Long, "a", "110") == "a o 110|element,literal,element");
    // Hebrew "ו" takes a hyphen before a word that is not Hebrew.
    CHECK(list("he", PrIntlListType_Conjunction, PrIntlListStyle_Long, "א", "ב", "abc") ==
        "א, ב ו-abc|element,literal,element,literal,element");
    CHECK(list("he", PrIntlListType_Conjunction, PrIntlListStyle_Long, "א", "שלום") == "א ושלום|element,literal,element");
}
