// The built-in shaper's stress test (./dev.sh stress text): text of each script that it shapes, in the repository's
// fonts, comes out as HarfBuzz shapes it. The text is random, so that the letters and marks meet in orders that no
// sample of a language has.

#include "pr/array.h"
#include "pr/blob_ref.h"
#include "pr/file.h"
#include "pr/font.h"
#include "pr/locale.h"
#include "pr/string.h"
#include "pr/unicode.h"

#include "text/backends/builtin/tests/text_builtin_compare.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// The strings of random text that each font is given in each setting, and the most characters of one.
constexpr uint32_t kStrings = 4000;
constexpr uint32_t kMaxCharacters = 12;

// The mismatches that a font reports before the rest are only counted.
constexpr uint32_t kMaxReports = 4;

struct Range {
    uint32_t first;
    uint32_t last;
};

// A font, and the characters to shape in it.
struct Sample {
    const char* file;
    PrScript script;
    PrTextDirection direction;
    Range ranges[6];
    const char* directory = PR_FONTS_DIR;
};

// The characters without glyphs of their own, and the fraction slash, one of which is now and then among the others.
constexpr Range kControls[] =
    {{0x20, 0x20}, {0x200c, 0x200d}, {0x34f, 0x34f}, {0xfe0e, 0xfe0f}, {0x2044, 0x2044}, {0xad, 0xad}};

const Sample kSamples[] = {
    {
        "NotoSans.ttf", PrScript_Latn, PrTextDirection_Ltr,
        {{0x20, 0x7e}, {0xa0, 0x17f}, {0x300, 0x345}, {0x1e00, 0x1eff}, {0x2000, 0x2027}},
    },
    {"NotoSans.ttf", PrScript_Latn, PrTextDirection_Ltr, {{0x61, 0x7a}, {0x300, 0x36f}, {0x2070, 0x209c}, {0x30, 0x39}}},
    {"NotoSans.ttf", PrScript_Grek, PrTextDirection_Ltr, {{0x370, 0x3ff}, {0x1f00, 0x1fff}, {0x300, 0x345}}},
    {"NotoSans.ttf", PrScript_Cyrl, PrTextDirection_Ltr, {{0x400, 0x52f}, {0x300, 0x311}, {0x483, 0x489}}},
    {"NotoSans-Italic.ttf", PrScript_Latn, PrTextDirection_Ltr, {{0x20, 0x7e}, {0xa0, 0x17f}, {0x300, 0x345}}},
    {"NotoSerif.ttf", PrScript_Latn, PrTextDirection_Ltr, {{0x20, 0x7e}, {0xa0, 0x17f}, {0x300, 0x345}, {0x400, 0x45f}}},
    {"NotoSansMono.ttf", PrScript_Latn, PrTextDirection_Ltr, {{0x20, 0x7e}, {0xa0, 0x17f}, {0x300, 0x345}}},
    {"Tinos.ttf", PrScript_Latn, PrTextDirection_Ltr, {{0x20, 0x7e}, {0xa0, 0x17f}, {0x300, 0x345}, {0x400, 0x45f}}},
    {"Tinos.ttf", PrScript_Hebr, PrTextDirection_Rtl, {{0x5b0, 0x5c7}, {0x5d0, 0x5ea}, {0x5f0, 0x5f4}, {0x20, 0x40}}},
    {"Arimo.ttf", PrScript_Latn, PrTextDirection_Ltr, {{0x20, 0x7e}, {0xa0, 0x17f}, {0x300, 0x345}, {0x370, 0x3ff}}},
    {"Cousine.ttf", PrScript_Latn, PrTextDirection_Ltr, {{0x20, 0x7e}, {0xa0, 0x17f}, {0x300, 0x345}}},
    {"RobotoFlex.ttf", PrScript_Latn, PrTextDirection_Ltr, {{0x20, 0x7e}, {0xa0, 0x17f}, {0x300, 0x345}, {0x400, 0x45f}}},
    {"Literata.ttf", PrScript_Latn, PrTextDirection_Ltr, {{0x20, 0x7e}, {0xa0, 0x17f}, {0x300, 0x345}, {0x370, 0x3ff}}},
    {
        "NotoSansArabic.ttf", PrScript_Arab, PrTextDirection_Rtl,
        {{0x620, 0x65f}, {0x670, 0x6d3}, {0x6d6, 0x6ed}, {0x20, 0x2f}, {0x660, 0x669}},
    },
    {"NotoSansArabic.ttf", PrScript_Arab, PrTextDirection_Rtl, {{0x621, 0x64a}, {0x64b, 0x655}}},
    {"NotoSansArabic.ttf", PrScript_Arab, PrTextDirection_Rtl, {{0x621, 0x64a}, {0x750, 0x77f}, {0x8a0, 0x8ff}}},
    {"NotoSansHebrew.ttf", PrScript_Hebr, PrTextDirection_Rtl, {{0x591, 0x5c7}, {0x5d0, 0x5ea}, {0x5f0, 0x5f4}, {0x20, 0x40}}},
    {
        "NotoNastaliqUrdu[wght].ttf", PrScript_Arab, PrTextDirection_Rtl,
        {{0x621, 0x64a}, {0x64b, 0x655}, {0x679, 0x6d3}, {0x6f0, 0x6f9}}, PR_TEST_FONTS_DIR
    },
    {"NotoSansThai.ttf", PrScript_Thai, PrTextDirection_Ltr, {{0xe01, 0xe3a}, {0xe3f, 0xe5b}}},
    {"NotoSansLao.ttf", PrScript_Laoo, PrTextDirection_Ltr, {{0xe81, 0xedf}}},
    {"NotoSansArmenian.ttf", PrScript_Armn, PrTextDirection_Ltr, {{0x531, 0x58f}, {0xfb13, 0xfb17}}},
    {"NotoSansGeorgian.ttf", PrScript_Geor, PrTextDirection_Ltr, {{0x10a0, 0x10ff}}},
    {"NotoSansEthiopic.ttf", PrScript_Ethi, PrTextDirection_Ltr, {{0x1200, 0x139f}}},
    {"NotoSansOgham.ttf", PrScript_Ogam, PrTextDirection_Ltr, {{0x1680, 0x169c}}},
    {"NotoSansPhoenician.ttf", PrScript_Phnx, PrTextDirection_Rtl, {{0x10900, 0x1091f}}},
    // The scripts whose syllables are reordered: their consonants, then the signs that the consonants meet.
    {
        "NotoSansDevanagari.ttf", PrScript_Deva, PrTextDirection_Ltr,
        {{0x915, 0x939}, {0x94d, 0x94d}, {0x93c, 0x94c}, {0x930, 0x930}, {0x900, 0x97f}},
    },
    {
        "NotoSansBengali.ttf", PrScript_Beng, PrTextDirection_Ltr,
        {{0x995, 0x9b9}, {0x9cd, 0x9cd}, {0x9bc, 0x9cc}, {0x9b0, 0x9b0}, {0x980, 0x9ff}},
    },
    {
        "NotoSansGurmukhi.ttf", PrScript_Guru, PrTextDirection_Ltr,
        {{0xa15, 0xa39}, {0xa4d, 0xa4d}, {0xa3c, 0xa4c}, {0xa30, 0xa30}, {0xa00, 0xa7f}},
    },
    {
        "NotoSansGujarati.ttf", PrScript_Gujr, PrTextDirection_Ltr,
        {{0xa95, 0xab9}, {0xacd, 0xacd}, {0xabc, 0xacc}, {0xab0, 0xab0}, {0xa80, 0xaff}},
    },
    {
        "NotoSansOriya.ttf", PrScript_Orya, PrTextDirection_Ltr,
        {{0xb15, 0xb39}, {0xb4d, 0xb4d}, {0xb3c, 0xb4c}, {0xb30, 0xb30}, {0xb00, 0xb7f}},
    },
    {
        "NotoSansTamil.ttf", PrScript_Taml, PrTextDirection_Ltr,
        {{0xb95, 0xbb9}, {0xbcd, 0xbcd}, {0xbbc, 0xbcc}, {0xbb0, 0xbb0}, {0xb80, 0xbff}},
    },
    {
        "NotoSansTelugu.ttf", PrScript_Telu, PrTextDirection_Ltr,
        {{0xc15, 0xc39}, {0xc4d, 0xc4d}, {0xc3c, 0xc4c}, {0xc30, 0xc30}, {0xc00, 0xc7f}},
    },
    {
        "NotoSansKannada.ttf", PrScript_Knda, PrTextDirection_Ltr,
        {{0xc95, 0xcb9}, {0xccd, 0xccd}, {0xcbc, 0xccc}, {0xcb0, 0xcb0}, {0xc80, 0xcff}},
    },
    {
        "NotoSansMalayalam.ttf", PrScript_Mlym, PrTextDirection_Ltr,
        {{0xd15, 0xd39}, {0xd4d, 0xd4d}, {0xd3c, 0xd4c}, {0xd30, 0xd30}, {0xd00, 0xd7f}},
    },
    {
        "NotoSansKhmer.ttf", PrScript_Khmr, PrTextDirection_Ltr,
        {{0x1780, 0x17b3}, {0x17b6, 0x17d3}, {0x17d2, 0x17d2}, {0x179a, 0x179a}, {0x1780, 0x17ff}},
    },
    {
        "NotoSansMyanmar.ttf", PrScript_Mymr, PrTextDirection_Ltr,
        {{0x1000, 0x1021}, {0x102b, 0x103e}, {0x1039, 0x103a}, {0x1004, 0x1004}, {0x1000, 0x109f}, {0xaa60, 0xaa7f}},
    },
    {
        "NotoSansBalinese.ttf", PrScript_Bali, PrTextDirection_Ltr,
        {{0x1b05, 0x1b33}, {0x1b34, 0x1b44}, {0x1b00, 0x1b04}, {0x1b44, 0x1b44}, {0x1b00, 0x1b7e}},
    },
    {
        "NotoSansTaiTham.ttf", PrScript_Lana, PrTextDirection_Ltr,
        {{0x1a20, 0x1a54}, {0x1a55, 0x1a7f}, {0x1a60, 0x1a60}, {0x1a20, 0x1aad}},
    },
    {
        "NotoSerifTibetan.ttf", PrScript_Tibt, PrTextDirection_Ltr,
        {{0xf40, 0xf6c}, {0xf71, 0xf87}, {0xf90, 0xfbc}, {0xf00, 0xfda}},
    },
    {
        "NotoSansMongolian.ttf", PrScript_Mong, PrTextDirection_Ltr,
        {{0x1820, 0x1842}, {0x180b, 0x180f}, {0x1810, 0x1819}, {0x202f, 0x202f}},
    },
    {
        "NotoSansJP.ttf", PrScript_Hira, PrTextDirection_Ltr,
        {{0x3000, 0x3029}, {0x3030, 0x30ff}, {0x4e00, 0x4fff}, {0xff00, 0xffef}, {0x20, 0x7e}},
    },
    {
        "NotoSansSC.ttf", PrScript_Hani, PrTextDirection_Ltr,
        {{0x3000, 0x3029}, {0x3030, 0x303f}, {0x4e00, 0x9fff}, {0xf900, 0xfaff}},
    },
    {
        "NotoSansKR.ttf", PrScript_Hang, PrTextDirection_Ltr,
        {{0x1100, 0x11ff}, {0xac00, 0xd7a3}, {0x302e, 0x302f}, {0x3131, 0x318e}},
    },
    {"NotoSansKR.ttf", PrScript_Hang, PrTextDirection_Ltr, {{0x1100, 0x1112}, {0x1161, 0x1175}, {0x11a8, 0x11c2}}},
    {
        "NotoColorEmoji.ttf", PrScript_Zyyy, PrTextDirection_Ltr,
        {{0x1f3fb, 0x1f3ff}, {0x1f466, 0x1f469}, {0x1f1e6, 0x1f1ff}, {0x2764, 0x2764}, {0x1f48b, 0x1f48b}, {0x200d, 0x200d}},
    },
    {
        "Twemoji.ttf", PrScript_Zyyy, PrTextDirection_Ltr,
        {{0x1f3fb, 0x1f3ff}, {0x1f466, 0x1f469}, {0x1f1e6, 0x1f1ff}, {0x2764, 0x2764}, {0x1f48b, 0x1f48b}, {0x200d, 0x200d}},
    },
};

// The minimal standard generator.
uint32_t nextRandom(uint32_t* state) {
    *state = uint32_t(uint64_t(*state) * 48271 % 2147483647);
    return *state;
}

String randomText(const Sample& sample, bool hasControls, uint32_t* state) {
    uint32_t rangeCount = 0;
    while (rangeCount < 6 && sample.ranges[rangeCount].last != 0)
        ++rangeCount;
    String text;
    uint32_t count = nextRandom(state) % kMaxCharacters + 1;
    for (uint32_t i = 0; i < count; ++i) {
        bool isControl = nextRandom(state) % 16 == 0 && hasControls;
        Range range = isControl ? kControls[nextRandom(state) % 6] : sample.ranges[nextRandom(state) % rangeCount];
        uint32_t codePoint = range.first + nextRandom(state) % (range.last - range.first + 1);
        bool isIgnorable = (prUnicodeFlags(codePoint) & PrUnicodeFlag_DefaultIgnorable) != 0;
        if (prUnicodeGeneralCategory(codePoint) == PrUnicodeGeneralCategory_Unassigned || (isIgnorable && !hasControls))
            continue;
        char bytes[kPrUtf8MaxBytes];
        text.append(PrStringView(bytes, prWtf8Encode(codePoint, bytes)));
    }
    return text;
}

// Shapes random text of the sample in `font`, changed by `change`. Returns a description of the runs that differ. An
// advance may differ by `advanceError` font units.
template <typename Change>
String compareSample(TextComparison& comparison, const Sample& sample, const PrFont* font, bool hasControls,
        float advanceError, Change change) {
    uint32_t state = 1;
    uint32_t differing = 0;
    String reports;
    for (uint32_t i = 0; i < kStrings; ++i) {
        String text = randomText(sample, hasControls, &state);
        PrTextRun run{};
        run.font = font;
        run.text = text;
        run.script = sample.script;
        run.direction = sample.direction;
        change(sample, run, &state);
        String difference = textCompareShaping(comparison, run, advanceError);
        if (!difference.isEmpty() && differing++ < kMaxReports)
            reports.append(difference);
    }
    return differing == 0 ? String() : format("{} of {} differ:\n{}", differing, kStrings, reports);
}

// Compares the samples that `takes` returns true for.
template <typename Takes, typename Change>
void compareSamples(Takes takes, bool hasControls, Change change) {
    TextComparison comparison = textComparisonCreate();
    for (const Sample& sample : kSamples) {
        if (!takes(sample))
            continue;
        CAPTURE(PrStringView(sample.file));
        const PrFont* font = nullptr;
        REQUIRE(prFontCreate(openFile(format("{}/{}", sample.directory, sample.file)), 0, nullptr, &font) ==
            PrStatus_Ok);
        CHECK(compareSample(comparison, sample, font, hasControls, 0, change) == "");
        prFontRelease(font);
    }
    textComparisonDestroy(comparison);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("random text shapes as HarfBuzz shapes it") {
    compareSamples([](const Sample&) { return true; }, true, [](const Sample&, PrTextRun&, uint32_t*) {});
}

TEST_CASE("random text down a vertical line shapes as HarfBuzz shapes it") {
    // HarfBuzz takes the line's height from hhea for a font without vertical metrics, and lib/font from OS/2, which
    // differ in this font and in those of emoji.
    auto takes = [](const Sample& sample) {
        return PrStringView(sample.file) != "Tinos.ttf" && sample.script != PrScript_Zyyy;
    };
    compareSamples(takes, true, [](const Sample&, PrTextRun& run, uint32_t*) {
        run.axis = PrTextAxis_Vertical;
        run.direction = PrTextDirection_Ltr;
    });
}

TEST_CASE("random text against the direction of its script shapes as HarfBuzz shapes it") {
    // HarfBuzz reverses grapheme clusters by rules simpler than Unicode's, which differ for these scripts, for those
    // whose conjuncts are one cluster, and for the controls.
    auto takes = [](const Sample& sample) {
        for (const Range& range : sample.ranges) {
            for (uint32_t c = range.first; c < range.last; ++c) {
                if (prUnicodeIndicConjunctBreak(c) == PrUnicodeIndicConjunctBreak_Linker)
                    return false;
            }
        }
        return sample.script != PrScript_Thai && sample.script != PrScript_Laoo && sample.script != PrScript_Hang &&
            sample.script != PrScript_Zyyy;
    };
    compareSamples(takes, false, [](const Sample&, PrTextRun& run, uint32_t*) {
        run.direction = run.direction == PrTextDirection_Ltr ? PrTextDirection_Rtl : PrTextDirection_Ltr;
    });
}

TEST_CASE("random text beside other text shapes as HarfBuzz shapes it") {
    static String before;
    static String after;
    compareSamples([](const Sample&) { return true; }, true, [](const Sample& sample, PrTextRun& run, uint32_t* state) {
        before = randomText(sample, true, state);
        after = randomText(sample, true, state);
        run.before = before;
        run.after = after;
    });
}

TEST_CASE("random text in the languages that fonts have forms for shapes as HarfBuzz shapes it") {
    compareSamples([](const Sample&) { return true; }, true, [](const Sample&, PrTextRun& run, uint32_t* state) {
        static const char* const kTags[] = {
            "tr", "az", "ro", "sr", "mk", "bg", "nl", "ca", "pl", "el", "ur", "fa", "sd", "ks", "ar", "he", "yi", "ja",
            "ko", "zh-Hans", "zh-Hant", "zh-HK", "vi", "mn", "lt", "de", "en-US", "ku", "ig", "yo",
        };
        run.locale = prLocaleFromTag(kTags[nextRandom(state) % 30]);
    });
}

TEST_CASE("random text with features over random ranges shapes as HarfBuzz shapes it") {
    static PrTextFeature features[3];
    compareSamples([](const Sample&) { return true; }, true, [](const Sample&, PrTextRun& run, uint32_t* state) {
        static const uint32_t kTags[] = {
            PR_FONT_TAG('l', 'i', 'g', 'a'), PR_FONT_TAG('k', 'e', 'r', 'n'), PR_FONT_TAG('s', 's', '0', '1'),
            PR_FONT_TAG('s', 'a', 'l', 't'), PR_FONT_TAG('a', 'a', 'l', 't'), PR_FONT_TAG('d', 'l', 'i', 'g'),
            PR_FONT_TAG('s', 'm', 'c', 'p'), PR_FONT_TAG('t', 'n', 'u', 'm'), PR_FONT_TAG('f', 'r', 'a', 'c'),
            PR_FONT_TAG('c', 'c', 'm', 'p'), PR_FONT_TAG('m', 'a', 'r', 'k'), PR_FONT_TAG('i', 'n', 'i', 't'),
            PR_FONT_TAG('c', 'a', 'l', 't'), PR_FONT_TAG('z', 'e', 'r', 'o'), PR_FONT_TAG('l', 'o', 'c', 'l'),
        };
        for (PrTextFeature& feature : features) {
            feature = PrTextFeature{kTags[nextRandom(state) % 15], nextRandom(state) % 4, 0, 0xffffffff};
            if (nextRandom(state) % 2 == 0) {
                feature.start = nextRandom(state) % (uint32_t(run.text.size) + 1);
                feature.end = feature.start + nextRandom(state) % 8;
            }
        }
        run.features = features;
        run.featureCount = nextRandom(state) % 3 + 1;
    });
}

TEST_CASE("random text shapes as HarfBuzz shapes it at instances of variable fonts") {
    // lib/font and HarfBuzz round the variation of an advance to whole units by different rules.
    constexpr float kAdvanceError = 1;
    TextComparison comparison = textComparisonCreate();
    for (const Sample& sample : kSamples) {
        CAPTURE(PrStringView(sample.file));
        const PrFont* font = nullptr;
        REQUIRE(prFontCreate(openFile(format("{}/{}", sample.directory, sample.file)), 0, nullptr, &font) ==
            PrStatus_Ok);
        for (uint32_t end = 0; end < 2 && prFontAxisCount(font) != 0; ++end) {
            Array<PrFontVariation> variations;
            for (uint32_t i = 0; i < prFontAxisCount(font); ++i) {
                PrFontAxis axis = prFontAxis(font, i);
                variations.push(PrFontVariation{axis.tag, (end == 0 ? axis.min : axis.max) * 0.75f + axis.defaultValue * 0.25f});
            }
            PrFontDerivation derivation = prFontDerivationDefault();
            derivation.variations = variations.data();
            derivation.variationCount = variations.count();
            const PrFont* instance = prFontCreateDerived(font, &derivation);
            CHECK(compareSample(comparison, sample, instance, true, kAdvanceError,
                [](const Sample&, PrTextRun&, uint32_t*) {}) == "");
            bool isVertical =
                sample.script == PrScript_Hira || sample.script == PrScript_Hani || sample.script == PrScript_Hang;
            if (isVertical) {
                CHECK(compareSample(comparison, sample, instance, true, kAdvanceError,
                    [](const Sample&, PrTextRun& run, uint32_t*) { run.axis = PrTextAxis_Vertical; }) == "");
            }
            prFontRelease(instance);
        }
        prFontRelease(font);
    }
    textComparisonDestroy(comparison);
}
