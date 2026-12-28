// The pages of text: lists of items, display names, segments and collation.

#include "examples/intl_features/pages_text.h"

#include "pr/count_of.h"
#include "pr/intl_collation.h"
#include "pr/raw_array.h"
#include "pr/sort.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "examples/intl_features/theme.h"

namespace intl_features {

namespace {

constexpr PrStringView kListTypes[] = {"Conjunction", "Disjunction", "Unit"};
constexpr PrStringView kListStyles[] = {"Long", "Short", "Narrow"};

// Splits `text` at its commas into `out`, each item without the spaces around it.
void itemsOf(PrStringView text, RawArray<PrStringView>* out) {
    for (PrStringView rest = text; !rest.isEmpty();) {
        PrStringView item = {};
        prStringCutByte(rest, ',', &item, &rest);
        item = prStringTrim(item);
        if (item.size > 0)
            out->push(item);
    }
}

// Appends `items` joined as a list of `type` and `style` in the locale.
void appendList(const Features& f, const RawArray<PrStringView>& items, uint32_t type, uint32_t style, PrIntlFormatted* out) {
    PrIntlListFormatOptions options = {.type = PrIntlListType(type), .style = PrIntlListStyle(style)};
    PrIntlListFormat* lists = prIntlListFormatCreate(f.locale, &options);
    prIntlListFormatAppend(lists, items.data, items.count, out);
    prIntlListFormatDestroy(lists);
}

} // namespace

void pageLists(Features& f, UiBuilder& ui, PrLayoutNode page) {
    UiElement input = section(ui, page, "Items");
    textField(ui, input, "list-items", "Items, separated by commas", f.listItems);
    UiElement choices = row(ui, input);
    segmented(ui, choices, kListTypes, countOf(kListTypes), &f.listType);
    segmented(ui, choices, kListStyles, countOf(kListStyles), &f.listStyle);
    note(ui, input, "Spanish \"y\" is \"e\" before a word of the sound /i/, and \"o\" is \"u\" before /o/, 8 and 11. "
        "Hebrew \"ו\" takes a hyphen before a word that is not Hebrew.");

    RawArray<PrStringView> items = {};
    itemsOf(f.listItems, &items);
    UiElement result = section(ui, page, "Formatted");
    PrIntlFormatted out = {};
    appendList(f, items, f.listType, f.listStyle, &out);
    formatted(ui, result, out, PartColors_ByKind);
    prIntlFormattedReset(&out);

    UiElement every = section(ui, page, "Every type and style");
    for (uint32_t type = 0; type < countOf(kListTypes); ++type) {
        for (uint32_t style = 0; style < countOf(kListStyles); ++style) {
            PrIntlFormatted each = {};
            appendList(f, items, type, style, &each);
            fact(ui, every, format("{} {}", kListTypes[type], kListStyles[style]), prTextBufferView(&each.text));
            prIntlFormattedReset(&each);
        }
    }
    items.reset();
}

void pageDisplayNames(Features& f, UiBuilder& ui, PrLayoutNode page) {
    static const PrStringView kTypes[] = {"Language", "Region", "Script", "Currency", "Calendar", "Date field"};
    static const PrStringView kStyles[] = {"Long", "Short", "Narrow"};
    static const PrStringView kDisplays[] = {"Dialect", "Standard"};
    // Codes of each type, canonical, to name beside the code that the user types.
    static const PrStringView kSamples[][8] = {
        {"en-GB", "en-US", "es-419", "zh-Hans", "zh-Hant-TW", "sr-Latn-RS", "de-CH-1996", "ca-ES-valencia"},
        {"US", "GB", "419", "HK", "JP", "BR", "ZA", "AQ"},
        {"Latn", "Cyrl", "Arab", "Hans", "Hant", "Deva", "Hebr", "Zzzz"},
        {"USD", "EUR", "JPY", "GBP", "INR", "CNY", "BRL", "CHF"},
        {"gregory", "buddhist", "hebrew", "islamic-civil", "japanese", "persian", "chinese", "iso8601"},
        {"era", "year", "quarter", "month", "weekOfYear", "weekday", "dayPeriod", "timeZoneName"},
    };
    UiElement input = section(ui, page, "Code");
    textField(ui, input, "display-code", "Code", f.displayCode);
    segmented(ui, input, kTypes, countOf(kTypes), &f.displayType);
    UiElement choices = row(ui, input);
    segmented(ui, choices, kStyles, countOf(kStyles), &f.displayStyle);
    if (f.displayType == PrIntlDisplayType_Language)
        segmented(ui, choices, kDisplays, countOf(kDisplays), &f.languageDisplay);
    note(ui, input, "The code is as the binding canonicalizes it: a language identifier, an uppercase region or "
        "currency, a titlecase script, a calendar's BCP 47 type, or a field's code.");

    PrIntlDisplayNamesOptions options = {
        .type = PrIntlDisplayType(f.displayType),
        .style = PrIntlDisplayStyle(f.displayStyle),
        .languageDisplay = PrIntlLanguageDisplay(f.languageDisplay),
    };
    PrIntlDisplayNames* names = prIntlDisplayNamesCreate(f.locale, &options);
    UiElement result = section(ui, page, "Name");
    PrTextBuffer name = {};
    bool found = prIntlDisplayNamesAppend(names, f.displayCode, &name);
    ui.div(result).text4xl().medium().text(prTextBufferView(&name));
    if (!found)
        note(ui, result, "The locale lacks a name that the code needs, and writes the code in its place: with the "
            "fallback none, the name is undefined.");
    prTextBufferReset(&name);

    UiElement samples = section(ui, page, "Samples");
    for (PrStringView code : kSamples[f.displayType]) {
        PrTextBuffer sample = {};
        prIntlDisplayNamesAppend(names, code, &sample);
        fact(ui, samples, code, prTextBufferView(&sample));
        prTextBufferReset(&sample);
    }
    prIntlDisplayNamesDestroy(names);
}

void pageSegments(Features& f, UiBuilder& ui, PrLayoutNode page) {
    static const PrStringView kGranularities[] = {"Grapheme", "Word", "Sentence"};
    UiElement input = section(ui, page, "Text");
    textField(ui, input, "segment-text", "Text", f.segmentText);
    segmented(ui, input, kGranularities, countOf(kGranularities), &f.granularity);
    note(ui, input, "Unicode Text Segmentation's boundaries (UAX #29): grapheme clusters, the runs of words, spaces and "
        "punctuation, and sentences.");

    PrIntlSegmenter* segmenter = prIntlSegmenterCreate(f.locale, PrIntlGranularity(f.granularity));
    UiElement result = section(ui, page, "Segments");
    UiElement chips = ui.div(result).flexRow().flexWrap().gap(6);
    PrStringView text = f.segmentText;
    uint32_t count = 0;
    uint32_t words = 0;
    for (size_t at = 0; at < text.size; ++count) {
        size_t end = prIntlSegmenterNext(segmenter, text, at);
        PrStringView segment = prStringSlice(text, at, end - at);
        bool word = f.granularity == PrIntlGranularity_Word && prIntlSegmentIsWordLike(segment);
        words += word ? 1 : 0;
        UiElement cell = ui.div(chips).px(8).py(4).rounded(4).bg(word ? kAccentSoft : kPage);
        ui.span(cell).fontMono().textSm().whitespacePre().textColor(word ? kAccent : kTextDim).text(segment);
        at = end;
    }
    prIntlSegmenterDestroy(segmenter);
    fact(ui, result, "Segments", format("{}", count));
    if (f.granularity == PrIntlGranularity_Word) {
        fact(ui, result, "Word-like", format("{}", words));
        note(ui, result, "A segment is word-like where it holds a letter, of any script, or a digit of a number.");
    }
}

void pageCollation(Features& f, UiBuilder& ui, PrLayoutNode page) {
    static const PrStringView kSensitivities[] = {"Base", "Accent", "Case", "Variant"};
    static const PrStringView kCaseFirsts[] = {"Default", "Upper", "Lower", "Off"};
    // The choices of collation: the locale's standard order, its order of searching, and its other collations.
    PrCollation collations[PrCollation_Count] = {PrCollation_None, PrCollation_Search};
    PrStringView labels[PrCollation_Count] = {"Standard", "Search"};
    uint32_t count = 2 + prIntlLocaleCollations(f.locale, collations + 2, PrCollation_Count - 2);
    for (uint32_t i = 2; i < count; ++i)
        labels[i] = prCollationType(collations[i]);
    if (f.collationChoice >= count)
        f.collationChoice = 0;

    UiElement input = section(ui, page, "Words");
    textField(ui, input, "collation-words", "Words, separated by commas", f.collationWords);
    segmented(ui, input, labels, count, &f.collationChoice);
    UiElement choices = row(ui, input);
    segmented(ui, choices, kSensitivities, countOf(kSensitivities), &f.sensitivity);
    segmented(ui, choices, kCaseFirsts, countOf(kCaseFirsts), &f.caseFirst);
    UiElement checks = row(ui, input);
    check(ui, checks, "Numeric", &f.numericCollation);
    check(ui, checks, "Ignore punctuation", &f.ignorePunctuation);
    note(ui, input, "German sorts ä with a, and its phone book as ae; Swedish sorts it after z. Traditional Spanish "
        "sorts ch and ll as letters. Base ignores accents and case, Accent ignores case, and Case ignores accents.");

    // The sensitivities as ECMA-402 maps them (#sec-collator-comparestrings).
    static const PrIntlCollationStrength kStrengths[] = {
        PrIntlCollationStrength_Primary,
        PrIntlCollationStrength_Secondary,
        PrIntlCollationStrength_Primary,
        PrIntlCollationStrength_Tertiary,
    };
    PrIntlCollatorOptions options = prIntlCollatorOptionsDefault();
    options.collation = collations[f.collationChoice];
    options.strength = kStrengths[f.sensitivity];
    options.caseLevel = f.sensitivity == 2;
    options.caseFirst = PrCaseFirst(f.caseFirst);
    options.numeric = f.numericCollation ? PrCollationNumeric_On : PrCollationNumeric_None;
    if (f.ignorePunctuation)
        options.alternate = PrIntlCollationAlternate_Shifted;
    PrIntlCollator* collator = prIntlCollatorCreate(f.locale, &options);
    RawArray<PrStringView> words = {};
    itemsOf(f.collationWords, &words);
    stableSortItems(words.span(), [&](PrStringView a, PrStringView b) { return prIntlCollatorCompare(collator, a, b) < 0; });

    UiElement result = section(ui, page, "Sorted");
    UiElement chips = ui.div(result).flexRow().flexWrap().gap(6).itemsCenter();
    for (uint32_t i = 0; i < words.count; ++i) {
        if (i > 0)
            ui.span(chips).textSm().textColor(kTextFaint)
                .text(prIntlCollatorCompare(collator, words.data[i - 1], words.data[i]) == 0 ? "=" : "<");
        UiElement cell = ui.div(chips).px(8).py(4).rounded(4).bg(kPage);
        ui.span(cell).textSm().textColor(kText).text(words.data[i]);
    }
    const PrIntlCollatorOptions& resolved = *prIntlCollatorOptions(collator);
    UiElement settings = section(ui, page, "Resolved");
    fact(ui, settings, "Case first", kCaseFirsts[resolved.caseFirst]);
    fact(ui, settings, "Punctuation", resolved.alternate == PrIntlCollationAlternate_Shifted ? "Ignored" : "Weighed");
    fact(ui, settings, "Numeric", resolved.numeric == PrCollationNumeric_On ? "Yes" : "No");
    words.reset();
    prIntlCollatorDestroy(collator);
}

} // namespace intl_features
