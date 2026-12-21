// Text fonts.
//
// A text font chooses faces from a match order. The order holds the faces of its families, which the set matches when a
// cluster first needs them, and then the faces of the fallback families of the set that clusters need. If no fallback
// family serves a cluster, the text font asks the set's system for one (prFontSetRequestFallback). The set appends the
// family to its fallback families, and the order matches it. Matching opens no file that the font of a face was not
// already opened from, and loads no pending face. A pending face is requested only if a cluster reaches it. The order
// is matched again if a change may have changed it (prFontSetFamilyStamp), so a question always reads the current state
// of the set.
//
// An answer is an index into a table of the fonts that the text font has answered with. The table keeps its indices
// while the answers hold. The text font records each question that it answered. When the order is matched again, the
// text font asks every recorded question again of the new order. If every answer is the same font, the table stays.
// Otherwise, the table is emptied and the revision raised.

#include "pr/text_font.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/atomic.h"
#include "pr/color_space.h"
#include "pr/hash.h"
#include "pr/hash_index.h"
#include "pr/locale.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/string_array.h"
#include "pr/unicode.h"
#include "pr/utf8.h"

namespace pr_impl {
namespace {

// The rank of a fallback face (FallbackFace::rank) is twice the locale rank, which counts the language, script and
// region, plus one if the family is drawn in the generic family of the text font. A family that the system gave for the
// locale of the text font ranks above every other, because it is the system's choice for that locale.
constexpr uint32_t kSystemFallbackRank = 3 * 2 + 2;
constexpr uint32_t kMaxFallbackRank = kSystemFallbackRank;

// The largest number of questions that a text font records, and the largest number of bytes in the recorded clusters of
// more than one code point. A question past either limit is answered but not recorded.
constexpr uint32_t kMaxRecorded = 16384;
constexpr uint32_t kMaxRecordedBytes = 65536;

// A face of a match order. Its ranges start at `rangeStart` in the ranges of the order.
struct OrderFace {
    PrFontFace face;                    // holds a reference that the order owns; its ranges are null
    uint32_t rangeStart;
    uint32_t family;                    // its family's index in Order::families, or kFallback plus a fallback family's
};

// The bit of OrderFace::family that marks the index of a fallback family.
constexpr uint32_t kFallback = 0x80000000u;

// A face of a fallback family, matched at the style of the text font. It records the OpenType scripts that its font
// declares, how well its family suits the text font, and its place among the faces of the order once a cluster has
// needed it.
struct FallbackFace {
    OrderFace face;
    uint32_t scriptStart;               // the start of its script tags in Order::fallbackScripts
    uint32_t scriptCount;
    uint32_t rank;
    uint32_t index;                     // its index among the faces of the order, or kPrTextMatchNone
    bool privateUse;                    // true if its family serves private-use code points (PrFontFallbackFamily)

    // The locale that the system gave the family for, if `system` (PrFontFallbackFamily).
    PrLocale locale;
    bool system;
};

// The faces that a text font chooses among, as its set matched them.
struct Order {
    RawArray<PrFontFamily> families;       // the list's families, then the set's default family; names are in `names`
    RawArray<PrRawString> names;
    PrFontGeneric generic;                 // the first generic family of the families

    // The faces matched so far: the faces of each family in turn, then those of the fallback families that clusters
    // needed.
    RawArray<OrderFace> faces;

    RawArray<PrFontCodePointRange> ranges; // the ranges of the faces and of the fallback faces
    uint32_t familiesMatched;              // the number of families whose faces are among `faces`
    uint32_t requested;                    // the number of faces of those families, which come first
    uint32_t listed;                       // the number of faces of the list's families, which come first of all

    RawArray<FallbackFace> fallback;
    RawArray<uint32_t> fallbackScripts;
    uint32_t fallbackFamilies;             // the number of fallback families whose faces are among `fallback`
};

// A question about one code point that the text font answered, keyed by its code point and script, and the answer: an
// index into the table, or kPrTextMatchNone.
struct Choice {
    uint64_t key;
    uint32_t answer;
};

// A question about a cluster of more than one code point. Its bytes are in TextFont::clusterText.
struct ClusterChoice {
    uint32_t start;
    uint32_t size;
    PrScript script;
    uint32_t answer;
};

// A text font's palette (PrTextPaletteDesc), copied: the rules' families are views of `names`, and their colors views
// of `colors`.
struct Palette {
    RawArray<PrTextPaletteNode> nodes;
    RawArray<PrTextPaletteValues> values;
    RawArray<PrRawString> names;
    RawArray<PrFontPaletteColor> colors;
};

// The palette of an answer: the family that its font was matched from, and the palette that the text font's palette
// chooses for it, found the first time it is asked for.
struct AnswerPalette {
    PrRawString family;
    bool found;
    bool first;                         // the font's first palette, with no color replaced
    PrFontPalette palette;
    RawArray<PrFontPaletteColor> colors;
};

struct TextFont {
    Atomic<uint32_t> references;
    PrFontSet* set;
    PrFontStyle style;
    PrLocale locale;
    RawArray<PrFontFamily> listed;         // the families of the description; their names are copies in `listedNames`
    RawArray<PrRawString> listedNames;

    Order order;
    uint64_t version;                   // the version of the set when the text font last checked its order
    uint64_t stamp;                     // the latest change that the order may depend on, as of its match

    RawArray<const PrFont*> table;         // the fonts answered with, by answer; each holds a reference
    RawArray<const PrFont*> bases;         // the fonts of the order that they were made from, by answer; each holds one
    uint64_t revision;

    RawArray<PrFontVariation> variations;  // which each font answered with takes, after the values of its face
    Palette palette;
    RawArray<AnswerPalette> palettes;      // by answer

    // The questions answered since the table was last emptied.
    KeyIndex choices;
    RawArray<Choice> chosen;
    HashIndex clusterIndex;
    RawArray<ClusterChoice> clusters;
    RawArray<char> clusterText;
    uint32_t firstAnswer;
    bool firstAsked;
    bool incomplete;                    // true if a question went unrecorded, so a replay cannot vouch for the table

    PrFontMatch* match;                 // scratch
};

// Returns how closely the locale `locale` suits a fallback family made for `madeFor`. Returns zero if they differ in a
// part that `madeFor` sets, or if `madeFor` is zero. Otherwise, returns how many of the language, script and region
// `madeFor` sets.
uint32_t localeRank(PrLocale madeFor, PrLocale locale) {
    PrLanguage language = prLocaleLanguage(madeFor);
    PrScript script = prLocaleScript(madeFor);
    PrRegion region = prLocaleRegion(madeFor);
    if ((language != PrLanguage_None && language != prLocaleLanguage(locale)) ||
            (script != PrScript_Zzzz && script != prLocaleScript(locale)) ||
            (region != PrRegion_None && region != prLocaleRegion(locale)))
        return 0;
    return (language != PrLanguage_None ? 1u : 0u) + (script != PrScript_Zzzz ? 1u : 0u) + (region != PrRegion_None ? 1u : 0u);
}

// Starts an order of the families of the text font, followed by the default family of the set as it is now.
void orderInit(const TextFont& t, Order& o) {
    PrFontFamily fallback = prFontSetDefaultFamily(t.set);
    o.generic = PrFontGeneric_None;
    for (uint32_t i = 0; i <= t.listed.count; ++i) {
        PrFontFamily family = i < t.listed.count ? t.listed.data[i] : fallback;
        o.names.push(prRawStringCopy(family.name));
        if (o.generic == PrFontGeneric_None)
            o.generic = family.generic;
    }
    for (uint32_t i = 0; i <= t.listed.count; ++i) {
        PrFontGeneric generic = i < t.listed.count ? t.listed.data[i].generic : fallback.generic;
        o.families.push(PrFontFamily{prRawStringView(&o.names.data[i]), generic});
    }
}

// Releases what the order holds.
void orderReset(Order& o) {
    for (uint32_t i = 0; i < o.faces.count; ++i)
        prFontRelease(o.faces.data[i].face.font);
    for (uint32_t i = 0; i < o.fallback.count; ++i)
        prFontRelease(o.fallback.data[i].face.face.font);
    stringsReset(&o.names);
    o.families.reset();
    o.faces.reset();
    o.ranges.reset();
    o.fallback.reset();
    o.fallbackScripts.reset();
    o = Order{};
}

// Returns the face of the order, with its ranges in the order.
PrFontFace faceAt(const Order& o, const OrderFace& face) {
    PrFontFace out = face.face;
    out.ranges = out.rangeCount != 0 ? o.ranges.data + face.rangeStart : nullptr;
    return out;
}

// Returns the face of the family `family` (OrderFace::family), with a reference to its font and a copy of its ranges in
// the order.
OrderFace keep(Order& o, const PrFontFace& face, uint32_t family) {
    if (face.font != nullptr)
        prFontRetain(face.font);
    OrderFace kept{face, o.ranges.count, family};
    kept.face.ranges = nullptr;
    if (face.rangeCount != 0)
        o.ranges.append(face.ranges, face.rangeCount);
    return kept;
}

// Matches the faces of the next family of the order, and returns false if every family is matched.
bool matchNextFamily(TextFont& t, Order& o) {
    if (o.familiesMatched == o.families.count)
        return false;
    prFontMatchClear(t.match);
    prFontSetMatch(t.set, o.families.data[o.familiesMatched++], &t.style, t.match);
    for (uint32_t k = 0; k < prFontMatchFaceCount(t.match); ++k)
        o.faces.push(keep(o, prFontMatchFace(t.match, k), o.familiesMatched - 1));
    o.requested = o.faces.count;
    if (o.familiesMatched <= t.listed.count)
        o.listed = o.faces.count;
    prFontMatchClear(t.match);
    return true;
}

// Matches the faces of every family of the order that has not been matched.
void matchFamilies(TextFont& t, Order& o) {
    while (matchNextFamily(t, o)) {
    }
}

// Matches the fallback families that the order has not matched yet, at the style of the text font, and records the
// scripts that each face declares and how well each family suits the text font.
void matchFallback(TextFont& t, Order& o) {
    uint32_t tags[64];
    uint32_t count = prFontSetFallbackCount(t.set);
    for (uint32_t i = o.fallbackFamilies; i < count; ++i) {
        PrFontFallbackFamily family = prFontSetFallbackFamily(t.set, i);
        bool drawnIn = family.generic != PrFontGeneric_None && family.generic == o.generic;
        uint32_t rank = localeRank(family.locale, t.locale) * 2 + (drawnIn ? 1 : 0);
        if (family.system && family.locale == t.locale)
            rank = kSystemFallbackRank;
        prFontMatchClear(t.match);
        prFontSetMatchFallback(t.set, i, &t.style, t.match);
        for (uint32_t k = 0; k < prFontMatchFaceCount(t.match); ++k) {
            PrFontFace matched = prFontMatchFace(t.match, k);
            if (matched.font == nullptr)
                continue;
            FallbackFace face{
                .face = keep(o, matched, kFallback | i),
                .scriptStart = o.fallbackScripts.count,
                .rank = rank,
                .index = kPrTextMatchNone,
                .privateUse = family.privateUse,
                .locale = family.locale,
                .system = family.system,
            };
            uint32_t scripts = prFontScriptTags(matched.font, tags, 64);
            o.fallbackScripts.append(tags, scripts < 64 ? scripts : 64);
            face.scriptCount = o.fallbackScripts.count - face.scriptStart;
            o.fallback.push(face);
        }
    }
    o.fallbackFamilies = count;
    prFontMatchClear(t.match);
}

// Returns true if the fallback face declares the script `script`, or if `script` is not a script of its own (Zzzz,
// Common or Inherited).
bool declares(const Order& o, const FallbackFace& face, PrScript script) {
    if (script == PrScript_Zzzz || script == PrScript_Zyyy || script == PrScript_Zinh)
        return true;
    uint32_t tags[kPrScriptMaxOpenTypeTags];
    uint32_t count = prScriptOpenTypeTags(script, tags);
    for (uint32_t i = 0; i < face.scriptCount; ++i) {
        for (uint32_t k = 0; k < count; ++k) {
            if (o.fallbackScripts.data[face.scriptStart + i] == tags[k])
                return true;
        }
    }
    return false;
}

// Returns the script that a fallback face must declare to set the cluster in the first search. That is `script`, as
// itemization resolved it, if a code point of the cluster is used with it (UAX #24), and otherwise Common, which every
// face declares. Itemization gives a character of no script, such as an arrow, the script of the surrounding text. That
// script says nothing about which faces suit the character, so a face of any script may set it.
PrScript declaredScript(PrStringView cluster, PrScript script) {
    if (script == PrScript_Zzzz || script == PrScript_Zyyy || script == PrScript_Zinh)
        return script;
    for (size_t at = 0; at < cluster.size;) {
        uint32_t codePoint = 0;
        at += prWtf8Decode(cluster, at, &codePoint);
        PrScript scripts[kPrUnicodeMaxScriptExtensions];
        uint32_t count = prUnicodeScriptExtensions(codePoint, scripts);
        for (uint32_t i = 0; i < count; ++i) {
            if (scripts[i] == script)
                return script;
        }
    }
    return PrScript_Zyyy;
}

// The fallback families that a cluster may fall back to.
enum {
    FallbackReach_All,
    FallbackReach_PrivateUse,           // only those that serve private-use code points
    FallbackReach_None,
};
typedef uint8_t FallbackReach;

// Returns the fallback families that the cluster may fall back to. A cluster with a control character falls back to
// none, because the missing glyph of the first available face is its visible mark. A private-use code point means
// whatever the font that sets it says. A cluster with one falls back only to a family whose private-use glyphs follow a
// convention (PrFontFallbackFamily).
FallbackReach fallbackReach(PrStringView cluster) {
    FallbackReach reach = FallbackReach_All;
    for (size_t at = 0; at < cluster.size;) {
        uint32_t codePoint = 0;
        at += prWtf8Decode(cluster, at, &codePoint);
        if (codePoint < 0x20 || (codePoint >= 0x7F && codePoint <= 0x9F))
            return FallbackReach_None;
        if (prUnicodeGeneralCategory(codePoint) == PrUnicodeGeneralCategory_PrivateUse)
            reach = FallbackReach_PrivateUse;
    }
    return reach;
}

// Returns true for a code point that a face does not need a glyph for to serve a cluster. These are the default
// ignorable code points -- among them joiners, variation selectors, zero-width spaces and directional marks -- which
// shaping either consumes or shows nothing of. A cluster of only these code points stays in the first face.
bool isIgnorable(uint32_t codePoint) {
    return (prUnicodeFlags(codePoint) & PrUnicodeFlag_DefaultIgnorable) != 0;
}

// What a face must map to serve a cluster.
enum {
    Coverage_Characters,                // every code point that is not default ignorable (prTextFaceServesCluster)
    Coverage_Sequences,                 // every such code point, and every variation sequence that selects a glyph
};
typedef uint8_t Coverage;

// Returns true if `selector` is a variation selector that selects a glyph for `previous`. It does unless `previous` is
// absent or is a selector itself, or `selector` is an emoji presentation selector. A selector after another is an
// encoding error and is ignored. An emoji presentation selector chooses between color and text faces instead (UTS #51).
bool selectsGlyph(uint32_t previous, uint32_t selector) {
    bool afterSelector = (prUnicodeFlags(previous) & PrUnicodeFlag_VariationSelector) != 0;
    return (prUnicodeFlags(selector) & PrUnicodeFlag_VariationSelector) != 0 && !afterSelector && previous != 0 &&
        selector != 0xfe0e && selector != 0xfe0f;
}

// Returns true if the cluster holds a variation sequence that selects a glyph.
bool holdsSequence(PrStringView cluster) {
    uint32_t previous = 0;
    for (size_t at = 0; at < cluster.size;) {
        uint32_t codePoint = 0;
        at += prWtf8Decode(cluster, at, &codePoint);
        if (selectsGlyph(previous, codePoint))
            return true;
        previous = codePoint;
    }
    return false;
}

// Returns true if the face serves the cluster with the coverage. A face maps a variation sequence if its character map
// lists the sequence, with a glyph of its own or with its base's glyph.
bool covers(const PrFontFace& face, PrStringView cluster, Coverage coverage) {
    if (!prTextFaceServesCluster(&face, cluster))
        return false;
    if (coverage == Coverage_Characters)
        return true;
    uint32_t previous = 0;
    for (size_t at = 0; at < cluster.size;) {
        uint32_t codePoint = 0;
        at += prWtf8Decode(cluster, at, &codePoint);
        if (selectsGlyph(previous, codePoint) &&
                prFontVariationSequenceGlyph(face.font, previous, codePoint).mapping == PrFontSequenceMapping_None)
            return false;
        previous = codePoint;
    }
    return true;
}

// Returns the first requested face that serves the cluster with the coverage, or kPrTextMatchNone. The faces that match
// the presentation of the cluster come first, then the others, each group in the order of the list. The faces of the
// default family are searched only if the list's families have none. A cluster that the list's faces lack then falls
// back to a face that suits the text font, rather than to the default family. The search requests the load of each
// unloaded face that it passes if the ranges of the face hold the first code point of the cluster.
uint32_t requestedFace(TextFont& t, Order& o, PrStringView cluster, uint32_t first, bool emoji, Coverage coverage) {
    matchFamilies(t, o);
    uint32_t searched = o.listed != 0 ? o.listed : o.requested;
    for (uint32_t pass = 0; pass < 2; ++pass) {
        for (uint32_t i = 0; i < searched; ++i) {
            PrFontFace face = faceAt(o, o.faces.data[i]);
            if (face.font == nullptr) {
                if (pass == 0 && face.pending != 0 && prFontFaceInRanges(&face, first))
                    prFontSetRequestLoad(t.set, face.pending);
                continue;
            }
            bool emojiFace = (face.flags & PrFontFaceFlag_Emoji) != 0;
            if ((emojiFace == emoji) == (pass == 0) && covers(face, cluster, coverage))
                return i;
        }
    }
    return kPrTextMatchNone;
}

// Returns the index of the fallback face of the order that serves the cluster with the coverage, or kPrTextMatchNone.
// The first pass looks for a face that declares the cluster's script, and the second for any face that serves the
// cluster. In each pass, color faces come first for an emoji, then the families by how well they suit the text font,
// then in the order of the set. A family that the system gave for the locale of the text font counts as declaring every
// script, because the system chose it for text in that locale, whatever its tables declare.
uint32_t searchFallback(const Order& o, PrStringView cluster, PrScript script, bool emoji, Coverage coverage,
        FallbackReach reach) {
    PrScript declared = declaredScript(cluster, script);
    uint32_t found = kPrTextMatchNone;
    for (uint32_t pass = 0; pass < 2 && found == kPrTextMatchNone; ++pass) {
        for (uint32_t colors = 0; colors < (emoji ? 2u : 1u) && found == kPrTextMatchNone; ++colors) {
            for (uint32_t rank = kMaxFallbackRank + 1; rank-- > 0 && found == kPrTextMatchNone;) {
                for (uint32_t i = 0; i < o.fallback.count; ++i) {
                    const FallbackFace& candidate = o.fallback.data[i];
                    PrFontFace face = faceAt(o, candidate.face);
                    bool color = (face.flags & PrFontFaceFlag_Emoji) != 0;
                    if ((emoji && color != (colors == 0)) || candidate.rank != rank)
                        continue;
                    if (reach == FallbackReach_PrivateUse && !candidate.privateUse)
                        continue;
                    bool chosen = candidate.rank == kSystemFallbackRank;
                    if ((pass == 0 && !chosen && !declares(o, candidate, declared)) || !covers(face, cluster, coverage))
                        continue;
                    found = i;
                    break;
                }
            }
        }
    }
    return found;
}

// Returns the fallback face that serves the cluster with the coverage, or kPrTextMatchNone. The face found joins the
// faces of the order. The text font asks the set's system for a family if no face serves the cluster, or if the face
// that serves it comes from a family that the system gave for another locale. It asks only for a cluster that may fall
// back to any family.
uint32_t fallbackFace(TextFont& t, Order& o, PrStringView cluster, PrScript script, bool emoji, Coverage coverage) {
    FallbackReach reach = fallbackReach(cluster);
    if (reach == FallbackReach_None)
        return kPrTextMatchNone;
    matchFallback(t, o);
    uint32_t found = searchFallback(o, cluster, script, emoji, coverage, reach);
    bool ask = found == kPrTextMatchNone || (o.fallback.data[found].system && o.fallback.data[found].locale != t.locale);
    if (ask && reach == FallbackReach_All && prFontSetRequestFallback(t.set, cluster, t.locale, o.generic)) {
        matchFallback(t, o);
        found = searchFallback(o, cluster, script, emoji, coverage, reach);
    }
    if (found == kPrTextMatchNone)
        return kPrTextMatchNone;
    if (o.fallback.data[found].index == kPrTextMatchNone) {
        matchFamilies(t, o);
        FallbackFace& candidate = o.fallback.data[found];
        candidate.index = o.faces.count;
        OrderFace joined = candidate.face;
        prFontRetain(joined.face.font);
        o.faces.push(joined);
    }
    return o.fallback.data[found].index;
}

// Returns the first available face of the order: the first face of its families whose font has loaded and whose ranges
// hold U+0020, or kPrTextMatchNone. Requests each pending face that it passes whose ranges hold U+0020.
uint32_t firstFace(TextFont& t, Order& o) {
    matchFamilies(t, o);
    for (uint32_t i = 0; i < o.requested; ++i) {
        PrFontFace face = faceAt(o, o.faces.data[i]);
        if (face.font != nullptr && prFontFaceInRanges(&face, ' '))
            return i;
        if (face.font == nullptr && face.pending != 0 && prFontFaceInRanges(&face, ' '))
            prFontSetRequestLoad(t.set, face.pending);
    }
    return kPrTextMatchNone;
}

// Returns the face of the order that sets the cluster, or kPrTextMatchNone (prTextFontMatch). A cluster with a
// variation sequence prefers a face that maps the sequence, among the requested faces and then the fallback faces, to a
// face that maps only its characters.
uint32_t chooseFace(TextFont& t, Order& o, PrStringView cluster, PrScript script) {
    uint32_t first = 0;
    prWtf8Decode(cluster, 0, &first);
    bool emoji = prTextClusterIsEmoji(cluster);
    uint32_t face = kPrTextMatchNone;
    if (holdsSequence(cluster)) {
        face = requestedFace(t, o, cluster, first, emoji, Coverage_Sequences);
        if (face == kPrTextMatchNone)
            face = fallbackFace(t, o, cluster, script, emoji, Coverage_Sequences);
    }
    if (face == kPrTextMatchNone)
        face = requestedFace(t, o, cluster, first, emoji, Coverage_Characters);
    if (face == kPrTextMatchNone)
        face = fallbackFace(t, o, cluster, script, emoji, Coverage_Characters);
    if (face == kPrTextMatchNone) {
        // No face serves the whole cluster: use the face that serves its first code point, or the first available face.
        for (uint32_t i = 0; i < o.requested && face == kPrTextMatchNone; ++i) {
            PrFontFace at = faceAt(o, o.faces.data[i]);
            if (prFontFaceServes(&at, first))
                face = i;
        }
        if (face == kPrTextMatchNone)
            face = firstFace(t, o);
    }
    return face;
}

// Returns the font of the face of the order at `at`, or null for kPrTextMatchNone.
const PrFont* PR_NULLABLE fontAt(const Order& o, uint32_t at) {
    return at != kPrTextMatchNone ? o.faces.data[at].face.font : nullptr;
}

// Returns the index in the table of the font of the face of the order at `at`, adding the font to the table if it is
// new. Returns kPrTextMatchNone for kPrTextMatchNone.
uint32_t answerOf(TextFont& t, uint32_t at) {
    const PrFont* font = fontAt(t.order, at);
    if (font == nullptr)
        return kPrTextMatchNone;
    for (uint32_t i = 0; i < t.bases.count; ++i) {
        if (t.bases.data[i] == font)
            return i;
    }
    prFontRetain(font);
    t.bases.push(font);
    // The family that the font was matched from, by its name, which a generic family takes from the set.
    uint32_t family = t.order.faces.data[at].family;
    PrStringView name{};
    if ((family & kFallback) != 0) {
        name = prFontSetFallbackFamily(t.set, family & ~kFallback).family;
    } else {
        const PrFontFamily& listed = t.order.families.data[family];
        name = listed.generic != PrFontGeneric_None ? prFontSetGenericFamily(t.set, listed.generic) : listed.name;
    }
    t.palettes.push(AnswerPalette{.family = prRawStringCopy(name)});
    if (t.variations.count != 0) {
        PrFontDerivation derivation = prFontDerivationDefault();
        derivation.variations = t.variations.data;
        derivation.variationCount = t.variations.count;
        t.table.push(prFontCreateDerived(font, &derivation));
    } else {
        prFontRetain(font);
        t.table.push(font);
    }
    return t.table.count - 1;
}

// Returns the font of the order that the answer in the table came from, or null for kPrTextMatchNone.
const PrFont* PR_NULLABLE tableFont(const TextFont& t, uint32_t answer) {
    return answer != kPrTextMatchNone ? t.bases.data[answer] : nullptr;
}

uint64_t keyOf(uint32_t codePoint, PrScript script) {
    return uint64_t(codePoint) | uint64_t(script) << 21;
}

uint32_t clusterHash(PrStringView cluster, PrScript script) {
    return uint32_t(prHashBytes(cluster.data, cluster.size, 0x51ed270b27353d0dull + uint64_t(script)));
}

// Returns the recorded question for a cluster of more than one code point, or kHashMissing.
uint32_t findCluster(const TextFont& t, PrStringView cluster, PrScript script) {
    return t.clusterIndex.find(clusterHash(cluster, script), [&](uint32_t i) {
        const ClusterChoice& c = t.clusters.data[i];
        return c.script == script && c.size == cluster.size &&
            prMemEquals(t.clusterText.data + c.start, cluster.data, cluster.size);
    });
}

// Returns true if one more question, of `bytes` more bytes, fits the record. Otherwise, marks the record incomplete.
bool recordFits(TextFont& t, size_t bytes) {
    bool fits = t.chosen.count + t.clusters.count < kMaxRecorded && t.clusterText.count + bytes <= kMaxRecordedBytes;
    t.incomplete = t.incomplete || !fits;
    return fits;
}

// Releases the fonts of the table and forgets every question, because the answers change.
void forgetAnswers(TextFont& t) {
    for (uint32_t i = 0; i < t.table.count; ++i) {
        prFontRelease(t.table.data[i]);
        prFontRelease(t.bases.data[i]);
        prRawStringReset(&t.palettes.data[i].family);
        t.palettes.data[i].colors.reset();
    }
    t.table.clear();
    t.bases.clear();
    t.palettes.clear();
    t.choices.clear();
    t.chosen.clear();
    t.clusterIndex.clear();
    t.clusters.clear();
    t.clusterText.clear();
    t.firstAsked = false;
    t.incomplete = false;
}

// Returns the latest change of the set that may change what the order matched: a change of its families, through their
// bindings, or of the fallback families.
uint64_t dependencyStamp(const TextFont& t) {
    uint64_t stamp = prFontSetFallbackStamp(t.set);
    for (uint32_t i = 0; i < t.order.families.count; ++i) {
        uint64_t family = prFontSetFamilyStamp(t.set, t.order.families.data[i]);
        stamp = family > stamp ? family : stamp;
    }
    return stamp;
}

// Returns true if `fresh` gives every recorded question the same answer as the table.
bool replays(TextFont& t, Order& fresh) {
    if (t.incomplete)
        return false;
    for (uint32_t i = 0; i < t.chosen.count; ++i) {
        const Choice& choice = t.chosen.data[i];
        char bytes[kPrUtf8MaxBytes];
        uint32_t size = prUtf8Encode(uint32_t(choice.key & 0x1fffff), bytes);
        uint32_t at = chooseFace(t, fresh, PrStringView{bytes, size}, PrScript(choice.key >> 21));
        if (fontAt(fresh, at) != tableFont(t, choice.answer))
            return false;
    }
    for (uint32_t i = 0; i < t.clusters.count; ++i) {
        const ClusterChoice& choice = t.clusters.data[i];
        PrStringView cluster{t.clusterText.data + choice.start, choice.size};
        if (fontAt(fresh, chooseFace(t, fresh, cluster, choice.script)) != tableFont(t, choice.answer))
            return false;
    }
    return !t.firstAsked || fontAt(fresh, firstFace(t, fresh)) == tableFont(t, t.firstAnswer);
}

// The deepest that mixes of palettes nest.
constexpr uint32_t kMaxPaletteDepth = 8;

// Returns `color`, straight sRGB, mixed with `other` by `amount` in `space`, the hue the way `hue` takes, with its
// components premultiplied but for the hue.
PrColor mixColors(PrColor color, PrColor other, float amount, PrColorSpace space, PrColorHueMethod hue) {
    const double from[2][3] = {
        {double(color.r), double(color.g), double(color.b)}, {double(other.r), double(other.g), double(other.b)},
    };
    double in[2][3];
    for (uint32_t k = 0; k < 2; ++k)
        prColorConvert(PrColorSpace_Srgb, space, from[k], in[k]);
    double t = double(amount);
    double alphas[2] = {double(color.a), double(other.a)};
    double alpha = alphas[0] + (alphas[1] - alphas[0]) * t;
    uint32_t hued = prColorSpaceHueChannel(space);
    double out[3];
    for (uint32_t c = 0; c < 3; ++c) {
        if (c == hued) {
            double d = in[1][c] - in[0][c];
            if (hue == PrColorHueMethod_Shorter)
                d = d > 180 ? d - 360 : d < -180 ? d + 360 : d;
            else if (hue == PrColorHueMethod_Longer)
                d = d > 0 && d < 180 ? d - 360 : d > -180 && d <= 0 ? d + 360 : d;
            else if (hue == PrColorHueMethod_Increasing)
                d = d < 0 ? d + 360 : d;
            else
                d = d > 0 ? d - 360 : d;
            out[c] = prColorHue(in[0][c] + d * t);
            continue;
        }
        double a = in[0][c] * alphas[0];
        double b = in[1][c] * alphas[1];
        out[c] = alpha > 0 ? (a + (b - a) * t) / alpha : in[0][c] + (in[1][c] - in[0][c]) * t;
    }
    double srgb[3];
    prColorConvert(space, PrColorSpace_Srgb, out, srgb);
    return PrColor{float(srgb[0]), float(srgb[1]), float(srgb[2]), float(alpha)};
}

// Finds the palette that node `node` of the text font's palette chooses for `font`, matched from `family`: writes its
// index to `index`, and the colors that replace its entries to `colors`, each for an entry that the font has.
void choosePalette(const TextFont& t, uint32_t node, const PrFont* font, PrStringView family, uint32_t depth,
        uint32_t* index, RawArray<PrFontPaletteColor>& colors) {
    *index = 0;
    const Palette& p = t.palette;
    if (node >= p.nodes.count || depth > kMaxPaletteDepth)
        return;
    const PrTextPaletteNode& n = p.nodes.data[node];
    uint32_t entries = prFontPaletteEntryCount(font);
    auto base = [&](PrTextPaletteKind kind, uint32_t palette) {
        if (kind == PrTextPaletteKind_Light)
            return prFontPaletteSelect(font, PrFontPaletteFlag_Light);
        if (kind == PrTextPaletteKind_Dark)
            return prFontPaletteSelect(font, PrFontPaletteFlag_Dark);
        return kind == PrTextPaletteKind_Index ? palette : 0u;
    };
    switch (n.kind) {
        case PrTextPaletteKind_Values:
            for (uint32_t i = n.first; i < n.first + n.count && i < p.values.count; ++i) {
                const PrTextPaletteValues& v = p.values.data[i];
                if (!prAsciiEqualsFold(v.family, family))
                    continue;
                *index = base(v.base, v.index);
                for (uint32_t k = 0; k < v.colorCount; ++k) {
                    if (v.colors[k].index < entries)
                        colors.push(v.colors[k]);
                }
                return;
            }
            return;
        case PrTextPaletteKind_Mix: {
            uint32_t indices[2] = {};
            RawArray<PrFontPaletteColor> sides[2];
            choosePalette(t, n.first, font, family, depth + 1, &indices[0], sides[0]);
            choosePalette(t, n.count, font, family, depth + 1, &indices[1], sides[1]);
            PrFontPalette palettes[2];
            for (uint32_t k = 0; k < 2; ++k)
                palettes[k] = PrFontPalette{indices[k], sides[k].data, sides[k].count};
            // Each entry of the font's palettes, mixed.
            for (uint32_t e = 0; e < entries; ++e) {
                PrColor a = prFontPaletteEntry(font, &palettes[0], e);
                PrColor b = prFontPaletteEntry(font, &palettes[1], e);
                colors.push(PrFontPaletteColor{e, mixColors(a, b, n.amount, n.space, n.hue)});
            }
            sides[0].reset();
            sides[1].reset();
            return;
        }
        default:
            *index = base(n.kind, n.first);
            return;
    }
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrTextFont : TextFont {};

PrTextFont* prTextFontCreate(const PrTextFontDesc* desc) {
    PrTextFont* t = allocZeroed<PrTextFont>();
    t->references.storeRelaxed(1);
    t->set = desc->set;
    t->style = desc->style;
    t->locale = desc->locale;
    t->revision = 1;
    t->match = prFontMatchCreate();
    if (desc->variationCount != 0)
        t->variations.append(desc->variations, desc->variationCount);
    if (desc->palette != nullptr && desc->palette->nodeCount != 0) {
        const PrTextPaletteDesc& d = *desc->palette;
        Palette& p = t->palette;
        p.nodes.append(d.nodes, d.nodeCount);
        // The rules' families and colors are copied first, and viewed once their arrays no longer grow.
        for (uint32_t i = 0; i < d.valueCount; ++i) {
            p.names.push(prRawStringCopy(d.values[i].family));
            if (d.values[i].colorCount != 0)
                p.colors.append(d.values[i].colors, d.values[i].colorCount);
        }
        uint32_t color = 0;
        for (uint32_t i = 0; i < d.valueCount; ++i) {
            PrTextPaletteValues v = d.values[i];
            v.family = prRawStringView(&p.names.data[i]);
            v.colors = v.colorCount != 0 ? p.colors.data + color : nullptr;
            color += v.colorCount;
            p.values.push(v);
        }
    }
    for (uint32_t i = 0; i < desc->familyCount; ++i)
        t->listedNames.push(prRawStringCopy(desc->families[i].name));
    for (uint32_t i = 0; i < desc->familyCount; ++i)
        t->listed.push(PrFontFamily{prRawStringView(&t->listedNames.data[i]), desc->families[i].generic});
    orderInit(*t, t->order);
    t->version = prFontSetVersion(desc->set);
    t->stamp = dependencyStamp(*t);
    return t;
}

void prTextFontRetain(PrTextFont* font) {
    font->references.fetchAdd(1);
}

void prTextFontRelease(PrTextFont* PR_NULLABLE font) {
    if (font == nullptr || font->references.fetchSub(1) != 1)
        return;
    forgetAnswers(*font);
    orderReset(font->order);
    stringsReset(&font->listedNames);
    font->listed.reset();
    font->table.reset();
    font->bases.reset();
    font->palettes.reset();
    font->variations.reset();
    font->palette.nodes.reset();
    font->palette.values.reset();
    stringsReset(&font->palette.names);
    font->palette.colors.reset();
    font->choices.reset();
    font->chosen.reset();
    font->clusterIndex.reset();
    font->clusters.reset();
    font->clusterText.reset();
    prFontMatchDestroy(font->match);
    prMemoryFree(font);
}

PrFontSet* prTextFontSet(const PrTextFont* font) {
    return font->set;
}

PrFontStyle prTextFontStyle(const PrTextFont* font) {
    return font->style;
}

PrLocale prTextFontLocale(const PrTextFont* font) {
    return font->locale;
}

uint32_t prTextFontMatch(PrTextFont* font, PrStringView cluster, PrScript script) {
    uint32_t first = 0;
    size_t firstSize = prWtf8Decode(cluster, 0, &first);
    if (firstSize == cluster.size) {
        uint64_t key = keyOf(first, script);
        uint32_t at = font->choices.find(key, [&](uint32_t i) { return font->chosen.data[i].key; });
        if (at != kHashMissing)
            return font->chosen.data[at].answer;
        uint32_t answer = answerOf(*font, chooseFace(*font, font->order, cluster, script));
        if (recordFits(*font, 0)) {
            font->choices.insert(key, font->chosen.count);
            font->chosen.push(Choice{key, answer});
        }
        return answer;
    }
    uint32_t at = findCluster(*font, cluster, script);
    if (at != kHashMissing)
        return font->clusters.data[at].answer;
    uint32_t answer = answerOf(*font, chooseFace(*font, font->order, cluster, script));
    if (recordFits(*font, cluster.size)) {
        font->clusterIndex.insert(clusterHash(cluster, script), font->clusters.count);
        font->clusters.push(ClusterChoice{font->clusterText.count, uint32_t(cluster.size), script, answer});
        font->clusterText.append(cluster.data, uint32_t(cluster.size));
    }
    return answer;
}

uint32_t prTextFontMatchCount(const PrTextFont* font) {
    return font->table.count;
}

const PrFont* prTextFontMatchedFont(const PrTextFont* font, uint32_t index) {
    PR_ASSERT(index < font->table.count);
    return font->table.data[index];
}

const PrFontPalette* PR_NULLABLE prTextFontMatchedPalette(PrTextFont* font, uint32_t index) {
    PR_ASSERT(index < font->table.count);
    AnswerPalette& answer = font->palettes.data[index];
    if (!answer.found) {
        answer.found = true;
        uint32_t palette = 0;
        if (font->palette.nodes.count != 0) {
            choosePalette(*font, 0, font->table.data[index], prRawStringView(&answer.family), 0, &palette,
                answer.colors);
        }
        answer.first = palette == 0 && answer.colors.count == 0;
        answer.palette = PrFontPalette{palette, answer.colors.data, answer.colors.count};
    }
    return answer.first ? nullptr : &answer.palette;
}

uint32_t prTextFontFirst(PrTextFont* font) {
    if (!font->firstAsked) {
        font->firstAnswer = answerOf(*font, firstFace(*font, font->order));
        font->firstAsked = true;
    }
    return font->firstAnswer;
}

bool prTextFontAdvance(PrTextFont* font, uint32_t codePoint, PrScript script, PrTextAxis axis, float* advance) {
    char bytes[4];
    size_t size = prUtf8Encode(codePoint, bytes);
    uint32_t match = prTextFontMatch(font, PrStringView{bytes, size}, script);
    if (match == kPrTextMatchNone)
        return false;
    const PrFont* face = prTextFontMatchedFont(font, match);
    uint16_t glyph = prFontCodePointGlyph(face, codePoint);
    if (glyph == 0)
        return false;
    *advance = axis == PrTextAxis_Vertical ? prFontGlyphVerticalAdvance(face, glyph) : prFontGlyphAdvance(face, glyph, 0);
    return true;
}

bool prTextFontUpdate(PrTextFont* font) {
    uint64_t version = prFontSetVersion(font->set);
    if (version == font->version)
        return false;
    font->version = version;
    uint64_t stamp = dependencyStamp(*font);
    if (stamp <= font->stamp)
        return false;
    font->stamp = stamp;
    // Matches the order afresh, and asks it again every question answered so far. If the default family changed, the
    // fresh order uses the new one.
    Order fresh{};
    orderInit(*font, fresh);
    bool same = replays(*font, fresh);
    orderReset(font->order);
    font->order = fresh;
    if (same)
        return false;
    forgetAnswers(*font);
    ++font->revision;
    return true;
}

uint64_t prTextFontRevision(const PrTextFont* font) {
    return font->revision;
}

bool prTextFaceServesCluster(const PrFontFace* face, PrStringView cluster) {
    for (size_t at = 0; at < cluster.size;) {
        uint32_t codePoint = 0;
        at += prWtf8Decode(cluster, at, &codePoint);
        if (!isIgnorable(codePoint) && !prFontFaceServes(face, codePoint))
            return false;
    }
    return true;
}

bool prTextClusterIsEmoji(PrStringView cluster) {
    uint32_t first = 0;
    prWtf8Decode(cluster, 0, &first);
    bool emoji = (prUnicodeFlags(first) & PrUnicodeFlag_EmojiPresentation) != 0;
    for (size_t at = 0; at < cluster.size;) {
        uint32_t codePoint = 0;
        at += prWtf8Decode(cluster, at, &codePoint);
        if (codePoint == 0xfe0f)
            emoji = true;
        else if (codePoint == 0xfe0e)
            emoji = false;
    }
    return emoji;
}
