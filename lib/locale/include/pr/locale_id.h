// Unicode locale identifiers (UTS #35, "Unicode Language and Locale Identifiers"): the text that names a locale whole,
// with its variants and extensions, as ECMA-402's Intl.Locale and its language tags hold it.
//
// A locale has three forms, each for what reads it:
// - An identifier, here, is the locale as text. Its subtags need only be well-formed, so a language or region that the
//   registry does not list stays as written, and so do variants, unknown keywords, the -t- extension and private use.
//   It is what round-trips.
// - A PrLocale (pr/locale.h) is the language, script and region that an identifier resolves to, by the registry and
//   CLDR's likely subtags: the key that text, fonts and locale data are chosen by.
// - PrLocalePreferences (pr/locale_preferences.h) are what the identifier's -u- keywords ask of the services that read
//   them: a calendar, a numbering system, an hour cycle and the like.
//
// The functions read and write identifiers in canonical form, which every function that returns one writes. Every
// function is thread-safe.
//
// uts35 - https://www.unicode.org/reports/tr35/
// ECMA-402 - https://tc39.es/ecma402/

#pragma once

#include "pr/base.h"
#include "pr/locale.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Returns true if `tag` is a well-formed Unicode BCP 47 locale identifier: UTS #35's unicode_bcp47_locale_id, with no
// duplicate variant, in its language or the -t- extension's, and no duplicate singleton (ECMA-402
// #sec-isstructurallyvalidlanguagetag). Case does not matter, and neither does whether the registry lists a subtag.
bool prLocaleIdIsWellFormed(PrStringView tag);

// Return true if `subtag` has the form of a language, script, region or variant subtag of a well-formed identifier, and
// if `value` has the form of a keyword's value: subtags of three to eight letters and digits, joined by hyphens. Case
// does not matter.
bool prLocaleIdIsLanguageSubtag(PrStringView subtag);
bool prLocaleIdIsScriptSubtag(PrStringView subtag);
bool prLocaleIdIsRegionSubtag(PrStringView subtag);
bool prLocaleIdIsVariantSubtag(PrStringView subtag);
bool prLocaleIdIsKeywordValue(PrStringView value);

// Appends the canonical form of `tag` to `out` and returns true (UTS #35, "Canonical Unicode Locale Identifiers";
// ECMA-402 #sec-canonicalizeunicodelocaleid): its subtags in the case that BCP 47 writes them; its language, script,
// region and variants replaced as CLDR's aliases replace them; its variants in order; its extensions in order of their
// singletons, with private use last; the first of each attribute and of each keyword's key kept, the attributes in
// order, and the keywords of its -u- and -t- extensions in order of their keys, each value replaced as CLDR's BCP 47
// data aliases it, and a -u- value of `true` dropped. Returns false, and appends nothing, if `tag` is not well-formed.
bool prLocaleIdCanonicalize(PrStringView tag, PrTextBuffer* out);

// Appends the canonical form of each tag of `list`, tags joined by commas as a platform lists the user's languages
// (prAppLanguages), to the list in `out`, in order and joined by commas, each once. A tag in a platform's form that
// differs from BCP 47's only by its separators, such as POSIX's `en_US`, is read as BCP 47's, and one that is not
// well-formed is left out.
void prLocaleIdListCanonicalize(PrStringView list, PrTextBuffer* out);

// The parts of a canonical identifier, as views into it. A part that the identifier lacks is empty.
typedef struct PrLocaleIdParts {
    PrStringView base;              // the language identifier: the language, script, region and variants
    PrStringView language;          // `und` where the identifier names no language
    PrStringView script;
    PrStringView region;
    PrStringView variants;          // each variant, joined by hyphens
    PrStringView unicodeExtension;  // the -u- extension's attributes and keywords, without its singleton
} PrLocaleIdParts;

// Returns the parts of `id`, which is canonical.
PrLocaleIdParts prLocaleIdParts(PrStringView id);

// Returns true if the -u- extension of the canonical `id` has the keyword `key`, and writes its value to `*value`: the
// empty view for a keyword written without one, which stands for `true`.
bool prLocaleIdKeyword(PrStringView id, PrStringView key, PrStringView* value);

// A keyword that a change sets, or removes.
typedef struct PrLocaleIdChange {
    PrStringView key;
    PrStringView value;             // the empty view removes the keyword
} PrLocaleIdChange;

// The changes that make one identifier from another: the parts that Intl.Locale's options replace (ECMA-402
// #sec-updatelanguageid, #sec-insert-unicode-extension-and-canonicalize), and the keywords that locale resolution adds
// and removes. A null part leaves the part as it is.
typedef struct PrLocaleIdChanges {
    PrStringView language;
    PrStringView script;
    PrStringView region;
    PrStringView variants;
    const PrLocaleIdChange* PR_NULLABLE keywords;
    uint32_t keywordCount;
    bool removeUnicodeExtension;    // drop the -u- extension before the keywords apply
} PrLocaleIdChanges;

// Appends the canonical identifier that `changes` make of the canonical `id` to `out` and returns true. Returns false,
// and appends nothing, if a part or keyword that they give is not well-formed.
bool prLocaleIdChange(PrStringView id, const PrLocaleIdChanges* changes, PrTextBuffer* out);

// Append the canonical `id` with the likely subtags of its language, script and region added or removed (UTS #35,
// "Likely Subtags"), its variants and extensions kept, as Intl.Locale's maximize and minimize do. A language that the
// likely subtags do not know is kept as it is.
void prLocaleIdMaximize(PrStringView id, PrTextBuffer* out);
void prLocaleIdMinimize(PrStringView id, PrTextBuffer* out);

// Returns the locale that the canonical `id` resolves to, as prLocaleFromTag resolves a tag: zero if its language does
// not resolve.
PrLocale prLocaleFromId(PrStringView id);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
