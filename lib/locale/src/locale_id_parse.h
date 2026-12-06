// Locale identifiers as lib/locale reads them: their subtags, parsed into parts, and written back with each part's
// case.

#pragma once

#include "pr/locale_id.h"
#include "pr/raw_array.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The subtags of a text, in order, split at `separator`. A text that ends in the separator, or holds two together, has
// an empty subtag there.
struct LocaleSubtagReader {
    PrStringView text;
    size_t at;
    char separator = '-';

    // Writes the next subtag to `*out` and returns true, or returns false if there are no more.
    bool next(PrStringView* out);
};

// Return true if `subtag` has the form of a language, script, region or variant subtag of a Unicode BCP 47 locale
// identifier, in either case.
bool localeIsLanguageSubtag(PrStringView subtag);
bool localeIsScriptSubtag(PrStringView subtag);
bool localeIsRegionSubtag(PrStringView subtag);
bool localeIsVariantSubtag(PrStringView subtag);

// Returns true if `value` is a keyword's value: subtags of three to eight letters and digits, joined by hyphens.
bool localeIsKeywordValue(PrStringView value);

// A language identifier: its subtags, each a view in either case. A part that it lacks is empty.
struct LanguageId {
    PrStringView language;
    PrStringView script;
    PrStringView region;
    RawArray<PrStringView> variants;
};

// A keyword of the -u- or -t- extension, and its value, whose subtags are joined by hyphens. A -u- keyword written
// without a value has the empty value.
struct LocaleKeyword {
    PrStringView key;
    PrStringView value;
};

// An extension other than -u- and -t-: its singleton, and its subtags, joined by hyphens.
struct LocaleExtension {
    char singleton;
    PrStringView subtags;
};

// A parsed identifier. Its views are into `lowered`, a lowercase copy of the text that it was read from, unless a
// change replaced them.
struct LocaleId {
    PrTextBuffer lowered;
    LanguageId id;
    bool hasUnicodeExtension;
    RawArray<PrStringView> attributes;
    RawArray<LocaleKeyword> keywords;
    bool hasTransformedExtension;
    bool hasTransformedLanguage;
    LanguageId transformedLanguage;
    RawArray<LocaleKeyword> transformedFields;
    RawArray<LocaleExtension> otherExtensions;
    PrStringView privateUse;    // the subtags after x, joined by hyphens; empty if there are none
};

// Reads `tag` into `*id`, which is empty. Returns false if it is not a well-formed Unicode BCP 47 locale identifier:
// UTS #35's unicode_bcp47_locale_id, with no duplicate variant of the language or of the -t- extension's language, and
// no duplicate singleton (ECMA-402 #sec-isstructurallyvalidlanguagetag). The caller resets `*id` either way.
bool localeIdParse(PrStringView tag, LocaleId* id);

// Frees what `*id` holds, and empties it.
void localeIdReset(LocaleId* id);

// Appends `*id` to `out` as an identifier: its language lowercase, its script titlecase, its region uppercase and the
// rest lowercase, its extensions in the order that `*id` holds them, with -u- and -t- placed by their singletons.
void localeIdWrite(const LocaleId* id, PrTextBuffer* out);

// Returns `view`, a view into `*id`'s lowercase copy, as the same bytes of `text`, the text that `*id` was read from.
PrStringView localeIdViewIn(const LocaleId* id, PrStringView view, PrStringView text);

// Returns the parts of `*id` as views into `text`, the text that it was read from.
PrLocaleIdParts localeIdPartsOf(const LocaleId* id, PrStringView text);

// Applies `changes` to `*id`. Returns false if a part or keyword that they give is not well-formed.
bool localeIdApplyChanges(LocaleId* id, const PrLocaleIdChanges* changes);

// Add or remove the likely subtags of a language identifier's language, script and region (UTS #35, "Likely Subtags").
void localeIdMaximize(LanguageId* id);
void localeIdMinimize(LanguageId* id);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
