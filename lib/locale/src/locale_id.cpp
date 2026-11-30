// Unicode locale identifiers: their syntax (UTS #35, "Unicode Language and Locale Identifiers", in its BCP 47 form, as
// ECMA-402 #sec-isstructurallyvalidlanguagetag takes it), their canonical form (UTS #35, "Canonical Unicode Locale
// Identifiers", and its Annex C, "LocaleId Canonicalization"), and their likely subtags.
//
// An identifier is read into a lowercase copy, and its parts are views into the copy, into the text that changes it, or
// into the alias tables. Writing an identifier gives each part its case.
//
// uts35 - https://www.unicode.org/reports/tr35/

#include "pr/locale_id.h"

#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/raw_array.h"
#include "pr/search.h"
#include "pr/sort.h"
#include "pr/string_ops.h"

#include "locale/src/locale_id_data.h"
#include "locale/src/locale_id_parse.h"
#include "locale/src/locale_likely.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// The alias tables

// Orders a view before a table's string, as the generator sorted them.
int compare(PrStringView a, const char* b) {
    return prStringCompare(a, b);
}

// Returns the replacement of `alias` in a sorted table, or the null view.
template <uint32_t N>
PrStringView findAlias(const LocaleAlias (&table)[N], PrStringView alias) {
    uint32_t at = partitionPoint(0, N, [&](uint32_t i) { return compare(alias, table[i].alias) > 0; });
    return at < N && compare(alias, table[at].alias) == 0 ? table[at].replacement : PrStringView{};
}

// Returns the value that replaces `value` of the keyword `key`, or the null view.
PrStringView findKeywordAlias(PrStringView key, PrStringView value) {
    uint32_t at = partitionPoint(0, kKeywordAliasCount, [&](uint32_t i) {
        int order = compare(key, kKeywordAliases[i].key);
        return order > 0 || (order == 0 && compare(value, kKeywordAliases[i].alias) > 0);
    });
    if (at < kKeywordAliasCount && compare(key, kKeywordAliases[at].key) == 0 &&
            compare(value, kKeywordAliases[at].alias) == 0)
        return kKeywordAliases[at].value;
    return PrStringView{};
}

// The most variants that a language alias rule names.
constexpr uint32_t kMaxRuleVariants = 4;

// A language identifier of an alias table, read from its lowercase text.
struct RuleId {
    PrStringView language;
    PrStringView script;
    PrStringView region;
    PrStringView variants[kMaxRuleVariants];
    uint32_t variantCount;
};

RuleId readRule(const char* text) {
    RuleId rule = {};
    LocaleSubtagReader reader{text, 0};
    PrStringView subtag = {};
    reader.next(&subtag);
    rule.language = subtag;
    while (reader.next(&subtag)) {
        if (rule.variantCount == 0 && rule.region.size == 0 && rule.script.size == 0 && localeIsScriptSubtag(subtag))
            rule.script = subtag;
        else if (rule.variantCount == 0 && rule.region.size == 0 && localeIsRegionSubtag(subtag))
            rule.region = subtag;
        else {
            PR_ASSERT(rule.variantCount < kMaxRuleVariants);
            rule.variants[rule.variantCount++] = subtag;
        }
    }
    return rule;
}

bool hasVariant(const LanguageId& id, PrStringView variant) {
    for (PrStringView v : id.variants.span()) {
        if (v == variant)
            return true;
    }
    return false;
}

// Returns true if `rule` matches `id`: its language is the identifier's, or und, and the identifier has each of its
// other subtags.
bool ruleMatches(const RuleId& rule, const LanguageId& id) {
    if (rule.language != "und" && !prAsciiEqualsFold(rule.language, id.language))
        return false;
    if (rule.script.size > 0 && !prAsciiEqualsFold(rule.script, id.script))
        return false;
    if (rule.region.size > 0 && !prAsciiEqualsFold(rule.region, id.region))
        return false;
    for (uint32_t i = 0; i < rule.variantCount; ++i) {
        if (!hasVariant(id, rule.variants[i]))
            return false;
    }
    return true;
}

// The precedence of a rule among those that match: the more subtags it names, the sooner it applies.
uint32_t ruleWeight(const RuleId& rule) {
    return rule.variantCount * 8 + (rule.region.size > 0 ? 4u : 0u) + (rule.script.size > 0 ? 2u : 0u) +
        (rule.language != "und" ? 1u : 0u);
}

// Considers the rules in the sorted range of those whose alias begins with the language `language`, as `best`.
void considerRules(PrStringView language, const LanguageId& id, int32_t* best, uint32_t* bestWeight) {
    uint32_t at = partitionPoint(0, kLanguageAliasCount,
        [&](uint32_t i) { return compare(language, kLanguageAliases[i].alias) > 0; });
    for (; at < kLanguageAliasCount; ++at) {
        PrStringView alias(kLanguageAliases[at].alias);
        if (!prStringStartsWith(alias, language) || (alias.size > language.size && alias.data[language.size] != '-'))
            break;
        RuleId rule = readRule(kLanguageAliases[at].alias);
        uint32_t weight = ruleWeight(rule);
        if (ruleMatches(rule, id) && (*best < 0 || weight > *bestWeight)) {
            *best = int32_t(at);
            *bestWeight = weight;
        }
    }
}

// Applies the language alias rule that matches `id` with the most subtags, and returns true, or returns false if none
// matches. The subtags that the rule matched are replaced by those of its replacement, and a subtag that the
// replacement has and the rule does not is added where the identifier lacks it.
bool applyLanguageRule(LanguageId* id) {
    int32_t best = -1;
    uint32_t bestWeight = 0;
    considerRules(id->language, *id, &best, &bestWeight);
    if (id->language != "und")
        considerRules("und", *id, &best, &bestWeight);
    if (best < 0)
        return false;
    RuleId rule = readRule(kLanguageAliases[best].alias);
    RuleId replacement = readRule(kLanguageAliases[best].replacement);
    if (rule.language != "und" || (id->language == "und" && replacement.language != "und"))
        id->language = replacement.language;
    if (rule.script.size > 0 || id->script.size == 0)
        id->script = replacement.script;
    if (rule.region.size > 0 || id->region.size == 0)
        id->region = replacement.region;
    for (uint32_t i = 0; i < rule.variantCount; ++i)
        id->variants.removeFirst(rule.variants[i]);
    for (uint32_t i = 0; i < replacement.variantCount; ++i) {
        if (!hasVariant(*id, replacement.variants[i]))
            id->variants.push(replacement.variants[i]);
    }
    return true;
}

// Returns the region that replaces `id`'s region where the alias names several: the region of the identifier's likely
// subtags, if the alias names it, else the first that it names.
PrStringView chooseRegion(const LanguageId& id, PrStringView regions) {
    LocaleSubtagReader reader{regions, 0, ' '};
    PrStringView first = {};
    reader.next(&first);
    PrLanguage language = prLanguageFromSubtag(id.language);
    PrScript script = id.script.size > 0 ? prScriptFromCode(id.script) : PrScript_Zzzz;
    PrLocale likely = localeLikelyMatch(language, script, PrRegion_None);
    PrStringView region = likely != 0 ? prRegionSubtag(prLocaleRegion(likely)) : PrStringView{};
    if (region.size == 0)
        return first;
    reader = LocaleSubtagReader{regions, 0, ' '};
    PrStringView candidate = {};
    while (reader.next(&candidate)) {
        if (prAsciiEqualsFold(candidate, region))
            return candidate;
    }
    return first;
}

// The most rounds of replacement before an identifier is taken as canonical. The aliases settle in a few.
constexpr uint32_t kMaxRounds = 8;

// Replaces the aliases of a language identifier's subtags until none applies (UTS #35, Annex C).
void canonicalizeLanguageId(LanguageId* id) {
    for (uint32_t round = 0; round < kMaxRounds; ++round) {
        bool changed = applyLanguageRule(id);
        if (id->region.size > 0) {
            PrStringView regions = findAlias(kRegionAliases, id->region);
            if (regions.size > 0) {
                id->region = chooseRegion(*id, regions);
                changed = true;
            }
        }
        if (id->script.size > 0) {
            PrStringView script = findAlias(kScriptAliases, id->script);
            if (script.size > 0) {
                id->script = script;
                changed = true;
            }
        }
        for (PrStringView& variant : id->variants.span()) {
            PrStringView replacement = findAlias(kVariantAliases, variant);
            if (replacement.size > 0) {
                variant = replacement;
                changed = true;
            }
        }
        if (!changed)
            break;
    }
    sortItems(id->variants.span(), [](PrStringView a, PrStringView b) { return prStringCompare(a, b) < 0; });
    for (uint32_t i = 1; i < id->variants.count;) {
        if (id->variants.data[i] == id->variants.data[i - 1])
            id->variants.erase(i);
        else
            ++i;
    }
}

// Keeps the first of each keyword's key, in order, and sorts them by key.
void dedupeKeywords(RawArray<LocaleKeyword>* keywords) {
    for (uint32_t i = 0; i < keywords->count; ++i) {
        for (uint32_t j = i + 1; j < keywords->count;) {
            if (keywords->data[j].key == keywords->data[i].key)
                keywords->erase(j);
            else
                ++j;
        }
    }
    sortItems(keywords->span(), [](const LocaleKeyword& a, const LocaleKeyword& b) {
        return prStringCompare(a.key, b.key) < 0;
    });
}

// Replaces the value of a keyword as CLDR's BCP 47 data aliases it. A -u-rg or -u-sd value is a subdivision, which the
// subdivision aliases replace.
void canonicalizeValue(LocaleKeyword* keyword) {
    PrStringView value = {};
    if (keyword->key == "rg" || keyword->key == "sd")
        value = findAlias(kSubdivisionAliases, keyword->value);
    else
        value = findKeywordAlias(keyword->key, keyword->value);
    if (value.size > 0)
        keyword->value = value;
}

// Replaces the aliases of `*id`'s subtags, and puts its parts in canonical order.
void canonicalize(LocaleId* id) {
    canonicalizeLanguageId(&id->id);

    // ECMA-402 #sec-canonicalizeunicodelocaleid keeps the first of each attribute and keyword.
    RawArray<PrStringView>& attributes = id->attributes;
    for (uint32_t i = 0; i < attributes.count; ++i) {
        for (uint32_t j = i + 1; j < attributes.count;) {
            if (attributes.data[j] == attributes.data[i])
                attributes.erase(j);
            else
                ++j;
        }
    }
    sortItems(attributes.span(), [](PrStringView a, PrStringView b) { return prStringCompare(a, b) < 0; });
    dedupeKeywords(&id->keywords);
    for (LocaleKeyword& keyword : id->keywords.span()) {
        canonicalizeValue(&keyword);
        if (keyword.value == "true")
            keyword.value = PrStringView{};
    }

    if (id->hasTransformedLanguage)
        canonicalizeLanguageId(&id->transformedLanguage);
    dedupeKeywords(&id->transformedFields);
    for (LocaleKeyword& field : id->transformedFields.span())
        canonicalizeValue(&field);

    sortItems(id->otherExtensions.span(), [](const LocaleExtension& a, const LocaleExtension& b) {
        return a.singleton < b.singleton;
    });
}

// Returns true if the list `list`, of tags joined by commas, holds `tag`.
bool listHolds(PrStringView list, PrStringView tag) {
    PrStringView entry = {};
    while (list.size > 0) {
        prStringCutByte(list, ',', &entry, &list);
        if (entry == tag)
            return true;
    }
    return false;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

bool prLocaleIdIsWellFormed(PrStringView tag) {
    LocaleId id = {};
    bool ok = localeIdParse(tag, &id);
    localeIdReset(&id);
    return ok;
}

bool prLocaleIdIsLanguageSubtag(PrStringView subtag) {
    return localeIsLanguageSubtag(subtag);
}

bool prLocaleIdIsScriptSubtag(PrStringView subtag) {
    return localeIsScriptSubtag(subtag);
}

bool prLocaleIdIsRegionSubtag(PrStringView subtag) {
    return localeIsRegionSubtag(subtag);
}

bool prLocaleIdIsVariantSubtag(PrStringView subtag) {
    return localeIsVariantSubtag(subtag);
}

bool prLocaleIdIsKeywordValue(PrStringView value) {
    return localeIsKeywordValue(value);
}

bool prLocaleIdCanonicalize(PrStringView tag, PrTextBuffer* out) {
    LocaleId id = {};
    bool ok = localeIdParse(tag, &id);
    if (ok) {
        canonicalize(&id);
        localeIdWrite(&id, out);
    }
    localeIdReset(&id);
    return ok;
}

void prLocaleIdListCanonicalize(PrStringView list, PrTextBuffer* out) {
    PrTextBuffer tag = {};
    PrTextBuffer canonical = {};
    PrStringView item = {};
    while (list.size > 0) {
        prStringCutByte(list, ',', &item, &list);
        prTextBufferClear(&tag);
        for (size_t i = 0; i < item.size; ++i)
            prTextBufferAppendChar(&tag, item.data[i] == '_' ? '-' : item.data[i]);
        prTextBufferClear(&canonical);
        if (!prLocaleIdCanonicalize(prTextBufferView(&tag), &canonical) ||
                listHolds(prTextBufferView(out), prTextBufferView(&canonical)))
            continue;
        prTextBufferAppendSeparated(out, ",", prTextBufferView(&canonical));
    }
    prTextBufferReset(&canonical);
    prTextBufferReset(&tag);
}

PrLocaleIdParts prLocaleIdParts(PrStringView id) {
    LocaleId parsed = {};
    PrLocaleIdParts parts = {};
    if (localeIdParse(id, &parsed))
        parts = localeIdPartsOf(&parsed, id);
    localeIdReset(&parsed);
    return parts;
}

bool prLocaleIdKeyword(PrStringView id, PrStringView key, PrStringView* value) {
    LocaleId parsed = {};
    bool found = false;
    if (localeIdParse(id, &parsed)) {
        for (const LocaleKeyword& keyword : parsed.keywords.span()) {
            if (prAsciiEqualsFold(keyword.key, key)) {
                *value = localeIdViewIn(&parsed, keyword.value, id);
                found = true;
                break;
            }
        }
    }
    localeIdReset(&parsed);
    return found;
}

bool prLocaleIdChange(PrStringView id, const PrLocaleIdChanges* changes, PrTextBuffer* out) {
    LocaleId parsed = {};
    bool ok = localeIdParse(id, &parsed) && localeIdApplyChanges(&parsed, changes);
    if (ok) {
        // The changed identifier is written, then read again and made canonical, so that its new subtags take their
        // aliases and its keywords their order.
        PrTextBuffer changed = {};
        localeIdWrite(&parsed, &changed);
        ok = prLocaleIdCanonicalize(prTextBufferView(&changed), out);
        prTextBufferReset(&changed);
    }
    localeIdReset(&parsed);
    return ok;
}

void prLocaleIdMaximize(PrStringView id, PrTextBuffer* out) {
    LocaleId parsed = {};
    if (localeIdParse(id, &parsed)) {
        localeIdMaximize(&parsed.id);
        localeIdWrite(&parsed, out);
    }
    localeIdReset(&parsed);
}

void prLocaleIdMinimize(PrStringView id, PrTextBuffer* out) {
    LocaleId parsed = {};
    if (localeIdParse(id, &parsed)) {
        localeIdMinimize(&parsed.id);
        localeIdWrite(&parsed, out);
    }
    localeIdReset(&parsed);
}

PrLocale prLocaleFromId(PrStringView id) {
    LocaleId parsed = {};
    PrLocale locale = 0;
    if (localeIdParse(id, &parsed)) {
        PrLanguage language = prLanguageFromSubtag(parsed.id.language);
        if (language != PrLanguage_None) {
            PrScript script = parsed.id.script.size > 0 ? prScriptFromCode(parsed.id.script) : PrScript_Zzzz;
            PrRegion region = parsed.id.region.size > 0 ? prRegionFromSubtag(parsed.id.region) : PrRegion_None;
            locale = localeMaximize(language, script, region);
        }
    }
    localeIdReset(&parsed);
    return locale;
}
