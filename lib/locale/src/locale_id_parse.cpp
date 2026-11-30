// Locale identifiers as lib/locale reads them (UTS #35, "Unicode Language and Locale Identifiers", "BCP 47
// Conformance"), and their likely subtags (UTS #35, "Likely Subtags").

#include "locale/src/locale_id_parse.h"

#include "pr/ascii.h"
#include "pr/sort.h"
#include "pr/string_ops.h"

#include "locale/src/locale_likely.h"

namespace pr_impl {

namespace {

bool allLetters(PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        if (!prAsciiIsLetter(text.data[i]))
            return false;
    }
    return true;
}

bool allDigits(PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        if (!prAsciiIsDigit(text.data[i]))
            return false;
    }
    return true;
}

bool isAlphanumeric(char c) {
    return prAsciiIsLetter(c) || prAsciiIsDigit(c);
}

bool allAlphanumeric(PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        if (!isAlphanumeric(text.data[i]))
            return false;
    }
    return true;
}

// Returns true if `subtag` is a -u- key: a letter or digit, then a letter.
bool isUnicodeKey(PrStringView subtag) {
    return subtag.size == 2 && isAlphanumeric(subtag.data[0]) && prAsciiIsLetter(subtag.data[1]);
}

// Returns true if `subtag` is a -t- key: a letter, then a digit.
bool isTransformedKey(PrStringView subtag) {
    return subtag.size == 2 && prAsciiIsLetter(subtag.data[0]) && prAsciiIsDigit(subtag.data[1]);
}

bool isValueSubtag(PrStringView subtag) {
    return subtag.size >= 3 && subtag.size <= 8;
}

// Returns the view from the start of `first` to the end of `last`, two subtags of one text.
PrStringView span(PrStringView first, PrStringView last) {
    return PrStringView{first.data, size_t(last.data + last.size - first.data)};
}

// The subtags of a tag, and the reading of them.
struct Reader {
    Span<const PrStringView> subtags;
    uint32_t at;

    bool more() const { return at < subtags.count(); }
    PrStringView peek() const { return subtags[at]; }
};

// Reads a language identifier (unicode_language_id) at the reader. Returns false if its subtags are not well-formed or
// a variant repeats.
bool readLanguageId(Reader* reader, LanguageId* out) {
    if (!reader->more() || !localeIsLanguageSubtag(reader->peek()))
        return false;
    out->language = reader->subtags[reader->at++];
    if (reader->more() && localeIsScriptSubtag(reader->peek()))
        out->script = reader->subtags[reader->at++];
    if (reader->more() && localeIsRegionSubtag(reader->peek()))
        out->region = reader->subtags[reader->at++];
    while (reader->more() && localeIsVariantSubtag(reader->peek())) {
        PrStringView variant = reader->subtags[reader->at++];
        if (out->variants.find(variant) != kArrayMissing)
            return false;
        out->variants.push(variant);
    }
    return true;
}

// Reads the keywords of an extension at the reader, each a key that `isKey` accepts and the values after it, while the
// next subtag is a key. Returns false if a key that needs a value has none.
template <typename IsKey>
bool readKeywords(Reader* reader, IsKey isKey, bool valueRequired, RawArray<LocaleKeyword>* out) {
    while (reader->more() && isKey(reader->peek())) {
        LocaleKeyword keyword = {reader->subtags[reader->at++], {}};
        uint32_t first = reader->at;
        while (reader->more() && isValueSubtag(reader->peek()))
            ++reader->at;
        if (reader->at > first)
            keyword.value = span(reader->subtags[first], reader->subtags[reader->at - 1]);
        else if (valueRequired)
            return false;
        out->push(keyword);
    }
    return true;
}

// Reads the extensions and private use after the language identifier. Returns false at a subtag that none of them can
// hold, a repeated singleton, or an extension with no subtags.
bool readExtensions(Reader* reader, LocaleId* id) {
    bool seen[36] = {};
    while (reader->more()) {
        PrStringView singleton = reader->subtags[reader->at++];
        if (singleton.size != 1)
            return false;
        char c = singleton.data[0];
        if (c == 'x') {
            if (!reader->more())
                return false;
            id->privateUse = span(reader->peek(), reader->subtags[reader->subtags.count() - 1]);
            reader->at = reader->subtags.count();
            return true;
        }
        uint32_t index = prAsciiIsDigit(c) ? uint32_t(c - '0') : uint32_t(c - 'a') + 10;
        if (seen[index])
            return false;
        seen[index] = true;
        if (c == 'u') {
            id->hasUnicodeExtension = true;
            while (reader->more() && isValueSubtag(reader->peek()))
                id->attributes.push(reader->subtags[reader->at++]);
            if (!readKeywords(reader, isUnicodeKey, false, &id->keywords))
                return false;
            if (id->attributes.count == 0 && id->keywords.count == 0)
                return false;
        } else if (c == 't') {
            id->hasTransformedExtension = true;
            if (reader->more() && localeIsLanguageSubtag(reader->peek())) {
                id->hasTransformedLanguage = true;
                if (!readLanguageId(reader, &id->transformedLanguage))
                    return false;
            }
            if (!readKeywords(reader, isTransformedKey, true, &id->transformedFields))
                return false;
            if (!id->hasTransformedLanguage && id->transformedFields.count == 0)
                return false;
        } else {
            uint32_t first = reader->at;
            while (reader->more() && reader->peek().size >= 2)
                ++reader->at;
            if (reader->at == first)
                return false;
            id->otherExtensions.push({c, span(reader->subtags[first], reader->subtags[reader->at - 1])});
        }
    }
    return true;
}

void appendLower(PrTextBuffer* out, PrStringView text) {
    for (size_t i = 0; i < text.size; ++i)
        prTextBufferAppendChar(out, prAsciiLower(text.data[i]));
}

void writeLanguageId(const LanguageId& id, PrTextBuffer* out) {
    appendLower(out, id.language);
    if (id.script.size > 0) {
        prTextBufferAppendChar(out, '-');
        for (size_t i = 0; i < id.script.size; ++i)
            prTextBufferAppendChar(out, i == 0 ? prAsciiUpper(id.script.data[i]) : prAsciiLower(id.script.data[i]));
    }
    if (id.region.size > 0) {
        prTextBufferAppendChar(out, '-');
        for (size_t i = 0; i < id.region.size; ++i)
            prTextBufferAppendChar(out, prAsciiUpper(id.region.data[i]));
    }
    for (PrStringView variant : id.variants.span()) {
        prTextBufferAppendChar(out, '-');
        appendLower(out, variant);
    }
}

void writeKeywords(Span<const LocaleKeyword> keywords, PrTextBuffer* out) {
    for (const LocaleKeyword& keyword : keywords) {
        prTextBufferAppendChar(out, '-');
        appendLower(out, keyword.key);
        if (keyword.value.size > 0) {
            prTextBufferAppendChar(out, '-');
            appendLower(out, keyword.value);
        }
    }
}

// A language, script and region, the parts that likely subtags add and remove.
struct Triple {
    PrStringView language;
    PrStringView script;
    PrStringView region;
};

bool sameTriple(const Triple& a, const Triple& b) {
    return prAsciiEqualsFold(a.language, b.language) && prAsciiEqualsFold(a.script, b.script) &&
        prAsciiEqualsFold(a.region, b.region);
}

// Fills in the parts that a triple lacks from the likely subtags, and its language if it is und. A language, script or
// region that lib/locale does not name is kept, and the likely subtags are looked up without it.
Triple maximize(const Triple& triple) {
    PrLanguage language = prLanguageFromSubtag(triple.language);
    PrScript script = triple.script.size > 0 ? prScriptFromCode(triple.script) : PrScript_Zzzz;
    PrRegion region = triple.region.size > 0 ? prRegionFromSubtag(triple.region) : PrRegion_None;
    PrLocale match = localeLikelyMatch(language, script, region);
    if (match == 0)
        return triple;
    Triple out = triple;
    if (prAsciiEqualsFold(triple.language, "und"))
        out.language = prLanguageSubtag(prLocaleLanguage(match));
    if (triple.script.size == 0)
        out.script = prScriptCode(prLocaleScript(match));
    if (triple.region.size == 0)
        out.region = prRegionSubtag(prLocaleRegion(match));
    return out;
}

} // namespace

bool LocaleSubtagReader::next(PrStringView* out) {
    if (at > text.size)
        return false;
    size_t end = at;
    while (end < text.size && text.data[end] != separator)
        ++end;
    *out = PrStringView{text.data + at, end - at};
    at = end + 1;
    return true;
}

bool localeIsLanguageSubtag(PrStringView subtag) {
    return ((subtag.size >= 2 && subtag.size <= 3) || (subtag.size >= 5 && subtag.size <= 8)) && allLetters(subtag);
}

bool localeIsScriptSubtag(PrStringView subtag) {
    return subtag.size == 4 && allLetters(subtag);
}

bool localeIsRegionSubtag(PrStringView subtag) {
    return (subtag.size == 2 && allLetters(subtag)) || (subtag.size == 3 && allDigits(subtag));
}

bool localeIsVariantSubtag(PrStringView subtag) {
    if (!allAlphanumeric(subtag))
        return false;
    return (subtag.size >= 5 && subtag.size <= 8) || (subtag.size == 4 && prAsciiIsDigit(subtag.data[0]));
}

bool localeIsKeywordValue(PrStringView value) {
    LocaleSubtagReader reader{value, 0};
    PrStringView subtag = {};
    while (reader.next(&subtag)) {
        if (!isValueSubtag(subtag) || !allAlphanumeric(subtag))
            return false;
    }
    return value.size > 0;
}

bool localeIdParse(PrStringView tag, LocaleId* id) {
    prTextBufferReserve(&id->lowered, uint32_t(tag.size));
    for (size_t i = 0; i < tag.size; ++i) {
        char c = tag.data[i];
        if (!isAlphanumeric(c) && c != '-')
            return false;
        prTextBufferAppendChar(&id->lowered, prAsciiLower(c));
    }
    RawArray<PrStringView> subtags = {};
    LocaleSubtagReader split{prTextBufferView(&id->lowered), 0};
    PrStringView subtag = {};
    bool ok = true;
    while (ok && split.next(&subtag)) {
        ok = subtag.size >= 1 && subtag.size <= 8;
        subtags.push(subtag);
    }
    Reader reader{Span<const PrStringView>(subtags.data, subtags.count), 0};
    ok = ok && readLanguageId(&reader, &id->id) && readExtensions(&reader, id);
    subtags.reset();
    return ok;
}

void localeIdReset(LocaleId* id) {
    prTextBufferReset(&id->lowered);
    id->id.variants.reset();
    id->attributes.reset();
    id->keywords.reset();
    id->transformedLanguage.variants.reset();
    id->transformedFields.reset();
    id->otherExtensions.reset();
    *id = {};
}

void localeIdWrite(const LocaleId* id, PrTextBuffer* out) {
    writeLanguageId(id->id, out);
    // The extensions go in order of their singletons, which are lowercase letters and digits.
    for (char singleton : "0123456789abcdefghijklmnopqrstuvwyz") {
        if (singleton == 'u' && id->hasUnicodeExtension && (id->attributes.count > 0 || id->keywords.count > 0)) {
            prTextBufferAppend(out, "-u");
            for (PrStringView attribute : id->attributes.span()) {
                prTextBufferAppendChar(out, '-');
                appendLower(out, attribute);
            }
            writeKeywords(id->keywords.span(), out);
        } else if (singleton == 't' && id->hasTransformedExtension) {
            prTextBufferAppend(out, "-t");
            if (id->hasTransformedLanguage) {
                // A -t- extension is lowercase, its language with it.
                PrTextBuffer language = {};
                writeLanguageId(id->transformedLanguage, &language);
                prTextBufferAppendChar(out, '-');
                appendLower(out, prTextBufferView(&language));
                prTextBufferReset(&language);
            }
            writeKeywords(id->transformedFields.span(), out);
        }
        for (const LocaleExtension& extension : id->otherExtensions.span()) {
            if (extension.singleton != singleton)
                continue;
            prTextBufferAppendChar(out, '-');
            prTextBufferAppendChar(out, singleton);
            prTextBufferAppendChar(out, '-');
            appendLower(out, extension.subtags);
        }
    }
    if (id->privateUse.size > 0) {
        prTextBufferAppend(out, "-x-");
        appendLower(out, id->privateUse);
    }
}

PrStringView localeIdViewIn(const LocaleId* id, PrStringView view, PrStringView text) {
    const char* start = id->lowered.data;
    if (view.size == 0 || start == nullptr || view.data < start || view.data + view.size > start + id->lowered.size)
        return view.size == 0 ? PrStringView{} : view;
    return PrStringView{text.data + (view.data - start), view.size};
}

PrLocaleIdParts localeIdPartsOf(const LocaleId* id, PrStringView text) {
    PrLocaleIdParts parts = {};
    parts.language = localeIdViewIn(id, id->id.language, text);
    parts.script = localeIdViewIn(id, id->id.script, text);
    parts.region = localeIdViewIn(id, id->id.region, text);
    if (id->id.variants.count > 0)
        parts.variants = localeIdViewIn(id, span(id->id.variants.data[0], id->id.variants.last()), text);
    if (id->attributes.count > 0 || id->keywords.count > 0) {
        PrStringView first = id->attributes.count > 0 ? id->attributes.data[0] : id->keywords.data[0].key;
        const LocaleKeyword* last = id->keywords.count > 0 ? &id->keywords.last() : nullptr;
        PrStringView end = last == nullptr ? id->attributes.last() : last->value.size > 0 ? last->value : last->key;
        parts.unicodeExtension = localeIdViewIn(id, span(first, end), text);
    }
    PrStringView last = parts.language;
    const PrStringView tail[] = {parts.script, parts.region, parts.variants};
    for (PrStringView part : tail) {
        if (part.size > 0)
            last = part;
    }
    parts.base = span(parts.language, last);
    return parts;
}

bool localeIdApplyChanges(LocaleId* id, const PrLocaleIdChanges* changes) {
    if (changes->language.data != nullptr) {
        if (!localeIsLanguageSubtag(changes->language))
            return false;
        id->id.language = changes->language;
    }
    if (changes->script.data != nullptr) {
        if (changes->script.size > 0 && !localeIsScriptSubtag(changes->script))
            return false;
        id->id.script = changes->script;
    }
    if (changes->region.data != nullptr) {
        if (changes->region.size > 0 && !localeIsRegionSubtag(changes->region))
            return false;
        id->id.region = changes->region;
    }
    if (changes->variants.data != nullptr) {
        id->id.variants.clear();
        LocaleSubtagReader reader{changes->variants, 0};
        PrStringView variant = {};
        while (changes->variants.size > 0 && reader.next(&variant)) {
            if (!localeIsVariantSubtag(variant))
                return false;
            for (PrStringView other : id->id.variants.span()) {
                if (prAsciiEqualsFold(other, variant))
                    return false;
            }
            id->id.variants.push(variant);
        }
    }
    if (changes->removeUnicodeExtension) {
        id->attributes.clear();
        id->keywords.clear();
    }
    for (uint32_t i = 0; i < changes->keywordCount; ++i) {
        const PrLocaleIdChange& change = changes->keywords[i];
        if (!isUnicodeKey(change.key) || (change.value.size > 0 && !localeIsKeywordValue(change.value)))
            return false;
        uint32_t at = 0;
        while (at < id->keywords.count && !prAsciiEqualsFold(id->keywords.data[at].key, change.key))
            ++at;
        if (change.value.size == 0) {
            if (at < id->keywords.count)
                id->keywords.erase(at);
        } else if (at < id->keywords.count) {
            id->keywords.data[at].value = change.value;
        } else {
            id->keywords.push({change.key, change.value});
        }
    }
    id->hasUnicodeExtension = id->attributes.count > 0 || id->keywords.count > 0;
    return true;
}

void localeIdMaximize(LanguageId* id) {
    Triple max = maximize({id->language, id->script, id->region});
    id->language = max.language;
    id->script = max.script;
    id->region = max.region;
}

void localeIdMinimize(LanguageId* id) {
    // UTS #35, "Remove Likely Subtags", favoring the region: the shortest of the language, the language and region, and
    // the language and script, that maximizes to what the identifier maximizes to.
    Triple max = maximize({id->language, id->script, id->region});
    const Triple trials[] = {{max.language, {}, {}}, {max.language, {}, max.region}, {max.language, max.script, {}}};
    Triple chosen = max;
    for (const Triple& trial : trials) {
        if (sameTriple(maximize(trial), max)) {
            chosen = trial;
            break;
        }
    }
    id->language = chosen.language;
    id->script = chosen.script;
    id->region = chosen.region;
}

} // namespace pr_impl
