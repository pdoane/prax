// A plan: the lookups that shape text of one script, language and direction with one set of features, in order, at a
// font's variation instance.
//
// Finding the lookups reads much of a font's tables, so a font keeps the plans that it shaped with. A plan also caches
// what its lookups do to each glyph, which is what makes them fast: most glyphs start none of them.

#pragma once

#include "pr/alloc.h"
#include "pr/base.h"
#include "pr/integer.h"
#include "pr/locale.h"
#include "pr/raw_array.h"
#include "pr/text.h"

#include "text/backends/builtin/src/ot_face.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct OtShape;

// A feature that a plan asks of its font.
struct OtFeature {
    uint32_t tag;
    uint32_t value;
    bool isWhole;           // over the whole run, or over a range of it that the run gives
};

// The rules beyond those of the font that a script needs.
enum {
    OtScriptRules_None,
    OtScriptRules_Arabic,           // cursive joining
    OtScriptRules_Hangul,           // syllables composed or decomposed to what the font has
    OtScriptRules_Hebrew,           // presentation forms for a font that does not position marks
    OtScriptRules_Thai,             // Thai and Lao vowels that split in two

    // Syllables, whose glyphs are reordered, by the shaping engine that the script's fonts are made for.
    OtScriptRules_Universal,
    OtScriptRules_Indic,
    OtScriptRules_Khmer,
    OtScriptRules_Myanmar,
};
typedef uint8_t OtScriptRules;

// Returns true if the rules are of syllables.
inline bool otRulesAreSyllabic(OtScriptRules rules) {
    return rules >= OtScriptRules_Universal;
}

// The forms of a cursive letter, each of which has a feature that the letters in the form take.
enum {
    OtForm_Isolated,
    OtForm_Final,
    OtForm_Final2,
    OtForm_Final3,
    OtForm_Medial,
    OtForm_Medial2,
    OtForm_Initial,
    OtForm_None,
    OtForm_Count = OtForm_None,

    // The pieces of a sign that stretches.
    OtForm_StretchFixed,
    OtForm_StretchRepeated,
};
typedef uint8_t OtForm;

// The jamo of a syllable, each of which has a feature.
enum {
    OtJamo_Leading,
    OtJamo_Vowel,
    OtJamo_Trailing,
    OtJamo_None,
    OtJamo_Count = OtJamo_None,
};
typedef uint8_t OtJamo;

// The features of a part of a syllable, which the rules of the script choose.
enum {
    OtPart_Repha,           // rphf
    OtPart_Prebase,         // pref
    OtPart_Below,           // blwf
    OtPart_Above,           // abvf
    OtPart_Half,            // half
    OtPart_Post,            // pstf
    OtPart_Vattu,           // vatu
    OtPart_AfterPrebase,    // cfar
    OtPart_Initial,         // init
    OtPart_Count,
};
typedef uint8_t OtPart;

// What the rules of a script do between the lookups of GSUB, which see what the lookups before did.
enum {
    OtPause_Stretch,        // the glyphs that stch made of one are the pieces of a sign that stretches
    OtPause_Forget,         // the glyphs are no longer marked as substituted
    OtPause_Repha,          // the glyphs that rphf made are rephas. Then the marks are forgotten
    OtPause_Prebase,        // the glyphs that pref made go before the base
    OtPause_Reorder,
    OtPause_ReorderFinal,   // the glyphs that depend on the forms that the consonants took are moved to their places
};
typedef uint8_t OtPause;

// The bit of a mask that every glyph has, for the features that apply to the whole of a run.
constexpr uint32_t kOtMaskAll = 1u << 31;

// Returns the bit in OtPlanGlyph::lookups of the lookup or subtable `index` of those that a table applies.
inline uint64_t otLookupBit(uint32_t index) {
    return uint64_t(1) << index % kOtLookupBits;
}

// Returns the first lookup from `from` on whose bit `lookups` has, or UINT32_MAX for none. It may be past the last
// lookup.
inline uint32_t otNextLookup(uint64_t lookups, uint32_t from) {
    uint32_t shift = from % kOtLookupBits;
    uint64_t ahead = shift != 0 ? lookups >> shift | lookups << (kOtLookupBits - shift) : lookups;
    return ahead != 0 ? from + prU64LowestBit(ahead) : UINT32_MAX;
}

// What a kerning lookup or the kern table does to a pair of glyphs.
struct OtPairValue {
    uint32_t pair;          // the first glyph in the high bits
    int32_t advance;        // added to the advance between the two
    int32_t offset : 31;    // added to the x offset of the first
    uint32_t isFound : 1;   // the lookup has a value for the pair, which may be zero
};

// A cache of what pairs of glyphs do, by a hash of the pair. A pair may be in any entry of a set of four, and is most
// often in the first that the hash gives it. A zeroed entry is of the pair of glyph 0 with itself, which nothing moves.
constexpr uint32_t kOtPairCacheBits = 10;
struct OtPairCache {
    OtPairValue entries[1u << kOtPairCacheBits];
};

// Returns the cache at `*cache`, made on its first use.
inline OtPairCache* otPairCache(OtPairCache* PR_NULLABLE* PR_NONNULL cache) {
    if (*cache == nullptr)
        *cache = allocZeroed<OtPairCache>();
    return *cache;
}

// Returns the entry of two glyphs, which `read(first, second)` returns if the cache does not hold it.
template <typename Read>
inline OtPairValue otPairFind(OtPairCache* cache, uint16_t first, uint16_t second, Read read) {
    uint32_t pair = uint32_t(first) << 16 | second;
    uint32_t slot = (pair * 0x9e3779b1u) >> (32 - kOtPairCacheBits);
    if (cache->entries[slot].pair == pair)
        return cache->entries[slot];
    // A new pair takes an empty entry of its set, or else the place of the first.
    uint32_t to = slot;
    for (uint32_t k = 1; k < 4; ++k) {
        const OtPairValue& other = cache->entries[slot ^ k];
        if (other.pair == pair)
            return other;
        if (other.pair == 0 && cache->entries[to].pair != 0)
            to = slot ^ k;
    }
    cache->entries[to] = read(first, second);
    return cache->entries[to];
}

// A lookup of a plan.
struct OtPlanLookup {
    OtLookup* lookup;
    OtPairCache* PR_NULLABLE pairs;     // for a lookup that only kerns: its cache, made on its first use
    uint64_t bit;                       // its bit in OtPlanGlyph::lookups
    uint32_t mask;                      // the glyphs that it applies to: those whose mask has one of these bits
    uint16_t index;
    bool skipsJoiner;                   // it matches past a zero width joiner
    bool skipsNonJoiner;                // its context matches past a zero width non-joiner
    bool isSyllabic;                    // it matches glyphs of one syllable only
    bool isRandom;                      // it chooses among alternates at random
};

// What the lookups of a plan do to a glyph.
struct OtPlanGlyph {
    // By table: the lookups that may start at the glyph. A plan with more lookups than bits shares them. The subtables
    // of morx stand for the lookups of GSUB in a plan that applies them, and those of the plan's kerns come after the
    // lookups of GPOS.
    uint64_t lookups[OtLayout_Count];
    int32_t advance;                    // along the line, in font units
    OtGlyphFlags flags;
    bool isKnown;
    uint8_t consonantPlace;             // the OtPlace of the glyph as an Indic consonant, or zero until it is found
};

// The bits of a mask that a feature has, which hold its value for the glyph.
struct OtFeatureBits {
    uint32_t mask;
    uint32_t shift;
};

// The mask of a feature of a part of a syllable, zero if the font lacks it, and its lookups in GSUB.
struct OtPlanPart {
    uint32_t mask;
    uint32_t firstLookup;
    uint32_t lookupCount;
};

// A pause before a lookup of GSUB, which may be the end of them.
struct OtPlanPause {
    uint32_t lookup;
    OtPause kind;
};

// What a plan was made for.
struct OtPlanKey {
    PrScript script;
    PrLocale locale;
    PrTextDirection direction;          // the direction of the glyphs as the lookups see them
    PrTextAxis axis;
    const OtFeature* PR_NULLABLE features;
    uint32_t featureCount;
};

// How a font shapes the runs of a key: the lookups that apply, in order, and to which glyphs.
struct OtPlan {
    OtPlanKey key;
    uint64_t used;                      // when the plan was last used, by the clock of its font
    RawArray<OtFeature> features;       // the features that the key points to
    RawArray<OtPlanLookup> lookups[OtLayout_Count];
    uint64_t startingLookups;           // the bits of the lookups of GPOS that read the starts of a run. Those that
                                        // kern read every glyph
    RawArray<OtPlanPause> pauses;       // in the order of their lookups
    RawArray<OtFeatureBits> bits;       // by feature of the key: its bits, or none if every glyph has its value
    RawArray<OtPlanGlyph*> pages;       // by glyph / kOtPageSize
    OtScriptRules rules;
    bool isCursive;                     // the letters of the script join
    bool isOldIndic;                    // the font has the lookups of the Indic scripts' first specification
    bool hasVerticalForms;              // the font has the feature vert
    bool hasMarkPositioning;            // the font has the feature mark
    bool hasPositioning;                // the lookups of GPOS apply
    bool hasScript;                     // GSUB has the script, and not only a default
    uint32_t wholeMask;                 // the mask that every glyph starts with
    uint32_t mirroredMask;              // rtlm
    uint32_t fractionMask;              // frac
    uint32_t numeratorMask;             // numr
    uint32_t denominatorMask;           // dnom
    uint32_t formMasks[OtForm_Count + 1];
    uint32_t jamoMasks[OtJamo_Count + 1];
    OtPlanPart parts[OtPart_Count];
    uint32_t contextualMask;            // calt, if it has bits of its own
    uint32_t kernMask;                  // kern
    OtPairCache* PR_NULLABLE kernPairs; // the cache of the pairs of `kerns`

    // Apple's tables. The face's subtables of morx apply in place of the lookups of GSUB if there are any flags.
    RawArray<uint32_t> chainFlags;              // by chain of morx: the flags of its subtables that apply to the whole
                                                // run
    const RawArray<AatKern>* PR_NULLABLE kerns; // the subtables of kerx, or of kern, that apply
    bool hasMorphs;

    bool placesMarks;                   // the shaper places the marks, as the font does not
    bool losesMarks;                    // a mark takes no space
    bool losesMarksFirst;               // and does not before positioning, which may then widen it
    bool hangsMarks;                    // a mark that loses its advance is drawn over the glyph before it
};

// The state of a font: its instance of the face, and its plans.
struct OtFont {
    const PrFont* font;
    RawArray<int16_t> coordinates;      // by axis: the normalized coordinate, as F2DOT14. Empty at the default instance
    float unitsPerEm;
    float advanceScale;                 // from the font's advances in ems, which its size-adjust scales, to font units
    RawArray<OtPlan*> plans;
    uint64_t clock;
};

// Opens the state of `font` into `out`, which is zeroed, or frees what it holds.
void otFontOpen(const PrFont* font, OtFont* out);
void otFontReset(OtFont* font);

// Returns the plan for `key`, made on its first use. It stays valid until the next call.
OtPlan* otFontPlan(OtFont* font, OtFace* face, const OtPlanKey& key);

// Reads what the plan's lookups do to a glyph for the first time.
const OtPlanGlyph& otPlanReadGlyph(OtPlan* plan, const OtFont* font, const OtFace* face, uint16_t glyph);

// Returns what the plan's lookups do to a glyph.
inline const OtPlanGlyph& otPlanGlyph(OtPlan* plan, const OtFont* font, const OtFace* face, uint16_t glyph) {
    const OtPlanGlyph* page = plan->pages.data[glyph / kOtPageSize];
    if (page != nullptr && page[glyph % kOtPageSize].isKnown)
        return page[glyph % kOtPageSize];
    return otPlanReadGlyph(plan, font, face, glyph);
}

// Returns the change that a variation index table or a device table at `table` makes to a value, in font units.
int32_t otFontDelta(const OtFont* font, const OtFace* face, OtTable table);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
