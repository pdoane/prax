// The fontconfig backend: a set asks fontconfig for families by name, for generic families, and for fallback. The
// families differ from one system to another, so the tests name the family that the system gives for a generic.

#include "pr/array.h"
#include "pr/font.h"
#include "pr/font_fontconfig.h"

#include "tools/harness/harness_files.h"

#include "tools/harness/test.h"

extern "C" int prTestFontFontconfigCApi(PrFileSystem* fs);

namespace pr_impl {

using namespace harness;
using namespace pr;

namespace {

// Returns the faces that `family` at `weight` matches in `set`, each holding a reference to its font that the caller
// releases.
Array<PrFontFace> matchAll(PrFontSet* set, PrFontFamily family, float weight) {
    PrFontStyle style = prFontStyleDefault();
    style.weight = weight;
    PrFontMatch* match = prFontMatchCreate();
    prFontSetMatch(set, family, &style, match);
    Array<PrFontFace> faces;
    for (uint32_t i = 0; i < prFontMatchFaceCount(match); ++i) {
        PrFontFace face = prFontMatchFace(match, i);
        if (face.font != nullptr)
            prFontRetain(face.font);
        faces.push(face);
    }
    prFontMatchDestroy(match);
    return faces;
}

// Releases the fonts of `faces`.
void release(const Array<PrFontFace>& faces) {
    for (const PrFontFace& face : faces)
        prFontRelease(face.font);
}

// A set with no fonts of its own, which asks the fontconfig system for every family.
struct SystemSet {
    PrFontSystem* system = prFontFontconfigCreate(systemFiles());
    PrFontSet* set = prFontSetCreate(nullptr);

    SystemSet() {
        REQUIRE(system != nullptr);
        prFontSetSetSystem(set, system);
    }
    ~SystemSet() {
        prFontSetDestroy(set);
        prFontSystemDestroy(system);
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public headers compile as C") {
    CHECK(prTestFontFontconfigCApi(systemFiles()) == 0);
}

TEST_CASE("the generic families are the families that fontconfig's configuration prefers for them") {
    SystemSet fonts;
    const PrFontGeneric generics[] = {
        PrFontGeneric_SansSerif, PrFontGeneric_Serif, PrFontGeneric_Monospace,
        PrFontGeneric_SystemUi,
    };
    for (PrFontGeneric generic : generics) {
        CAPTURE(generic);
        CHECK(prFontSetGenericFamily(fonts.set, generic).size != 0);
        Array<PrFontFace> faces = matchAll(fonts.set, prFontFamilyGeneric(generic), 400);
        CHECK(!faces.isEmpty());
        release(faces);
    }
    // A binding of the set's own comes before the system's.
    prFontSetSetGeneric(fonts.set, PrFontGeneric_Serif, "No Such Family Anywhere");
    CHECK(prFontSetGenericFamily(fonts.set, PrFontGeneric_Serif) == "No Such Family Anywhere");
}

TEST_CASE("a family that no set defines is the system's, read only when text matches it") {
    SystemSet fonts;
    PrRawString family = prRawStringCopy(prFontSetGenericFamily(fonts.set, PrFontGeneric_SansSerif));
    REQUIRE(prRawStringView(&family).size != 0);
    uint32_t before = prFontSetFaceCount(fonts.set);
    Array<PrFontFace> faces = matchAll(fonts.set, prFontFamilyFromName(prRawStringView(&family)), 400);
    CHECK(!faces.isEmpty());
    CHECK(prFontSetFaceCount(fonts.set) >= before);
    release(faces);
    prRawStringReset(&family);
    // A family that the system lacks matches nothing, rather than the family that fontconfig substitutes.
    CHECK(matchAll(fonts.set, prFontFamilyFromName("No Such Family Anywhere"), 400).isEmpty());
}

TEST_CASE("text that no fallback family serves falls back to the family that the system gives, asked once") {
    SystemSet fonts;
    // U+0416, a Cyrillic letter, in Russian.
    PrLocale russian = prLocaleFromTag("ru");
    REQUIRE(prFontSetRequestFallback(fonts.set, "\xD0\x96", russian, PrFontGeneric_SansSerif));
    REQUIRE(prFontSetFallbackCount(fonts.set) == 1);
    CHECK(prFontSetFallbackFamily(fonts.set, 0).family.size != 0);
    PrFontStyle style = prFontStyleDefault();
    PrFontMatch* match = prFontMatchCreate();
    prFontSetMatchFallback(fonts.set, 0, &style, match);
    bool served = false;
    for (uint32_t i = 0; i < prFontMatchFaceCount(match); ++i) {
        PrFontFace face = prFontMatchFace(match, i);
        served = served || prFontFaceServes(&face, 0x416);
    }
    CHECK(served);
    prFontMatchDestroy(match);
    CHECK_FALSE(prFontSetRequestFallback(fonts.set, "\xD0\x96", russian, PrFontGeneric_SansSerif));
    CHECK(prFontSetFallbackCount(fonts.set) == 1);
}

TEST_CASE("a cluster that no system font serves has no fallback family") {
    SystemSet fonts;
    // U+10FFFD, a private-use code point of plane 16.
    CHECK_FALSE(prFontSetRequestFallback(fonts.set, "\xF4\x8F\xBF\xBD", 0, PrFontGeneric_None));
    CHECK(prFontSetFallbackCount(fonts.set) == 0);
}
