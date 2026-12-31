// The Android backend: a set asks the system for families by name, for generic families, and for fallback. The families
// differ from one maker's devices to another's, so the tests name the family that the system gives for a generic.

#include "pr/font.h"
#include "pr/font_android.h"
#include "pr/locale.h"

#include "tools/harness/harness_files.h"

#include "tools/harness/test.h"

extern "C" int prTestFontAndroidCApi(PrFileSystem* fs);

namespace pr_impl {

using namespace harness;

namespace {

// A set with no fonts of its own, which asks Android's system for every family.
struct SystemSet {
    PrFontSystem* system = prFontAndroidCreate(systemFiles());
    PrFontSet* set = prFontSetCreate(nullptr);
    PrFontMatch* match = prFontMatchCreate();

    SystemSet() {
        REQUIRE(system != nullptr);
        prFontSetSetSystem(set, system);
    }
    ~SystemSet() {
        prFontMatchDestroy(match);
        prFontSetDestroy(set);
        prFontSystemDestroy(system);
    }

    // Returns the number of faces that `family` matches at `weight`, which `match` then holds.
    uint32_t matchFamily(PrFontFamily family, float weight = 400) {
        PrFontStyle style = prFontStyleDefault();
        style.weight = weight;
        prFontMatchClear(match);
        prFontSetMatch(set, family, &style, match);
        return prFontMatchFaceCount(match);
    }

    // Returns true if the newest fallback family serves `codePoint`.
    bool fallbackServes(uint32_t codePoint) {
        PrFontStyle style = prFontStyleDefault();
        prFontMatchClear(match);
        prFontSetMatchFallback(set, prFontSetFallbackCount(set) - 1, &style, match);
        for (uint32_t i = 0; i < prFontMatchFaceCount(match); ++i) {
            PrFontFace face = prFontMatchFace(match, i);
            if (prFontFaceServes(&face, codePoint))
                return true;
        }
        return false;
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public headers compile as C") {
    CHECK(prTestFontAndroidCApi(systemFiles()) == 0);
}

TEST_CASE("the generic families are the families that Android sets them in") {
    SystemSet fonts;
    const PrFontGeneric generics[] = {
        PrFontGeneric_SansSerif, PrFontGeneric_Serif, PrFontGeneric_Monospace,
        PrFontGeneric_SystemUi, PrFontGeneric_UiMonospace,
    };
    for (PrFontGeneric generic : generics) {
        CAPTURE(generic);
        CHECK(prFontSetGenericFamily(fonts.set, generic).size != 0);
        REQUIRE(fonts.matchFamily(prFontFamilyGeneric(generic)) != 0);
        PrFontFace face = prFontMatchFace(fonts.match, 0);
        CHECK(prFontFaceServes(&face, 'A'));
    }
    CHECK(prFontSetGenericFamily(fonts.set, PrFontGeneric_Serif) !=
        prFontSetGenericFamily(fonts.set, PrFontGeneric_SansSerif));
    // Android tells no family for mathematics apart.
    CHECK(prFontSetGenericFamily(fonts.set, PrFontGeneric_Math).size == 0);
}

TEST_CASE("a generic family has its own bold, without synthesis") {
    SystemSet fonts;
    REQUIRE(fonts.matchFamily(prFontFamilyGeneric(PrFontGeneric_SansSerif), 700) != 0);
    float bold = prFontGlyphAdvance(prFontMatchFace(fonts.match, 0).font,
        prFontCodePointGlyph(prFontMatchFace(fonts.match, 0).font, 'n'), 100);
    REQUIRE(fonts.matchFamily(prFontFamilyGeneric(PrFontGeneric_SansSerif), 400) != 0);
    float regular = prFontGlyphAdvance(prFontMatchFace(fonts.match, 0).font,
        prFontCodePointGlyph(prFontMatchFace(fonts.match, 0).font, 'n'), 100);
    CHECK(bold != regular);
}

TEST_CASE("the emoji family draws in color") {
    SystemSet fonts;
    REQUIRE(fonts.matchFamily(prFontFamilyGeneric(PrFontGeneric_Emoji)) != 0);
    PrFontFace face = prFontMatchFace(fonts.match, 0);
    CHECK((face.flags & PrFontFaceFlag_Emoji) != 0);
    CHECK(prFontFaceServes(&face, 0x1f600));
}

TEST_CASE("a family is found by the name that its files read as, whether or not a generic family gave it") {
    PrRawString serif = prRawStringNull();
    {
        SystemSet fonts;
        serif = prRawStringCopy(prFontSetGenericFamily(fonts.set, PrFontGeneric_Serif));
        CHECK(fonts.matchFamily(prFontFamilyFromName(prRawStringView(&serif))) != 0);
    }
    // Another system, which has given no family yet, lists the installed fonts.
    SystemSet fonts;
    CHECK(fonts.matchFamily(prFontFamilyFromName(prRawStringView(&serif))) != 0);
    CHECK(fonts.matchFamily(prFontFamilyFromName("No Such Family Anywhere")) == 0);
    prRawStringReset(&serif);
}

TEST_CASE("text falls back to a family that serves it, once for each locale") {
    SystemSet fonts;
    // U+0E01, a Thai letter.
    PrLocale thai = prLocaleFromTag("th");
    REQUIRE(prFontSetRequestFallback(fonts.set, "\xe0\xb8\x81", thai, PrFontGeneric_None));
    CHECK(fonts.fallbackServes(0x0e01));
    CHECK_FALSE(prFontSetRequestFallback(fonts.set, "\xe0\xb8\x81", thai, PrFontGeneric_None));
    // U+9AA8, an ideograph that Japanese and Simplified Chinese fonts draw differently.
    const char* bone = "\xe9\xaa\xa8";
    REQUIRE(prFontSetRequestFallback(fonts.set, bone, prLocaleFromTag("ja"), PrFontGeneric_None));
    CHECK(fonts.fallbackServes(0x9aa8));
    PrRawString japanese = prRawStringCopy(prFontSetFallbackFamily(fonts.set, 1).family);
    REQUIRE(prFontSetRequestFallback(fonts.set, bone, prLocaleFromTag("zh-Hans"), PrFontGeneric_None));
    CHECK(fonts.fallbackServes(0x9aa8));
    CHECK(prFontSetFallbackFamily(fonts.set, 2).family != prRawStringView(&japanese));
    prRawStringReset(&japanese);
}

TEST_CASE("an emoji sequence falls back to the font of its emoji") {
    SystemSet fonts;
    // U+1F468 U+200D U+2764 U+FE0F U+200D U+1F468, a couple with a heart.
    const char* couple = "\xf0\x9f\x91\xa8\xe2\x80\x8d\xe2\x9d\xa4\xef\xb8\x8f\xe2\x80\x8d\xf0\x9f\x91\xa8";
    REQUIRE(prFontSetRequestFallback(fonts.set, couple, 0, PrFontGeneric_None));
    CHECK(fonts.fallbackServes(0x1f468));
}

TEST_CASE("a cluster that no system font serves has no fallback family") {
    SystemSet fonts;
    // U+10FFFD, a private-use code point of plane 16.
    CHECK_FALSE(prFontSetRequestFallback(fonts.set, "\xf4\x8f\xbf\xbd", 0, PrFontGeneric_None));
    CHECK(prFontSetFallbackCount(fonts.set) == 0);
}
