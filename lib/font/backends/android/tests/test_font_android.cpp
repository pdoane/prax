// The Android backend: a set asks the system of a fonts.xml for families by name, for generic families, and for
// fallback. Each test builds a tree of its own in the form of /system, with etc/fonts.xml and fonts, from the fixture
// data/fonts.xml and fonts of Prax's test data, and points the system at it.

#include "pr/array.h"
#include "pr/blob.h"
#include "pr/file.h"
#include "pr/font.h"
#include "pr/font_android.h"
#include "pr/string.h"

#include "font/backends/android/src/font_android.h"

#include "tools/harness/test.h"

extern "C" int prTestFontAndroidCApi(void);

namespace pr_impl {

using namespace pr;

namespace {

// The fonts of Prax's test data that the fixture lists.
constexpr const char* kFixtureFonts[] = {
    "Ahem.ttf", "Arimo-Italic.ttf", "Arimo-Regular.ttf", "Cousine-Regular.ttf", "Tinos-Bold.ttf", "Tinos-Italic.ttf",
    "Tinos-Regular.ttf", "TwemojiSmileySbix.ttf",
};

// U+C548, a Hangul syllable that only the faces of TestCJK.ttc have, and U+1F603, an emoji that only
// TwemojiSmileySbix.ttf has.
constexpr const char* kHangul = "\xEC\x95\x88";
constexpr uint32_t kHangulCodePoint = 0xc548;
constexpr const char* kEmoji = "\xF0\x9F\x98\x83";
constexpr uint32_t kEmojiCodePoint = 0x1f603;

void put16(Array<uint8_t>& out, uint32_t value) {
    out.push(uint8_t(value >> 8));
    out.push(uint8_t(value));
}
void put32(Array<uint8_t>& out, uint32_t value) {
    put16(out, value >> 16);
    put16(out, value);
}
uint32_t be32(const Array<uint8_t>& bytes, uint32_t at) {
    return uint32_t(bytes[at]) << 24 | uint32_t(bytes[at + 1]) << 16 | uint32_t(bytes[at + 2]) << 8 | bytes[at + 3];
}
void set32(Array<uint8_t>& bytes, uint32_t at, uint32_t value) {
    for (uint32_t k = 0; k < 4; ++k)
        bytes[at + k] = uint8_t(value >> (24 - 8 * k));
}

// Returns the bytes of the file at `path`, or empty if it cannot be read.
Array<uint8_t> readFile(PrStringView path) {
    Array<uint8_t> bytes;
    if (PrBlob* file = prFileOpen(path)) {
        bytes.append(prBlobBytes(file));
        prBlobRelease(file);
    }
    return bytes;
}

// Returns a name table whose family (name 1) is the ASCII `family` and whose subfamily (name 2) is Regular, for the
// Windows platform in UTF-16.
Array<uint8_t> nameTable(PrStringView family) {
    PrStringView names[] = {family, "Regular"};
    Array<uint8_t> table;
    put16(table, 0);
    put16(table, 2);
    put16(table, 6 + 2 * 12);
    uint32_t offset = 0;
    for (uint32_t i = 0; i < 2; ++i) {
        put16(table, 3);
        put16(table, 1);
        put16(table, 0x409);
        put16(table, i + 1);
        put16(table, uint32_t(names[i].size * 2));
        put16(table, offset);
        offset += uint32_t(names[i].size * 2);
    }
    for (PrStringView name : names) {
        for (size_t i = 0; i < name.size; ++i)
            put16(table, uint8_t(name.data[i]));
    }
    return table;
}

// Returns the single font `font` with its name table replaced by `name`. The tables keep their order and the table
// directory its size, and the name table moves to the end.
Array<uint8_t> withName(const Array<uint8_t>& font, const Array<uint8_t>& name) {
    uint32_t count = uint32_t(font[4]) << 8 | font[5];
    Array<uint8_t> out;
    out.append(font.data(), 12 + count * 16);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t record = 12 + i * 16;
        uint32_t tag = be32(font, record);
        uint32_t start = be32(font, record + 8);
        uint32_t size = be32(font, record + 12);
        if (tag == PR_FONT_TAG('n', 'a', 'm', 'e'))
            continue;
        set32(out, record + 8, out.count());
        out.append(font.data() + start, size);
        while (out.count() % 4 != 0)
            out.push(0);
    }
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t record = 12 + i * 16;
        if (be32(font, record) != PR_FONT_TAG('n', 'a', 'm', 'e'))
            continue;
        set32(out, record + 8, out.count());
        set32(out, record + 12, name.count());
        out.append(name.data(), name.count());
        while (out.count() % 4 != 0)
            out.push(0);
    }
    return out;
}

// Returns a collection of the single fonts `fonts`, whose tables are offsets from the start of the collection.
Array<uint8_t> collectionOf(const Array<Array<uint8_t>>& fonts) {
    Array<uint8_t> out;
    put32(out, PR_FONT_TAG('t', 't', 'c', 'f'));
    put32(out, 0x00010000);
    put32(out, fonts.count());
    for (uint32_t i = 0; i < fonts.count(); ++i)
        put32(out, 0);
    for (uint32_t i = 0; i < fonts.count(); ++i) {
        const Array<uint8_t>& font = fonts[i];
        uint32_t start = out.count();
        set32(out, 12 + i * 4, start);
        out.append(font.data(), font.count());
        uint32_t count = uint32_t(font[4]) << 8 | font[5];
        for (uint32_t t = 0; t < count; ++t) {
            uint32_t at = start + 12 + t * 16 + 8;
            set32(out, at, be32(out, at) + start);
        }
        while (out.count() % 4 != 0)
            out.push(0);
    }
    return out;
}

// A tree in the form of /system under the tests' directory, named for its test: etc/fonts.xml and fonts.
struct Tree {
    String root;

    explicit Tree(PrStringView name) : root(concat(PR_FONT_ANDROID_TEST_DIR, "/", name)) {
        REQUIRE(prFileCreateDirectory(concat(root.view(), "/etc")));
        REQUIRE(prFileCreateDirectory(concat(root.view(), "/fonts")));
        prFileRemove(concat(root.view(), "/etc/fonts.xml"));
    }

    // Copies the fixture's fonts into the tree, and makes TestCJK.ttc.
    void addFonts() const {
        for (const char* font : kFixtureFonts) {
            String to = concat(root.view(), "/fonts/", font);
            prFileRemove(to);
            REQUIRE(prFileCopy(concat(PR_FONTS_DIR, "/", font), to) == PrStatus_Ok);
        }
        Array<uint8_t> korean = readFile(concat(PR_FONTS_DIR, "/NotoSansCJKkr-Regular-subset.otf"));
        REQUIRE(!korean.isEmpty());
        Array<Array<uint8_t>> faces;
        faces.push(withName(korean, nameTable("Test CJK JP")));
        faces.push(korean);
        faces.push(withName(korean, nameTable("Test Serif CJK KR")));
        Array<uint8_t> collection = collectionOf(faces);
        REQUIRE(prFileWrite(concat(root.view(), "/fonts/TestCJK.ttc"),
            PrByteView{collection.data(), collection.count()}));
    }

    // Copies a fonts.xml of the fixture data to etc/fonts.xml, or writes `text` there.
    void copyConfiguration(PrStringView fixture) const {
        String to = concat(root.view(), "/etc/fonts.xml");
        prFileRemove(to);
        REQUIRE(prFileCopy(concat(PR_FONT_ANDROID_DATA_DIR, "/", fixture), to) == PrStatus_Ok);
    }
    void writeConfiguration(PrStringView text) const {
        REQUIRE(prFileWrite(concat(root.view(), "/etc/fonts.xml"),
            PrByteView{reinterpret_cast<const uint8_t*>(text.data), text.size}));
    }
};

// A set with no fonts of its own over the system of a tree.
struct SystemSet {
    PrFontSystem* PR_NULLABLE system = nullptr;
    PrFontSet* set = prFontSetCreate(nullptr);

    explicit SystemSet(const Tree& tree) {
        FontAndroidRefusal refusal{};
        system = fontAndroidCreateAt(tree.root, &refusal);
        CAPTURE(refusal.message);
        REQUIRE(system != nullptr);
        prFontSetSetSystem(set, system);
    }
    ~SystemSet() {
        prFontSetDestroy(set);
        prFontSystemDestroy(system);
    }
};

// The fixture's tree, made for the test `name`.
Tree fixtureTree(PrStringView name) {
    Tree tree(name);
    tree.addFonts();
    tree.copyConfiguration("fonts.xml");
    return tree;
}

// A face that a match gave: its family and index, and its weight and slope.
struct Matched {
    String family;
    uint32_t index;
    float weight;
    PrFontSlope slope;
    bool serves;                    // serves the code point that the match was asked about
};

// Returns the faces that `family` in `style` matches in `set` that have their fonts, and whether each serves
// `codePoint`.
Array<Matched> matchAll(PrFontSet* set, PrFontFamily family, float weight = 400, PrFontSlope slope = PrFontSlope_Normal,
        uint32_t codePoint = 'a') {
    PrFontStyle style = prFontStyleDefault();
    style.weight = weight;
    style.slope = slope;
    PrFontMatch* match = prFontMatchCreate();
    prFontSetMatch(set, family, &style, match);
    Array<Matched> faces;
    for (uint32_t i = 0; i < prFontMatchFaceCount(match); ++i) {
        PrFontFace face = prFontMatchFace(match, i);
        if (face.font == nullptr)
            continue;
        PrFontInfo info = prFontInfo(face.font);
        faces.push(Matched{
            String::adopt(prFontFamilyName(face.font)), prFontIndex(face.font), info.weightMin,
            info.slope, prFontFaceServes(&face, codePoint),
        });
    }
    prFontMatchDestroy(match);
    return faces;
}

// Returns the fallback family that the system gives for `text` in `locale` and `generic`, or the empty string if it
// gives none.
String fallbackFor(const Tree& tree, PrStringView text, PrStringView locale, PrFontGeneric generic = PrFontGeneric_None) {
    SystemSet fonts(tree);
    if (!prFontSetRequestFallback(fonts.set, text, locale.size != 0 ? prLocaleFromTag(locale) : 0, generic))
        return String("");
    REQUIRE(prFontSetFallbackCount(fonts.set) == 1);
    return String(prFontSetFallbackFamily(fonts.set, 0).family);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("android fonts: the public headers compile as C") {
    CHECK(prTestFontAndroidCApi() == 0);
}

TEST_CASE("android fonts: a family is a named family, an alias, or the family that its fonts read as") {
    Tree tree = fixtureTree("families");
    SystemSet fonts(tree);
    Array<Matched> sans = matchAll(fonts.set, prFontFamilyFromName("sans-serif"));
    REQUIRE(sans.count() == 1);
    CHECK(sans[0].family == "Arimo");
    // Names are matched ignoring case, and an alias may name another alias.
    Array<Matched> upper = matchAll(fonts.set, prFontFamilyFromName("SERIF"));
    REQUIRE(upper.count() == 1);
    CHECK(upper[0].family == "Tinos");
    Array<Matched> helvetica = matchAll(fonts.set, prFontFamilyFromName("helvetica"));
    REQUIRE(helvetica.count() == 1);
    CHECK(helvetica[0].family == "Arimo");
    // Text names the families that the fonts read as, such as Roboto on a device.
    Array<Matched> tinos = matchAll(fonts.set, prFontFamilyFromName("Tinos"), 700);
    REQUIRE(tinos.count() == 1);
    CHECK(tinos[0].family == "Tinos");
    CHECK(tinos[0].weight == 700);
    // A family that the system lacks, a family whose files are missing, and a font of an ignored family match nothing.
    CHECK(matchAll(fonts.set, prFontFamilyFromName("No Such Family Anywhere")).isEmpty());
    CHECK(matchAll(fonts.set, prFontFamilyFromName("missing-files")).isEmpty());
    CHECK(matchAll(fonts.set, prFontFamilyFromName("Ahem")).isEmpty());
}

TEST_CASE("android fonts: the generic families are fonts.xml's named families, and the emoji family is its und-Zsye") {
    Tree tree = fixtureTree("generics");
    SystemSet fonts(tree);
    struct Expected {
        PrFontGeneric generic;
        PrStringView family;
    };
    const Expected expected[] = {
        {PrFontGeneric_SansSerif, "sans-serif"}, {PrFontGeneric_Serif, "serif"},
        {PrFontGeneric_Monospace, "monospace"}, {PrFontGeneric_SystemUi, "sans-serif"},
        {PrFontGeneric_UiSerif, "serif"}, {PrFontGeneric_UiSansSerif, "sans-serif"},
        {PrFontGeneric_UiMonospace, "monospace"}, {PrFontGeneric_UiRounded, "sans-serif"},
        {PrFontGeneric_Emoji, "twemoji_smiley-sbix"}, {PrFontGeneric_Cursive, ""}, {PrFontGeneric_Math, ""},
    };
    for (const Expected& e : expected) {
        CAPTURE(e.generic);
        CHECK(prFontSetGenericFamily(fonts.set, e.generic) == e.family);
    }
    Array<Matched> monospace = matchAll(fonts.set, prFontFamilyGeneric(PrFontGeneric_Monospace));
    REQUIRE(monospace.count() == 1);
    CHECK(monospace[0].family == "Cousine");
    Array<Matched> emoji = matchAll(fonts.set, prFontFamilyGeneric(PrFontGeneric_Emoji), 400, PrFontSlope_Normal,
        kEmojiCodePoint);
    REQUIRE(emoji.count() == 1);
    CHECK(emoji[0].serves);
}

TEST_CASE("android fonts: a family's faces match by weight and slope, and an alias with a weight is that weight") {
    Tree tree = fixtureTree("styles");
    SystemSet fonts(tree);
    Array<Matched> regular = matchAll(fonts.set, prFontFamilyFromName("serif"));
    REQUIRE(regular.count() == 1);
    CHECK(regular[0].weight == 400);
    CHECK(regular[0].slope == PrFontSlope_Normal);
    Array<Matched> bold = matchAll(fonts.set, prFontFamilyFromName("serif"), 700);
    REQUIRE(bold.count() == 1);
    CHECK(bold[0].weight == 700);
    Array<Matched> italic = matchAll(fonts.set, prFontFamilyFromName("serif"), 400, PrFontSlope_Italic);
    REQUIRE(italic.count() == 1);
    CHECK(italic[0].slope == PrFontSlope_Italic);
    Array<Matched> sansItalic = matchAll(fonts.set, prFontFamilyFromName("sans-serif"), 400, PrFontSlope_Italic);
    REQUIRE(sansItalic.count() == 1);
    CHECK(sansItalic[0].slope == PrFontSlope_Italic);
    // serif-bold is serif at 700, whatever weight the style asks for.
    Array<Matched> aliased = matchAll(fonts.set, prFontFamilyFromName("serif-bold"));
    REQUIRE(aliased.count() == 1);
    CHECK(aliased[0].family == "Tinos");
    CHECK(aliased[0].weight == 700);
}

TEST_CASE("android fonts: a cluster falls back to the first family that serves it, preferring the family of its locale") {
    Tree tree = fixtureTree("fallback");
    // Both CJK families serve the syllable. The ja family comes first in fonts.xml, and Korean text prefers ko's.
    CHECK(fallbackFor(tree, kHangul, "") == "Test CJK JP");
    CHECK(fallbackFor(tree, kHangul, "ja") == "Test CJK JP");
    CHECK(fallbackFor(tree, kHangul, "ko") == "Noto Sans CJK KR");
    CHECK(fallbackFor(tree, kHangul, "ko-KR") == "Noto Sans CJK KR");
    // Serif text takes the font that is the fallback for serif.
    CHECK(fallbackFor(tree, kHangul, "ko", PrFontGeneric_Serif) == "Test Serif CJK KR");
    // An emoji falls back to the emoji family, whose ignored family before it is left out. With its variation selector,
    // the selector needs no glyph.
    CHECK(fallbackFor(tree, kEmoji, "") == "twemoji_smiley-sbix");
    CHECK(fallbackFor(tree, "\xF0\x9F\x98\x83\xEF\xB8\x8F", "en") == "twemoji_smiley-sbix");
    // A cluster that the named family serves falls back to it, and one that no font serves to nothing.
    CHECK(fallbackFor(tree, "\xC3\xA9", "ja", PrFontGeneric_Serif) == "serif");
    CHECK(fallbackFor(tree, "\xF4\x8F\xBF\xBD", "") == "");
}

TEST_CASE("android fonts: the face of a collection is the one at its index") {
    Tree tree = fixtureTree("collection");
    SystemSet fonts(tree);
    PrLocale korean = prLocaleFromTag("ko");
    REQUIRE(prFontSetRequestFallback(fonts.set, kHangul, korean, PrFontGeneric_None));
    REQUIRE(prFontSetRequestFallback(fonts.set, kHangul, korean, PrFontGeneric_Serif));
    REQUIRE(prFontSetFallbackCount(fonts.set) == 2);
    PrFontStyle style = prFontStyleDefault();
    struct Expected {
        PrStringView family;
        uint32_t index;
    };
    const Expected expected[] = {{"Noto Sans CJK KR", 1}, {"Test Serif CJK KR", 2}};
    for (uint32_t i = 0; i < 2; ++i) {
        CAPTURE(i);
        PrFontMatch* match = prFontMatchCreate();
        prFontSetMatchFallback(fonts.set, i, &style, match);
        REQUIRE(prFontMatchFaceCount(match) == 1);
        PrFontFace face = prFontMatchFace(match, 0);
        REQUIRE(face.font != nullptr);
        CHECK(prFontIndex(face.font) == expected[i].index);
        CHECK(String::adopt(prFontFamilyName(face.font)) == expected[i].family);
        CHECK(prFontFaceServes(&face, kHangulCodePoint));
        prFontMatchDestroy(match);
    }
    // A face of the collection asked for by name is the one that reads as it.
    Array<Matched> japanese = matchAll(fonts.set, prFontFamilyFromName("Test CJK JP"), 400, PrFontSlope_Normal,
        kHangulCodePoint);
    REQUIRE(japanese.count() == 1);
    CHECK(japanese[0].index == 0);
    CHECK(japanese[0].serves);
}

TEST_CASE("android fonts: without fonts.xml, the families are those that the files of fonts read as") {
    Tree tree("scan");
    tree.addFonts();
    SystemSet fonts(tree);
    Array<Matched> tinos = matchAll(fonts.set, prFontFamilyFromName("Tinos"), 700);
    REQUIRE(tinos.count() == 1);
    CHECK(tinos[0].weight == 700);
    // No family is one that Android names for sans-serif, so it is the first family, by the names of the files.
    CHECK(prFontSetGenericFamily(fonts.set, PrFontGeneric_SansSerif) == "Ahem");
    CHECK(prFontSetGenericFamily(fonts.set, PrFontGeneric_Monospace) == "");
    CHECK(fallbackFor(tree, kHangul, "") == "Test CJK JP");
    CHECK(fallbackFor(tree, kEmoji, "") == "twemoji_smiley-sbix");
    // A tree with neither fonts.xml nor fonts has no system.
    Tree empty("empty");
    FontAndroidRefusal refusal{};
    CHECK(fontAndroidCreateAt(empty.root, &refusal) == nullptr);
    CHECK(refusal.status == PrStatus_NotFound);
}

TEST_CASE("android fonts: a fonts.xml that does not read is refused, with where, rather than scanned or empty") {
    Tree tree("malformed");
    tree.addFonts();
    struct Case {
        PrStringView fixture;           // a file of the fixture data, or empty for `text`
        PrStringView text;
        PrStringView message;           // the start of the refusal's message, or empty for the parser's own
        uint32_t line;
    };
    const Case cases[] = {
        {"malformed.xml", "", "", 9},
        {"", "<?xml version=\"1.0\"?>\n<fonts>\n</fonts>\n", "the root of fonts.xml is not familyset", 2},
        {
            "", "<familyset>\n<family name=\"serif\">\n<font weight=\"bold\">Tinos-Bold.ttf</font>\n</family>\n</familyset>\n",
            "a font's weight is not a number", 3,
        },
        {
            "", "<familyset>\n<family lang=\"ja\">\n<font index=\"-1\">TestCJK.ttc</font>\n</family>\n</familyset>\n",
            "a font's index is not a number", 3,
        },
        {
            "", "<familyset>\n<family name=\"serif\">\n<font weight=\"400\">  </font>\n</family>\n</familyset>\n",
            "a font names no file", 3,
        },
        {"", "", "", 1},
    };
    for (const Case& c : cases) {
        CAPTURE(c.fixture);
        CAPTURE(c.text);
        if (c.fixture.size != 0)
            tree.copyConfiguration(c.fixture);
        else
            tree.writeConfiguration(c.text);
        FontAndroidRefusal refusal{};
        CHECK(fontAndroidCreateAt(tree.root, &refusal) == nullptr);
        CHECK(refusal.status == PrStatus_Syntax);
        CHECK(refusal.message.size != 0);
        if (c.message.size != 0)
            CHECK(refusal.message == c.message);
        CHECK(refusal.line == c.line);
    }
}
