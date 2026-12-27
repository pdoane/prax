// Making plans: the features that shaping applies, and the lookups that a font gives them.

#include "text/backends/builtin/src/ot_plan.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/sort.h"

#include "text/backends/builtin/src/aat_morph.h"
#include "text/backends/builtin/src/ot_arabic.h"

namespace pr_impl {

namespace {

// The plans that a font keeps. The least recently used is freed for a new one.
constexpr uint32_t kMaxPlans = 16;

// The most bits of a mask that one feature takes, for the value that chooses its alternate.
constexpr uint32_t kFeatureMaxBits = 8;

// The bits of a mask that features may take. The last is kOtMaskAll.
constexpr uint32_t kMaskFeatureBits = 31;

constexpr uint16_t kFeatureNone = 0xffff;

constexpr uint32_t kDefaultScript = PR_FONT_TAG('D', 'F', 'L', 'T');
constexpr uint32_t kDefaultLanguage = PR_FONT_TAG('d', 'f', 'l', 't');
constexpr uint32_t kLatinScript = PR_FONT_TAG('l', 'a', 't', 'n');

// How a feature is applied.
enum {
    FeatureFlag_Whole = 1u << 0,            // to every glyph, or to those that the shaper or a range of the run picks
    FeatureFlag_SeesJoiner = 1u << 1,       // its lookups do not match past a zero width joiner
    FeatureFlag_Random = 1u << 2,           // it chooses among alternates at random
    FeatureFlag_AnyScript = 1u << 3,        // it applies where the font has it for any script
    FeatureFlag_Fallback = 1u << 4,         // it takes a mask even if the layout tables lack it
    FeatureFlag_SeesNonJoiner = 1u << 5,    // its context does not match past a zero width non-joiner
    FeatureFlag_Syllabic = 1u << 6,         // its lookups match glyphs of one syllable only
};
typedef uint8_t FeatureFlags;

// A feature to apply.
struct Request {
    uint32_t tag;
    uint32_t maxValue;          // the largest value that a glyph gives the feature
    uint32_t value;             // the value that every glyph starts with
    uint32_t stage;             // its lookups in GSUB run after those of the stages before
    FeatureFlags flags;
};

// A pause after the lookups of a stage.
struct RequestedPause {
    uint32_t stage;
    OtPause kind;
};

// The features to apply, and the stage that the next one is in.
struct Requests {
    RawArray<Request> items;
    RawArray<RequestedPause> pauses;
    uint32_t stage;

    void add(uint32_t tag, FeatureFlags flags = 0, uint32_t value = 1) {
        bool whole = (flags & FeatureFlag_Whole) != 0;
        items.push(Request{.tag = tag, .maxValue = value, .value = whole ? value : 0, .stage = stage, .flags = flags});
    }
    void addWhole(uint32_t tag, FeatureFlags flags = 0) { add(tag, flags | FeatureFlag_Whole); }
    void nextStage() { ++stage; }
    void pause(OtPause kind) { pauses.push(RequestedPause{.stage = stage++, .kind = kind}); }
};

// The part of a layout table that applies to a script and language: a language system, and the features that the
// variations of the table replace.
struct System {
    const OtLayoutTable* layout;
    uint32_t script;            // the tag of the script that was found, or zero
    bool isFound;               // the script is the text's, and not a default
    OtTable table;              // the language system
    OtTable replacements;       // the FeatureTableSubstitution of the font's instance, empty for none
};

// The bits of a mask that a feature has.
struct FeatureBits {
    uint32_t tag;
    uint32_t mask;
    uint32_t shift;
};

OtTable findScript(OtTable scripts, uint32_t tag) {
    uint16_t count = scripts.uint16At(0);
    for (uint32_t i = 0; i < count; ++i) {
        if (scripts.uint32At(2 + i * 6) == tag)
            return scripts.follow16(2 + i * 6 + 4);
    }
    return OtTable{};
}

// Returns the feature substitutions of the first record whose conditions the font's instance meets.
OtTable findReplacements(const OtFont* font, OtTable variations) {
    uint32_t count = variations.uint32At(4);
    for (uint64_t i = 0; i < count && 8 + i * 8 < variations.size; ++i) {
        OtTable conditions = variations.follow32(8 + i * 8);
        bool isMet = true;
        for (uint32_t k = 0; k < conditions.uint16At(0) && isMet; ++k) {
            OtTable condition = conditions.follow32(2 + uint64_t(k) * 4);
            uint16_t axis = condition.uint16At(2);
            int16_t coordinate = axis < font->coordinates.count ? font->coordinates.data[axis] : int16_t(0);
            isMet =
                condition.uint16At(0) == 1 && condition.int16At(4) <= coordinate && coordinate <= condition.int16At(6);
        }
        if (isMet)
            return variations.follow32(8 + i * 8 + 4);
    }
    return OtTable{};
}

System openSystem(const OtFont* font, const OtLayoutTable& layout, const OtPlanKey& key) {
    System system{.layout = &layout};
    uint32_t tags[kPrScriptMaxOpenTypeTags + 3];
    uint32_t scriptCount = key.script != PrScript_Zzzz ? prScriptOpenTypeTags(key.script, tags) : 0;
    uint32_t tagCount = scriptCount;
    // Fonts that support a script without a table of its own for it put its lookups in any of these.
    tags[tagCount++] = kDefaultScript;
    tags[tagCount++] = kDefaultLanguage;
    tags[tagCount++] = kLatinScript;
    OtTable script{};
    for (uint32_t i = 0; i < tagCount && script.size == 0; ++i) {
        script = findScript(layout.scripts, tags[i]);
        if (script.size != 0) {
            system.script = tags[i];
            system.isFound = i < scriptCount;
        }
    }
    constexpr uint32_t kMaxLanguages = 4;
    uint32_t languages[kMaxLanguages + 1];
    uint32_t languageCount = 0;
    if (key.locale != 0) {
        languageCount = prLocaleOpenTypeLanguages(key.locale, languages, kMaxLanguages);
        languageCount = languageCount < kMaxLanguages ? languageCount : kMaxLanguages;
    }
    languages[languageCount++] = kDefaultLanguage;
    for (uint32_t i = 0; i < languageCount && system.table.size == 0; ++i) {
        for (uint32_t k = 0; k < script.uint16At(2) && system.table.size == 0; ++k) {
            if (script.uint32At(4 + k * 6) == languages[i])
                system.table = script.follow16(4 + k * 6 + 4);
        }
    }
    if (system.table.size == 0)
        system.table = script.follow16(0);
    system.replacements = findReplacements(font, layout.variations);
    return system;
}

uint32_t featureTag(const System& system, uint16_t feature) {
    if (feature >= system.layout->features.uint16At(0))
        return 0;
    return system.layout->features.uint32At(2 + uint64_t(feature) * 6);
}

// Returns the index of the feature `tag` of the language system, or kFeatureNone.
uint16_t findFeature(const System& system, uint32_t tag) {
    uint16_t count = system.table.uint16At(4);
    for (uint32_t i = 0; i < count; ++i) {
        uint16_t feature = system.table.uint16At(6 + i * 2);
        if (featureTag(system, feature) == tag)
            return feature;
    }
    return kFeatureNone;
}

// Returns the index of the first feature `tag` of any language system, or kFeatureNone.
uint16_t findFeatureAnywhere(const System& system, uint32_t tag) {
    uint16_t count = system.layout->features.uint16At(0);
    for (uint16_t i = 0; i < count; ++i) {
        if (featureTag(system, i) == tag)
            return i;
    }
    return kFeatureNone;
}

// Appends the lookups of a feature that apply to the glyphs of `mask`.
void appendLookups(OtFace* face, OtLayout layout, const System& system, uint16_t feature, uint32_t mask,
        FeatureFlags flags, RawArray<OtPlanLookup>& out) {
    if (feature >= system.layout->features.uint16At(0))
        return;
    OtTable table = system.layout->features.follow16(2 + uint64_t(feature) * 6 + 4);
    uint16_t replacementCount = system.replacements.uint16At(4);
    for (uint32_t i = 0; i < replacementCount; ++i) {
        if (system.replacements.uint16At(6 + i * 6) == feature)
            table = system.replacements.follow32(6 + i * 6 + 2);
    }
    uint16_t count = table.uint16At(2);
    for (uint32_t i = 0; i < count && 4 + i * 2 < table.size; ++i) {
        uint16_t index = table.uint16At(4 + i * 2);
        OtLookup* lookup = otFaceLookup(face, layout, index);
        if (lookup == nullptr || lookup->subtableCount == 0)
            continue;
        out.push(OtPlanLookup{
            .lookup = lookup,
            .mask = mask,
            .index = index,
            .skipsJoiner = (flags & FeatureFlag_SeesJoiner) == 0,
            .skipsNonJoiner = (flags & FeatureFlag_SeesNonJoiner) == 0,
            .isSyllabic = (flags & FeatureFlag_Syllabic) != 0,
            .isRandom = (flags & FeatureFlag_Random) != 0,
        });
    }
}

// Puts the lookups from `start` on in the order of their indices, which is the order that they apply in, and merges
// those of several features.
void sortLookups(RawArray<OtPlanLookup>& lookups, uint32_t start) {
    if (lookups.count - start < 2)
        return;
    stableSortItems(Span<OtPlanLookup>(lookups.data + start, lookups.count - start),
        [](const OtPlanLookup& a, const OtPlanLookup& b) { return a.index < b.index; });
    uint32_t kept = start;
    for (uint32_t i = start + 1; i < lookups.count; ++i) {
        OtPlanLookup& last = lookups.data[kept];
        const OtPlanLookup& next = lookups.data[i];
        if (next.index != last.index) {
            lookups.data[++kept] = next;
            continue;
        }
        last.mask |= next.mask;
        last.skipsJoiner = last.skipsJoiner && next.skipsJoiner;
        last.skipsNonJoiner = last.skipsNonJoiner && next.skipsNonJoiner;
    }
    lookups.count = kept + 1;
}

// Returns the rules that a script needs, for a font that has the script `found` of its tags, or zero for none of them.
OtScriptRules rulesOf(PrScript script, PrTextAxis axis, uint32_t found) {
    switch (script) {
        case PrScript_Arab:
            return axis == PrTextAxis_Horizontal ? OtScriptRules_Arabic : OtScriptRules_None;
        case PrScript_Syrc:
            return axis == PrTextAxis_Horizontal && found != kDefaultScript ? OtScriptRules_Arabic : OtScriptRules_None;
        case PrScript_Hang:
            return OtScriptRules_Hangul;
        case PrScript_Hebr:
            return OtScriptRules_Hebrew;
        case PrScript_Thai:
        case PrScript_Laoo:
            return OtScriptRules_Thai;
        case PrScript_Khmr:
            return OtScriptRules_Khmer;
        default:
            break;
    }
    // A font that has lookups for the other scripts only under a default expects no rules but its own.
    if (found == kDefaultScript || found == kLatinScript)
        return OtScriptRules_None;
    switch (script) {
        case PrScript_Mymr:
            // The tag from before Myanmar had shaping rules is for fonts that expect none.
            return found == PR_FONT_TAG('m', 'y', 'm', 'r') ? OtScriptRules_None : OtScriptRules_Myanmar;
        case PrScript_Beng: case PrScript_Deva: case PrScript_Gujr: case PrScript_Guru: case PrScript_Knda:
        case PrScript_Mlym: case PrScript_Orya: case PrScript_Taml: case PrScript_Telu:
            // The third tag of each script, as dev3, is for fonts made for the Universal Shaping Engine.
            return (found & 0xff) == '3' ? OtScriptRules_Universal : OtScriptRules_Indic;
        // The scripts of the Universal Shaping Engine.
        case PrScript_Adlm: case PrScript_Ahom: case PrScript_Bali: case PrScript_Batk: case PrScript_Bhks:
        case PrScript_Brah: case PrScript_Bugi: case PrScript_Buhd: case PrScript_Cakm: case PrScript_Cham:
        case PrScript_Chrs: case PrScript_Cpmn: case PrScript_Diak: case PrScript_Dogr: case PrScript_Dupl:
        case PrScript_Egyp: case PrScript_Elym: case PrScript_Gara: case PrScript_Gong: case PrScript_Gonm:
        case PrScript_Gran: case PrScript_Gukh: case PrScript_Hano: case PrScript_Hmng: case PrScript_Hmnp:
        case PrScript_Java: case PrScript_Kali: case PrScript_Kawi: case PrScript_Khar: case PrScript_Khoj:
        case PrScript_Kits: case PrScript_Krai: case PrScript_Kthi: case PrScript_Lana: case PrScript_Lepc:
        case PrScript_Limb: case PrScript_Mahj: case PrScript_Maka: case PrScript_Mand: case PrScript_Mani:
        case PrScript_Marc: case PrScript_Medf: case PrScript_Modi: case PrScript_Mong: case PrScript_Mtei:
        case PrScript_Mult: case PrScript_Nagm: case PrScript_Nand: case PrScript_Newa: case PrScript_Nkoo:
        case PrScript_Onao: case PrScript_Ougr: case PrScript_Phag: case PrScript_Phlp: case PrScript_Plrd:
        case PrScript_Rjng: case PrScript_Rohg: case PrScript_Saur: case PrScript_Shrd: case PrScript_Sidd:
        case PrScript_Sind: case PrScript_Sinh: case PrScript_Sogd: case PrScript_Sogo: case PrScript_Soyo:
        case PrScript_Sund: case PrScript_Sunu: case PrScript_Sylo: case PrScript_Tagb: case PrScript_Takr:
        case PrScript_Tale: case PrScript_Tavt: case PrScript_Tfng: case PrScript_Tglg: case PrScript_Tibt:
        case PrScript_Tirh: case PrScript_Tnsa: case PrScript_Todr: case PrScript_Toto: case PrScript_Tutg:
        case PrScript_Vith: case PrScript_Wcho: case PrScript_Yezi: case PrScript_Zanb:
        case PrScript_Berf: case PrScript_Jurc: case PrScript_Pcun: case PrScript_Seal: case PrScript_Sidt:
        case PrScript_Tayo: case PrScript_Tols:
            return OtScriptRules_Universal;
        default:
            return OtScriptRules_None;
    }
}

// Returns true for a script of the Universal Shaping Engine whose letters join.
bool isCursive(PrScript script) {
    switch (script) {
        case PrScript_Adlm: case PrScript_Chrs: case PrScript_Mand: case PrScript_Mani: case PrScript_Mong:
        case PrScript_Nkoo: case PrScript_Ougr: case PrScript_Phag: case PrScript_Phlp: case PrScript_Rohg:
        case PrScript_Sogd:
            return true;
        default:
            return false;
    }
}

constexpr uint32_t kFormFeatures[OtForm_Count] = {
    PR_FONT_TAG('i', 's', 'o', 'l'), PR_FONT_TAG('f', 'i', 'n', 'a'), PR_FONT_TAG('f', 'i', 'n', '2'),
    PR_FONT_TAG('f', 'i', 'n', '3'), PR_FONT_TAG('m', 'e', 'd', 'i'), PR_FONT_TAG('m', 'e', 'd', '2'),
    PR_FONT_TAG('i', 'n', 'i', 't'),
};

constexpr uint32_t kJamoFeatures[OtJamo_Count] = {
    PR_FONT_TAG('l', 'j', 'm', 'o'), PR_FONT_TAG('v', 'j', 'm', 'o'), PR_FONT_TAG('t', 'j', 'm', 'o'),
};

constexpr uint32_t kPartFeatures[OtPart_Count] = {
    PR_FONT_TAG('r', 'p', 'h', 'f'), PR_FONT_TAG('p', 'r', 'e', 'f'), PR_FONT_TAG('b', 'l', 'w', 'f'),
    PR_FONT_TAG('a', 'b', 'v', 'f'), PR_FONT_TAG('h', 'a', 'l', 'f'), PR_FONT_TAG('p', 's', 't', 'f'),
    PR_FONT_TAG('v', 'a', 't', 'u'), PR_FONT_TAG('c', 'f', 'a', 'r'), PR_FONT_TAG('i', 'n', 'i', 't'),
};

// Collects the features of the Universal Shaping Engine
// (https://learn.microsoft.com/typography/script-development/use).
void requestUniversal(Requests& requests) {
    constexpr FeatureFlags kSyllabic = FeatureFlag_Syllabic;
    constexpr FeatureFlags kBasic = FeatureFlag_Syllabic | FeatureFlag_SeesJoiner;
    requests.nextStage();
    requests.addWhole(PR_FONT_TAG('l', 'o', 'c', 'l'), kSyllabic);
    requests.addWhole(PR_FONT_TAG('c', 'c', 'm', 'p'), kSyllabic);
    requests.addWhole(PR_FONT_TAG('n', 'u', 'k', 't'), kSyllabic);
    requests.addWhole(PR_FONT_TAG('a', 'k', 'h', 'n'), kBasic);
    requests.pause(OtPause_Forget);
    requests.add(PR_FONT_TAG('r', 'p', 'h', 'f'), kBasic);
    requests.pause(OtPause_Repha);
    requests.addWhole(PR_FONT_TAG('p', 'r', 'e', 'f'), kBasic);
    requests.pause(OtPause_Prebase);
    static const uint32_t kUnit[] = {
        PR_FONT_TAG('r', 'k', 'r', 'f'), PR_FONT_TAG('a', 'b', 'v', 'f'), PR_FONT_TAG('b', 'l', 'w', 'f'),
        PR_FONT_TAG('h', 'a', 'l', 'f'), PR_FONT_TAG('p', 's', 't', 'f'), PR_FONT_TAG('v', 'a', 't', 'u'),
        PR_FONT_TAG('c', 'j', 'c', 't'),
    };
    for (uint32_t tag : kUnit)
        requests.addWhole(tag, kBasic);
    requests.pause(OtPause_Reorder);
    static const OtForm kForms[] = {OtForm_Isolated, OtForm_Initial, OtForm_Medial, OtForm_Final};
    for (OtForm form : kForms)
        requests.add(kFormFeatures[form]);
    requests.nextStage();
    static const uint32_t kPresentation[] = {
        PR_FONT_TAG('a', 'b', 'v', 's'), PR_FONT_TAG('b', 'l', 'w', 's'), PR_FONT_TAG('h', 'a', 'l', 'n'),
        PR_FONT_TAG('p', 'r', 'e', 's'), PR_FONT_TAG('p', 's', 't', 's'),
    };
    for (uint32_t tag : kPresentation)
        requests.addWhole(tag, FeatureFlag_SeesJoiner);
}

// Collects the features of the Indic scripts, whose basic forms are each made before the next
// (https://learn.microsoft.com/typography/script-development/devanagari).
void requestIndic(Requests& requests) {
    constexpr FeatureFlags kSeesJoiners = FeatureFlag_Syllabic | FeatureFlag_SeesJoiner | FeatureFlag_SeesNonJoiner;
    requests.nextStage();
    requests.addWhole(PR_FONT_TAG('l', 'o', 'c', 'l'), FeatureFlag_Syllabic);
    requests.addWhole(PR_FONT_TAG('c', 'c', 'm', 'p'), FeatureFlag_Syllabic);
    requests.pause(OtPause_Reorder);
    struct Basic {
        uint32_t tag;
        bool isWhole;
    };
    static const Basic kBasic[] = {
        {PR_FONT_TAG('n', 'u', 'k', 't'), true}, {PR_FONT_TAG('a', 'k', 'h', 'n'), true},
        {PR_FONT_TAG('r', 'p', 'h', 'f'), false}, {PR_FONT_TAG('r', 'k', 'r', 'f'), true},
        {PR_FONT_TAG('p', 'r', 'e', 'f'), false}, {PR_FONT_TAG('b', 'l', 'w', 'f'), false},
        {PR_FONT_TAG('a', 'b', 'v', 'f'), false}, {PR_FONT_TAG('h', 'a', 'l', 'f'), false},
        {PR_FONT_TAG('p', 's', 't', 'f'), false}, {PR_FONT_TAG('v', 'a', 't', 'u'), true},
        {PR_FONT_TAG('c', 'j', 'c', 't'), true},
    };
    for (const Basic& basic : kBasic) {
        requests.add(basic.tag, kSeesJoiners | (basic.isWhole ? FeatureFlag_Whole : 0));
        requests.nextStage();
    }
    requests.pause(OtPause_ReorderFinal);
    requests.add(PR_FONT_TAG('i', 'n', 'i', 't'), kSeesJoiners);
    static const uint32_t kPresentation[] = {
        PR_FONT_TAG('p', 'r', 'e', 's'), PR_FONT_TAG('a', 'b', 'v', 's'), PR_FONT_TAG('b', 'l', 'w', 's'),
        PR_FONT_TAG('p', 's', 't', 's'), PR_FONT_TAG('h', 'a', 'l', 'n'),
    };
    for (uint32_t tag : kPresentation)
        requests.addWhole(tag, kSeesJoiners);
}

// Collects the features of Khmer, whose basic forms are made together
// (https://learn.microsoft.com/typography/script-development/khmer).
void requestKhmer(Requests& requests) {
    constexpr FeatureFlags kSeesJoiners = FeatureFlag_SeesJoiner | FeatureFlag_SeesNonJoiner;
    requests.pause(OtPause_Reorder);
    requests.addWhole(PR_FONT_TAG('l', 'o', 'c', 'l'), FeatureFlag_Syllabic);
    requests.addWhole(PR_FONT_TAG('c', 'c', 'm', 'p'), FeatureFlag_Syllabic);
    static const OtPart kBasic[] = {OtPart_Prebase, OtPart_Below, OtPart_Above, OtPart_Post, OtPart_AfterPrebase};
    for (OtPart part : kBasic)
        requests.add(kPartFeatures[part], kSeesJoiners | FeatureFlag_Syllabic);
    requests.nextStage();
    static const uint32_t kPresentation[] = {
        PR_FONT_TAG('p', 'r', 'e', 's'), PR_FONT_TAG('a', 'b', 'v', 's'), PR_FONT_TAG('b', 'l', 'w', 's'),
        PR_FONT_TAG('p', 's', 't', 's'),
    };
    for (uint32_t tag : kPresentation)
        requests.addWhole(tag, kSeesJoiners);
}

// Collects the features of Myanmar (https://learn.microsoft.com/typography/script-development/myanmar).
void requestMyanmar(Requests& requests) {
    requests.nextStage();
    requests.addWhole(PR_FONT_TAG('l', 'o', 'c', 'l'), FeatureFlag_Syllabic);
    requests.addWhole(PR_FONT_TAG('c', 'c', 'm', 'p'), FeatureFlag_Syllabic);
    requests.pause(OtPause_Reorder);
    static const OtPart kBasic[] = {OtPart_Repha, OtPart_Prebase, OtPart_Below, OtPart_Post};
    for (OtPart part : kBasic) {
        requests.addWhole(kPartFeatures[part], FeatureFlag_SeesJoiner | FeatureFlag_Syllabic);
        requests.nextStage();
    }
    static const uint32_t kPresentation[] = {
        PR_FONT_TAG('p', 'r', 'e', 's'), PR_FONT_TAG('a', 'b', 'v', 's'), PR_FONT_TAG('b', 'l', 'w', 's'),
        PR_FONT_TAG('p', 's', 't', 's'),
    };
    for (uint32_t tag : kPresentation)
        requests.addWhole(tag, FeatureFlag_SeesJoiner);
}

// Collects the features of the Arabic shaping specification, whose stages its fonts depend on. In a cursive script a
// zero width joiner shows a letter's joined form, so the ligating features see it and do not match past it.
void requestArabic(Requests& requests, PrScript script, const System systems[OtLayout_Count]) {
    constexpr FeatureFlags kSeesJoiner = FeatureFlag_SeesJoiner;
    requests.nextStage();
    requests.addWhole(PR_FONT_TAG('s', 't', 'c', 'h'));
    requests.pause(OtPause_Stretch);
    requests.addWhole(PR_FONT_TAG('c', 'c', 'm', 'p'), kSeesJoiner);
    requests.addWhole(PR_FONT_TAG('l', 'o', 'c', 'l'), kSeesJoiner);
    requests.nextStage();
    // The forms of a font without lookups for them may be characters.
    for (uint32_t tag : kFormFeatures) {
        requests.add(tag, kSeesJoiner | (script == PrScript_Arab ? FeatureFlag_Fallback : 0));
        requests.nextStage();
    }
    requests.addWhole(PR_FONT_TAG('r', 'l', 'i', 'g'), kSeesJoiner);
    if (script == PrScript_Arab)
        requests.nextStage();
    requests.addWhole(PR_FONT_TAG('c', 'a', 'l', 't'), kSeesJoiner);
    // Lookups of rclt may interleave with those of the ligatures. A font without it expects calt to come first.
    uint32_t contextual = PR_FONT_TAG('r', 'c', 'l', 't');
    if (findFeature(systems[OtLayout_Substitution], contextual) == kFeatureNone &&
            findFeature(systems[OtLayout_Positioning], contextual) == kFeatureNone)
        requests.nextStage();
    requests.addWhole(PR_FONT_TAG('l', 'i', 'g', 'a'), kSeesJoiner);
    requests.addWhole(PR_FONT_TAG('c', 'l', 'i', 'g'), kSeesJoiner);
    requests.addWhole(PR_FONT_TAG('m', 's', 'e', 't'), kSeesJoiner);
}

// Collects the features to apply: those that are on by default, those of the script, and those of the run.
void request(Requests& requests, const OtPlanKey& key, OtScriptRules rules, const System systems[OtLayout_Count]) {
    requests.addWhole(PR_FONT_TAG('r', 'v', 'r', 'n'));
    requests.nextStage();
    if (key.axis == PrTextAxis_Horizontal && key.direction == PrTextDirection_Ltr) {
        requests.addWhole(PR_FONT_TAG('l', 't', 'r', 'a'));
        requests.addWhole(PR_FONT_TAG('l', 't', 'r', 'm'));
    } else if (key.axis == PrTextAxis_Horizontal) {
        requests.addWhole(PR_FONT_TAG('r', 't', 'l', 'a'));
        requests.add(PR_FONT_TAG('r', 't', 'l', 'm'));
    }
    requests.add(PR_FONT_TAG('f', 'r', 'a', 'c'));
    requests.add(PR_FONT_TAG('n', 'u', 'm', 'r'));
    requests.add(PR_FONT_TAG('d', 'n', 'o', 'm'));
    requests.add(PR_FONT_TAG('r', 'a', 'n', 'd'), FeatureFlag_Whole | FeatureFlag_Random, (1u << kFeatureMaxBits) - 1);
    if (rules == OtScriptRules_Arabic)
        requestArabic(requests, key.script, systems);
    if (rules == OtScriptRules_Hangul) {
        for (uint32_t tag : kJamoFeatures)
            requests.add(tag);
    }
    if (rules == OtScriptRules_Universal)
        requestUniversal(requests);
    if (rules == OtScriptRules_Indic)
        requestIndic(requests);
    if (rules == OtScriptRules_Khmer)
        requestKhmer(requests);
    if (rules == OtScriptRules_Myanmar)
        requestMyanmar(requests);
    static const uint32_t kCommon[] = {
        PR_FONT_TAG('a', 'b', 'v', 'm'), PR_FONT_TAG('b', 'l', 'w', 'm'), PR_FONT_TAG('c', 'c', 'm', 'p'),
        PR_FONT_TAG('l', 'o', 'c', 'l'), PR_FONT_TAG('r', 'l', 'i', 'g'),
    };
    for (uint32_t tag : kCommon)
        requests.addWhole(tag);
    requests.addWhole(PR_FONT_TAG('m', 'a', 'r', 'k'), FeatureFlag_SeesJoiner);
    requests.addWhole(PR_FONT_TAG('m', 'k', 'm', 'k'), FeatureFlag_SeesJoiner);
    if (key.axis == PrTextAxis_Horizontal) {
        static const uint32_t kHorizontal[] = {
            PR_FONT_TAG('c', 'a', 'l', 't'), PR_FONT_TAG('c', 'l', 'i', 'g'), PR_FONT_TAG('c', 'u', 'r', 's'),
            PR_FONT_TAG('d', 'i', 's', 't'), PR_FONT_TAG('l', 'i', 'g', 'a'), PR_FONT_TAG('r', 'c', 'l', 't'),
        };
        for (uint32_t tag : kHorizontal)
            requests.addWhole(tag);
        requests.addWhole(PR_FONT_TAG('k', 'e', 'r', 'n'), FeatureFlag_Fallback);
    } else {
        // Many fonts list vert under some of their scripts only, and mean it for all vertical text.
        requests.addWhole(PR_FONT_TAG('v', 'e', 'r', 't'), FeatureFlag_AnyScript);
    }
    for (uint32_t i = 0; i < key.featureCount; ++i) {
        const OtFeature& feature = key.features[i];
        requests.add(feature.tag, feature.isWhole ? FeatureFlag_Whole : 0, feature.value);
    }
    // Contextual alternates apply to a run of Hangul but not to its jamo, so the feature takes a bit of its own.
    if (rules == OtScriptRules_Hangul)
        requests.add(PR_FONT_TAG('c', 'a', 'l', 't'));
    // The ligatures of these scripts are in their own features, and those of Khmer in clig too, which it requires.
    if (rules == OtScriptRules_Khmer)
        requests.addWhole(PR_FONT_TAG('c', 'l', 'i', 'g'));
    if (rules == OtScriptRules_Khmer || rules == OtScriptRules_Indic)
        requests.add(PR_FONT_TAG('l', 'i', 'g', 'a'), FeatureFlag_Whole, 0);
}

// Appends the lookups of the letters' forms that are characters, for a font whose own lookups have none.
void appendArabicForms(OtFace* face, const System& system, Span<const FeatureBits> bits, RawArray<OtPlanLookup>& out) {
    // In the order of OtArabicLookup.
    static const OtForm kForms[] = {OtForm_Isolated, OtForm_Final, OtForm_Initial, OtForm_Medial};
    for (OtForm form : kForms) {
        if (findFeature(system, kFormFeatures[form]) != kFeatureNone)
            return;
    }
    for (OtArabicLookup i = 0; i < OtArabicLookup_Count; ++i) {
        OtLookup* lookup = otFaceArabicLookup(face, i);
        if (lookup->subtableCount == 0)
            continue;
        uint32_t mask = kOtMaskAll;
        for (const FeatureBits& own : bits) {
            if (i < OtArabicLookup_LamAlef && own.tag == kFormFeatures[kForms[i]])
                mask = own.mask;
        }
        out.push(OtPlanLookup{.lookup = lookup, .mask = mask, .index = UINT16_MAX, .skipsNonJoiner = true});
    }
}

// Merges the requests for each feature, in the order of their tags. A later one wins.
void mergeRequests(RawArray<Request>& requests) {
    stableSortItems(requests.span(), [](const Request& a, const Request& b) { return a.tag < b.tag; });
    uint32_t kept = 0;
    for (uint32_t i = 1; i < requests.count; ++i) {
        const Request& next = requests.data[i];
        Request& last = requests.data[kept];
        if (next.tag != last.tag) {
            requests.data[++kept] = next;
            continue;
        }
        if ((next.flags & FeatureFlag_Whole) != 0) {
            last.flags |= FeatureFlag_Whole;
            last.maxValue = next.maxValue;
            last.value = next.value;
        } else {
            last.flags &= FeatureFlags(~FeatureFlag_Whole);
            last.maxValue = next.maxValue > last.maxValue ? next.maxValue : last.maxValue;
        }
        last.flags |= next.flags & FeatureFlag_Fallback;
        last.stage = next.stage < last.stage ? next.stage : last.stage;
    }
    requests.count = kept + 1;
}

// Returns the number of bits that hold `value`.
uint32_t bitsOf(uint32_t value) {
    uint32_t bits = 0;
    while (bits < kFeatureMaxBits && value >> bits != 0)
        ++bits;
    return bits;
}

void makePlan(OtFont* font, OtFace* face, const OtPlanKey& key, OtPlan* plan) {
    if (key.featureCount != 0)
        plan->features.append(key.features, key.featureCount);
    plan->key = key;
    plan->key.features = plan->features.data;
    plan->pages.resizeZeroed((0xffff + kOtPageSize) / kOtPageSize);

    System systems[OtLayout_Count];
    for (OtLayout layout = 0; layout < OtLayout_Count; ++layout)
        systems[layout] = openSystem(font, face->layouts[layout], key);
    uint32_t script = systems[OtLayout_Substitution].script;
    // A font with morx was made for Core Text, which reads it before GSUB. The subtables of most are for horizontal
    // text only. They do all that a script needs, and have no use for the shaper's rules.
    bool hasSubstitution = face->layouts[OtLayout_Substitution].table.size != 0;
    plan->hasMorphs = face->apple.hasMorphs && (key.axis == PrTextAxis_Horizontal || !hasSubstitution);
    OtScriptRules scriptRules = rulesOf(key.script, key.axis, script);
    plan->rules = plan->hasMorphs ? OtScriptRules_None : scriptRules;
    plan->isCursive = plan->rules == OtScriptRules_Arabic ||
        (plan->rules == OtScriptRules_Universal && isCursive(key.script));
    plan->isOldIndic = plan->rules == OtScriptRules_Indic && (script & 0xff) != '2';
    plan->hasScript = systems[OtLayout_Substitution].isFound;

    Requests requests{};
    request(requests, key, plan->rules, systems);
    mergeRequests(requests.items);

    // Gives each feature that the font has its bits of the mask, and collects the lookups of each stage.
    struct Applied {
        uint32_t tag;
        uint16_t features[OtLayout_Count];
        uint32_t stage;
        uint32_t mask;
        FeatureFlags flags;
    };
    RawArray<Applied> applied{};
    RawArray<FeatureBits> bits{};
    plan->wholeMask = kOtMaskAll;
    uint32_t requiredStages[OtLayout_Count] = {0, 0};
    uint32_t nextBit = 0;
    for (const Request& item : requests.items) {
        bool sharesBit = (item.flags & FeatureFlag_Whole) != 0 && item.maxValue == 1;
        uint32_t bitCount = sharesBit ? 0 : bitsOf(item.maxValue);
        if (item.maxValue == 0 || nextBit + bitCount > kMaskFeatureBits)
            continue;
        Applied entry{.tag = item.tag, .stage = item.stage, .flags = item.flags};
        bool isFound = false;
        for (OtLayout layout = 0; layout < OtLayout_Count; ++layout) {
            uint16_t required = systems[layout].table.uint16At(2);
            if (systems[layout].table.size != 0 && featureTag(systems[layout], required) == item.tag)
                requiredStages[layout] = layout == OtLayout_Substitution ? item.stage : 0;
            entry.features[layout] = findFeature(systems[layout], item.tag);
            isFound = isFound || entry.features[layout] != kFeatureNone;
        }
        for (OtLayout layout = 0; !isFound && layout < OtLayout_Count; ++layout) {
            if ((item.flags & FeatureFlag_AnyScript) != 0)
                entry.features[layout] = findFeatureAnywhere(systems[layout], item.tag);
        }
        isFound = isFound || entry.features[0] != kFeatureNone || entry.features[1] != kFeatureNone;
        if (!isFound && (item.flags & FeatureFlag_Fallback) == 0)
            continue;
        FeatureBits own{.tag = item.tag};
        if (sharesBit) {
            own.mask = kOtMaskAll;
            own.shift = kMaskFeatureBits;
        } else {
            own.mask = ((1u << bitCount) - 1) << nextBit;
            own.shift = nextBit;
            plan->wholeMask |= item.value << nextBit & own.mask;
            nextBit += bitCount;
        }
        entry.mask = own.mask;
        applied.push(entry);
        bits.push(own);
    }
    // The bit that gives a feature the value of one.
    auto maskOf = [&](uint32_t tag) {
        for (const FeatureBits& own : bits) {
            if (own.tag == tag)
                return 1u << own.shift & own.mask;
        }
        return 0u;
    };

    for (OtLayout layout = 0; layout < OtLayout_Count; ++layout) {
        RawArray<OtPlanLookup>& lookups = plan->lookups[layout];
        uint32_t stageCount = layout == OtLayout_Substitution ? requests.stage + 1 : 1;
        uint32_t pause = 0;
        uint16_t required = systems[layout].table.size != 0 ? systems[layout].table.uint16At(2) : kFeatureNone;
        for (uint32_t stage = 0; stage < stageCount; ++stage) {
            uint32_t start = lookups.count;
            if (required != kFeatureNone && !(layout == OtLayout_Substitution && plan->hasMorphs) &&
                    requiredStages[layout] == stage)
                appendLookups(face, layout, systems[layout], required, kOtMaskAll, 0, lookups);
            for (const Applied& entry : applied) {
                if (layout == OtLayout_Substitution && entry.stage != stage)
                    continue;
                bool isUsed = layout != OtLayout_Substitution || !plan->hasMorphs;
                if (isUsed && entry.features[layout] != kFeatureNone)
                    appendLookups(face, layout, systems[layout], entry.features[layout], entry.mask, entry.flags, lookups);
            }
            sortLookups(lookups, start);
            if (layout != OtLayout_Substitution)
                continue;
            for (; pause < requests.pauses.count && requests.pauses.data[pause].stage == stage; ++pause)
                plan->pauses.push(OtPlanPause{.lookup = lookups.count, .kind = requests.pauses.data[pause].kind});
            for (const Applied& entry : applied) {
                for (OtPlanPart& part : plan->parts) {
                    if (entry.stage == stage && entry.tag == kPartFeatures[&part - plan->parts])
                        part = OtPlanPart{.firstLookup = start, .lookupCount = lookups.count - start};
                }
            }
        }
        if (layout == OtLayout_Substitution && plan->rules == OtScriptRules_Arabic && key.script == PrScript_Arab)
            appendArabicForms(face, systems[layout], bits.span(), lookups);
        for (uint32_t i = 0; i < lookups.count; ++i)
            lookups.data[i].bit = otLookupBit(i);
    }
    for (const OtPlanLookup& lookup : plan->lookups[OtLayout_Positioning]) {
        if (!lookup.lookup->isKerning || key.axis == PrTextAxis_Vertical)
            plan->startingLookups |= lookup.bit;
    }

    plan->mirroredMask = maskOf(PR_FONT_TAG('r', 't', 'l', 'm'));
    plan->fractionMask = maskOf(PR_FONT_TAG('f', 'r', 'a', 'c'));
    plan->numeratorMask = maskOf(PR_FONT_TAG('n', 'u', 'm', 'r'));
    plan->denominatorMask = maskOf(PR_FONT_TAG('d', 'n', 'o', 'm'));
    bool hasForms = plan->isCursive || plan->rules == OtScriptRules_Universal;
    for (uint32_t i = 0; i < OtForm_Count; ++i)
        plan->formMasks[i] = hasForms ? maskOf(kFormFeatures[i]) : 0;
    for (uint32_t i = 0; i < OtPart_Count; ++i)
        plan->parts[i].mask = otRulesAreSyllabic(plan->rules) ? maskOf(kPartFeatures[i]) : 0;
    for (uint32_t i = 0; i < OtJamo_Count; ++i)
        plan->jamoMasks[i] = plan->rules == OtScriptRules_Hangul ? maskOf(kJamoFeatures[i]) : 0;
    if (plan->rules == OtScriptRules_Hangul)
        plan->contextualMask = maskOf(PR_FONT_TAG('c', 'a', 'l', 't'));
    plan->hasVerticalForms = maskOf(PR_FONT_TAG('v', 'e', 'r', 't')) != 0;
    plan->hasMarkPositioning = maskOf(PR_FONT_TAG('m', 'a', 'r', 'k')) != 0;
    plan->kernMask = maskOf(PR_FONT_TAG('k', 'e', 'r', 'n'));

    // A font for Hebrew text whose GPOS does not name the script expects its marks to be placed by their glyphs.
    const System& positioning = systems[OtLayout_Positioning];
    bool mayPosition = positioning.layout->table.size != 0 &&
        (plan->rules != OtScriptRules_Hebrew || positioning.script == PR_FONT_TAG('h', 'e', 'b', 'r'));
    // Kerx positions the glyphs that morx makes, and those of GSUB in a font without GPOS.
    const AatFace& apple = face->apple;
    bool positionsByKerx = apple.hasKerx && (plan->hasMorphs || !hasSubstitution || !mayPosition);
    plan->hasPositioning = mayPosition && !positionsByKerx;
    bool kernsByLookup =
        plan->hasPositioning && findFeature(positioning, PR_FONT_TAG('k', 'e', 'r', 'n')) != kFeatureNone;
    // The kern table is from before the scripts with rules of their own had fonts, but for these.
    bool isPlainScript = scriptRules == OtScriptRules_None || scriptRules == OtScriptRules_Arabic ||
        scriptRules == OtScriptRules_Hebrew;
    if (positionsByKerx)
        plan->kerns = &apple.kerx;
    else if (!kernsByLookup && !apple.hasKerx && isPlainScript && apple.kern.count != 0)
        plan->kerns = &apple.kern;
    if (plan->hasMorphs) {
        RawArray<OtFeature> whole{};
        for (const OtFeature& feature : plan->features) {
            if (feature.isWhole)
                whole.push(feature);
        }
        aatReadChainFlags(&apple, key.locale, whole.data, whole.count, &plan->chainFlags);
        whole.reset();
    }

    // The machines of Apple's tables expect to see the advances of the marks, and take them away themselves.
    bool kernsByMachine = positionsByKerx;
    bool movesAcross = positionsByKerx;
    for (uint32_t i = 0; plan->kerns != nullptr && i < plan->kerns->count; ++i) {
        kernsByMachine = kernsByMachine || !aatKernIsOfPairs(plan->kerns->data[i]);
        movesAcross = movesAcross || plan->kerns->data[i].isCrossStream;
    }
    // The tone marks of Hangul are marks that take space, as the vowel signs of the scripts with syllables may be. The
    // lookups of the other scripts with syllables are made for marks that take none.
    plan->losesMarksFirst = plan->rules == OtScriptRules_Universal || plan->rules == OtScriptRules_Myanmar;
    bool keepsMarks =
        plan->rules == OtScriptRules_Hangul || (otRulesAreSyllabic(plan->rules) && !plan->losesMarksFirst);
    plan->losesMarks = !keepsMarks && !kernsByMachine && !(plan->hasMorphs && scriptRules != OtScriptRules_None);
    plan->placesMarks = !plan->hasPositioning && !movesAcross && isPlainScript;
    plan->hangsMarks = !plan->hasPositioning && !movesAcross && !plan->hasMorphs;

    for (uint32_t i = 0; i < key.featureCount; ++i) {
        OtFeatureBits own{};
        for (const FeatureBits& candidate : bits) {
            if (!key.features[i].isWhole && candidate.tag == key.features[i].tag)
                own = OtFeatureBits{.mask = candidate.mask, .shift = candidate.shift};
        }
        plan->bits.push(own);
    }
    requests.items.reset();
    requests.pauses.reset();
    applied.reset();
    bits.reset();
}

void freePlan(OtPlan* plan) {
    plan->features.reset();
    for (RawArray<OtPlanLookup>& lookups : plan->lookups) {
        for (OtPlanLookup& lookup : lookups) {
            if (lookup.pairs != nullptr)
                prMemoryFree(lookup.pairs);
        }
        lookups.reset();
    }
    plan->pauses.reset();
    plan->bits.reset();
    for (OtPlanGlyph* page : plan->pages) {
        if (page != nullptr)
            prMemoryFree(page);
    }
    plan->pages.reset();
    plan->chainFlags.reset();
    if (plan->kernPairs != nullptr)
        prMemoryFree(plan->kernPairs);
    prMemoryFree(plan);
}

bool isPlanFor(const OtPlan* plan, const OtPlanKey& key) {
    const OtPlanKey& own = plan->key;
    if (own.script != key.script || own.locale != key.locale || own.direction != key.direction ||
            own.axis != key.axis || own.featureCount != key.featureCount)
        return false;
    for (uint32_t i = 0; i < key.featureCount; ++i) {
        const OtFeature& a = own.features[i];
        const OtFeature& b = key.features[i];
        if (a.tag != b.tag || a.value != b.value || a.isWhole != b.isWhole)
            return false;
    }
    return true;
}

} // namespace

void otFontOpen(const PrFont* font, OtFont* out) {
    out->font = font;
    out->unitsPerEm = float(prFontMetrics(font).unitsPerEm);
    out->advanceScale = out->unitsPerEm / prFontSizeAdjust(font);
    bool isVaried = false;
    for (uint32_t i = 0; i < prFontAxisCount(font); ++i) {
        int16_t coordinate = int16_t(prF32Round(prFontAxisCoordinate(font, i) * 16384));
        out->coordinates.push(coordinate);
        isVaried = isVaried || coordinate != 0;
    }
    if (!isVaried)
        out->coordinates.reset();
}

void otFontReset(OtFont* font) {
    for (OtPlan* plan : font->plans)
        freePlan(plan);
    font->plans.reset();
    font->coordinates.reset();
}

OtPlan* otFontPlan(OtFont* font, OtFace* face, const OtPlanKey& key) {
    ++font->clock;
    uint32_t oldest = 0;
    for (uint32_t i = 0; i < font->plans.count; ++i) {
        OtPlan* plan = font->plans.data[i];
        if (isPlanFor(plan, key)) {
            plan->used = font->clock;
            return plan;
        }
        if (plan->used < font->plans.data[oldest]->used)
            oldest = i;
    }
    OtPlan* plan = allocZeroed<OtPlan>();
    makePlan(font, face, key, plan);
    plan->used = font->clock;
    if (font->plans.count < kMaxPlans) {
        font->plans.push(plan);
    } else {
        freePlan(font->plans.data[oldest]);
        font->plans.data[oldest] = plan;
    }
    return plan;
}

const OtPlanGlyph& otPlanReadGlyph(OtPlan* plan, const OtFont* font, const OtFace* face, uint16_t glyph) {
    OtPlanGlyph*& page = plan->pages.data[glyph / kOtPageSize];
    if (page == nullptr)
        page = allocZeroedArray<OtPlanGlyph>(kOtPageSize);
    OtPlanGlyph& out = page[glyph % kOtPageSize];
    for (OtLayout layout = 0; layout < OtLayout_Count; ++layout) {
        for (const OtPlanLookup& lookup : plan->lookups[layout]) {
            if ((out.lookups[layout] & lookup.bit) == 0 && otLookupCovers(lookup.lookup, glyph))
                out.lookups[layout] |= lookup.bit;
        }
    }
    const AatFace& apple = face->apple;
    for (uint32_t i = 0; plan->hasMorphs && i < apple.morphs.count; ++i) {
        if (aatMorphStartsAt(&apple, apple.morphs.data[i], glyph))
            out.lookups[OtLayout_Substitution] |= otLookupBit(i);
    }
    for (uint32_t i = 0; plan->kerns != nullptr && i < plan->kerns->count; ++i) {
        if (aatKernStartsAt(plan->kerns->data[i], glyph))
            out.lookups[OtLayout_Positioning] |= otLookupBit(plan->lookups[OtLayout_Positioning].count + i);
    }
    bool isVertical = plan->key.axis == PrTextAxis_Vertical;
    float advance = isVertical ? prFontGlyphVerticalAdvance(font->font, glyph) : prFontGlyphAdvance(font->font, glyph, 0);
    out.advance = int32_t(prF32Round(advance * font->advanceScale));
    out.flags = otFaceGlyphFlags(face, glyph);
    out.isKnown = true;
    return out;
}

int32_t otFontDelta(const OtFont* font, const OtFace* face, OtTable table) {
    // A device table of the other formats corrects the pixels of a size, which glyphs placed in ems have none of.
    constexpr uint16_t kVariationIndex = 0x8000;
    if (font->coordinates.count == 0 || table.uint16At(4) != kVariationIndex)
        return 0;
    PrByteView store{face->variationStore.data, face->variationStore.size};
    return int32_t(prF32Round(prFontVariationDelta(font->font, store, table.uint16At(0), table.uint16At(2))));
}

} // namespace pr_impl
