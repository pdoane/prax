// The pages of locales: the identifier and what it resolves to, and the plural rules of its language.

#include "examples/intl_features/pages_locale.h"

#include "pr/count_of.h"
#include "pr/intl_plural.h"
#include "pr/locale_id.h"
#include "pr/text_buffer.h"

#include "examples/intl_features/theme.h"

namespace intl_features {

namespace {

// The keywords of the -u- extension that services read, with what each chooses.
struct Keyword {
    const char* key;
    const char* name;
};

constexpr Keyword kKeywords[] = {
    {"ca", "Calendar"},
    {"co", "Collation"},
    {"fw", "First day of the week"},
    {"hc", "Hour cycle"},
    {"kf", "Case first"},
    {"kn", "Numeric collation"},
    {"ms", "Measurement system"},
    {"nu", "Numbering system"},
    {"rg", "Region override"},
    {"sd", "Subdivision"},
};

// The numbers whose categories the Plurals page lists, which tell the languages' rules apart.
constexpr const char* kSampleNumbers[] = {
    "0", "1", "2", "3", "4", "5", "7", "11", "12", "21", "22", "100", "101",
    "0.5", "1.0", "1.5", "2.5", "1e6",
};

// Returns options that keep the fraction digits that `text` is written with, up to three, so that the rules read 1.0 as
// it is written rather than as 1.
PrIntlNumberFormatOptions writtenOptions(PrStringView text) {
    PrIntlNumberFormatOptions options = prIntlNumberFormatOptionsDefault();
    uint8_t fraction = 0;
    bool afterPoint = false;
    for (size_t i = 0; i < text.size && text.data[i] != 'e' && text.data[i] != 'E'; ++i) {
        if (afterPoint)
            ++fraction;
        afterPoint = afterPoint || text.data[i] == '.';
    }
    options.digits.minimumFractionDigits = fraction < 3 ? fraction : 3;
    options.digits.maximumFractionDigits = 3;
    return options;
}

// Returns the category of `text` as the locale's rules of `type` select it, read as it is written.
PrStringView categoryOf(const Features& f, PrIntlPluralType type, PrStringView text) {
    PrIntlNumber number = prIntlNumberFromString(text);
    PrIntlNumberFormatOptions options = writtenOptions(text);
    PrIntlPluralRules* rules = prIntlPluralRulesCreate(f.locale, type, &options);
    PrIntlPluralCategory category = prIntlPluralRulesSelect(rules, &number);
    prIntlPluralRulesDestroy(rules);
    prIntlNumberReset(&number);
    return prIntlPluralCategoryName(category);
}

// A row of the Plurals page's lists: its label in a column of its own, in the monospaced family where it is a number,
// and then what the caller adds.
UiElement labeledRow(UiBuilder& ui, PrLayoutNode parent, PrStringView label, bool number) {
    UiElement line = ui.div(parent).flexRow().itemsBaseline().gap(12);
    UiElement cell = ui.div(line).w(190).shrink0().textSm().textColor(kTextDim);
    if (number)
        cell.fontMono();
    cell.text(label);
    return line;
}

} // namespace

void pageLocale(Features& f, UiBuilder& ui, PrLayoutNode page) {
    UiElement identifier = section(ui, page, "Identifier");
    fact(ui, identifier, "As typed", f.typed);
    if (f.canonical.isEmpty()) {
        note(ui, identifier, "The text is not a well-formed Unicode locale identifier (UTS #35), so no service takes it.");
        return;
    }
    fact(ui, identifier, "Canonical", f.canonical);
    PrTextBuffer likely = {};
    prLocaleIdMaximize(f.canonical, &likely);
    fact(ui, identifier, "Likely subtags added", prTextBufferView(&likely));
    prTextBufferReset(&likely);
    prLocaleIdMinimize(f.canonical, &likely);
    fact(ui, identifier, "Likely subtags removed", prTextBufferView(&likely));
    prTextBufferReset(&likely);
    note(ui, identifier, "Canonicalization replaces deprecated and aliased subtags with CLDR's preferred ones, and "
        "orders variants and keywords. Adding likely subtags fills in the script and region that a "
        "language is most often written in, and removing them keeps only what tells it apart.");

    UiElement parts = section(ui, page, "Parts");
    PrLocaleIdParts p = prLocaleIdParts(f.canonical);
    fact(ui, parts, "Language identifier", p.base);
    fact(ui, parts, "Language", p.language);
    fact(ui, parts, "Script", p.script);
    fact(ui, parts, "Region", p.region);
    fact(ui, parts, "Variants", p.variants);
    fact(ui, parts, "-u- extension", p.unicodeExtension);
    for (const Keyword& keyword : kKeywords) {
        PrStringView value = {};
        if (prLocaleIdKeyword(f.canonical, keyword.key, &value))
            fact(ui, parts, keyword.name, value.size > 0 ? value : PrStringView("true"));
    }

    UiElement data = section(ui, page, "Data");
    bool missing = f.locale == kPrIntlLocaleMissing;
    fact(ui, data, "Available locale", missing ? PrStringView("root") : prIntlLocaleTag(f.locale));
    fact(ui, data, "Default locale", prIntlLocaleTag(prIntlDefaultLocale(f.languages)));
    fact(ui, data, "Your languages", f.languages);
    note(ui, data, "The available locale is the longest prefix of the language identifier that CLDR has data for "
        "(ECMA-402's BestAvailableLocale), and root where none is. The default locale is the first of your "
        "languages that has an available locale.");
}

void pagePlurals(Features& f, UiBuilder& ui, PrLayoutNode page) {
    UiElement categories = section(ui, page, "Categories");
    const PrIntlPluralType types[] = {PrIntlPluralType_Cardinal, PrIntlPluralType_Ordinal};
    const char* const typeNames[] = {"Cardinal", "Ordinal"};
    for (uint32_t t = 0; t < countOf(types); ++t) {
        PrIntlPluralCategory list[PrIntlPluralCategory_Count];
        uint32_t count = prIntlPluralCategories(f.locale, types[t], list, PrIntlPluralCategory_Count);
        UiElement line = labeledRow(ui, categories, typeNames[t], false);
        for (uint32_t i = 0; i < count; ++i)
            ui.div(line).fontMono().textSm().medium().text(prIntlPluralCategoryName(list[i]));
    }
    note(ui, categories, "A cardinal category agrees a count with its noun, as 1 file and 2 files. An ordinal "
        "category chooses a suffix, as 1st and 2nd. A language has from one category to all six.");

    UiElement select = section(ui, page, "Select");
    textField(ui, select, "plural-number", "Number", f.pluralNumber);
    fact(ui, select, "Cardinal", categoryOf(f, PrIntlPluralType_Cardinal, f.pluralNumber));
    fact(ui, select, "Ordinal", categoryOf(f, PrIntlPluralType_Ordinal, f.pluralNumber));
    note(ui, select, "The rules read the number as it is written: 1 and 1.0 differ in their fraction digits, which "
        "some languages' rules tell apart.");

    UiElement samples = section(ui, page, "Numbers");
    for (const char* sample : kSampleNumbers) {
        UiElement line = labeledRow(ui, samples, sample, true);
        ui.div(line).w(80).fontMono().textSm().medium().text(categoryOf(f, PrIntlPluralType_Cardinal, sample));
        ui.div(line).fontMono().textSm().textColor(kTextDim).text(categoryOf(f, PrIntlPluralType_Ordinal, sample));
    }
    note(ui, samples, "Each number's cardinal category, then its ordinal category.");
}

} // namespace intl_features
