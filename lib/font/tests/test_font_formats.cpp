// The font formats that are not sfnt: bare CFF and Type 1, which a font converts, and the glyph names, encodings and
// CIDs that PDF selects glyphs by.

#include "pr/align.h"
#include "pr/array.h"
#include "pr/blob.h"
#include "pr/float.h"
#include "pr/font.h"
#include "pr/font_glyph_name.h"
#include "pr/path.h"
#include "pr/string.h"

#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

using namespace pr;

namespace {

Array<uint8_t> fontFile(PrStringView name) {
    return readFile(format("{}/{}", PR_FONTS_DIR, name));
}

uint32_t be32(const uint8_t* bytes) {
    return uint32_t(bytes[0]) << 24 | uint32_t(bytes[1]) << 16 | uint32_t(bytes[2]) << 8 | bytes[3];
}

// Returns the bytes of the table `tag` of the sfnt.
Array<uint8_t> tableOf(const Array<uint8_t>& font, uint32_t tag) {
    uint32_t count = uint32_t(font[4]) << 8 | font[5];
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* record = font.data() + 12 + 16 * i;
        if (be32(record) == tag) {
            Array<uint8_t> out;
            out.append(font.data() + be32(record + 8), be32(record + 12));
            return out;
        }
    }
    return {};
}

// Returns an sfnt of `version` that holds `count` tables, whose tags are in increasing order.
Array<uint8_t> sfntOf(uint32_t version, const uint32_t* tags, const Array<uint8_t>* tables, uint32_t count) {
    Array<uint8_t> out;
    auto push32 = [&](uint32_t value) {
        for (int32_t shift = 24; shift >= 0; shift -= 8)
            out.push(uint8_t(value >> shift));
    };
    push32(version);
    out.push(uint8_t(count >> 8));
    out.push(uint8_t(count));
    for (uint32_t i = 0; i < 6; ++i)
        out.push(0);
    uint32_t offset = 12 + 16 * count;
    for (uint32_t i = 0; i < count; ++i) {
        push32(tags[i]);
        push32(0);
        push32(offset);
        push32(tables[i].count());
        offset += alignUp(tables[i].count(), 4u);
    }
    for (uint32_t i = 0; i < count; ++i) {
        out.append(tables[i].data(), tables[i].count());
        while (out.count() % 4 != 0)
            out.push(0);
    }
    return out;
}

const PrFont* createFont(const Array<uint8_t>& bytes) {
    const PrFont* font = nullptr;
    const PrBlob* blob = prBlobCopy(PrByteView{bytes.data(), bytes.count()});
    PrStatus status = prFontCreate(blob, 0, nullptr, &font);
    prBlobRelease(blob);
    REQUIRE(status == PrStatus_Ok);
    return font;
}

struct Outline {
    Array<PrPathVerb> verbs;
    Array<PrVec2> points;
};

Outline outlineOf(const PrFont* font, uint16_t glyph) {
    PrPath* path = prPathCreate();
    prFontGlyphOutline(font, glyph, 0, prAffine2Identity(), path);
    Outline out;
    out.verbs.append(prPathVerbs(path), prPathVerbCount(path));
    out.points.append(prPathPoints(path), prPathPointCount(path));
    prPathDestroy(path);
    return out;
}

// The encryption of Type 1 (7.1), which the font decrypts, after four random bytes of which the first is `first`.
Array<uint8_t> encrypt(const Array<uint8_t>& plain, uint16_t key, uint8_t first = 0) {
    Array<uint8_t> out;
    uint16_t r = key;
    for (uint32_t i = 0; i < 4 + plain.count(); ++i) {
        uint8_t p = i == 0 ? first : i < 4 ? uint8_t(i) : plain[i - 4];
        uint8_t c = uint8_t(p ^ (r >> 8));
        r = uint16_t((c + r) * 52845u + 22719u);
        out.push(c);
    }
    return out;
}

// Returns the Type 1 charstring of `program`, operands and operators separated by spaces, encrypted with lenIV 4, or in
// the clear for a `lenIV` of -1.
Array<uint8_t> charString(PrStringView program, int32_t lenIV) {
    struct Op {
        const char* name;
        uint8_t code;
        bool escape;
    };
    static const Op ops[] = {
        {"hstem", 1, false}, {"vstem", 3, false}, {"vmoveto", 4, false}, {"rlineto", 5, false},
        {"hlineto", 6, false}, {"vlineto", 7, false}, {"rrcurveto", 8, false}, {"closepath", 9, false},
        {"callsubr", 10, false}, {"return", 11, false}, {"hsbw", 13, false}, {"endchar", 14, false},
        {"rmoveto", 21, false}, {"hmoveto", 22, false}, {"vhcurveto", 30, false}, {"hvcurveto", 31, false},
        {"seac", 6, true}, {"sbw", 7, true}, {"div", 12, true}, {"callothersubr", 16, true}, {"pop", 17, true},
        {"setcurrentpoint", 33, true},
    };
    Array<uint8_t> plain;
    size_t at = 0;
    while (at < program.size) {
        size_t end = at;
        while (end < program.size && program.data[end] != ' ')
            ++end;
        PrStringView word{program.data + at, end - at};
        at = end + 1;
        bool found = false;
        for (const Op& op : ops) {
            if (word == PrStringView{op.name}) {
                if (op.escape)
                    plain.push(12);
                plain.push(op.code);
                found = true;
            }
        }
        if (found)
            continue;
        int32_t value = 0;
        bool negative = word.size != 0 && word.data[0] == '-';
        for (size_t i = negative ? 1 : 0; i < word.size; ++i)
            value = value * 10 + (word.data[i] - '0');
        value = negative ? -value : value;
        if (value >= -107 && value <= 107) {
            plain.push(uint8_t(value + 139));
        } else if (value >= 108 && value <= 1131) {
            plain.push(uint8_t((value - 108) / 256 + 247));
            plain.push(uint8_t((value - 108) % 256));
        } else if (value <= -108 && value >= -1131) {
            plain.push(uint8_t((-value - 108) / 256 + 251));
            plain.push(uint8_t((-value - 108) % 256));
        } else {
            plain.push(255);
            for (int32_t shift = 24; shift >= 0; shift -= 8)
                plain.push(uint8_t(uint32_t(value) >> shift));
        }
    }
    return lenIV < 0 ? plain : encrypt(plain, 4330);
}

void appendText(Array<uint8_t>& out, PrStringView text) {
    out.append(reinterpret_cast<const uint8_t*>(text.data), uint32_t(text.size));
}

// Appends an entry whose charstring is `program`: `prefix length RD bytes suffix`.
void appendEntry(Array<uint8_t>& out, PrStringView prefix, PrStringView program, PrStringView suffix, int32_t lenIV) {
    Array<uint8_t> code = charString(program, lenIV);
    appendText(out, format("{} {} RD ", prefix, code.count()));
    out.append(code.data(), code.count());
    appendText(out, format(" {}\n", suffix));
}

// The form that a Type 1 font's encrypted part takes.
enum {
    Form_Binary,
    Form_Hex,
    Form_Pfb,
};
typedef uint8_t Form;

// How a test's Type 1 font is written.
struct Type1Options {
    PrStringView matrix = "[0.001 0 0 0.001 0 0]"; // the FontMatrix
    int32_t lenIV = 4;                             // 4, or -1 for charstrings in the clear
    uint8_t firstRandom = 0;                       // the first of the encrypted part's random bytes
    bool lowResolutionSubrs = false;               // a second Subrs, for devices of low resolution, as some fonts have
};

// Returns a Type 1 font of five glyphs: .notdef; a square; A, a triangle; acute; Aacute, A and acute by seac; and bump,
// whose top is a flex. Its encoding gives A to 65, square to 66 and 68, Aacute to 67 and bump to 69. Its unused
// subroutine 3 holds the number -99, whose byte in the clear is a parenthesis.
Array<uint8_t> type1Font(Form form, const Type1Options& options = {}) {
    int32_t lenIV = options.lenIV;
    Array<uint8_t> clear;
    appendText(clear, "%!PS-AdobeFont-1.0: TestOne 001\n"
        "11 dict begin\n"
        "/FontName /TestOne def\n");
    appendText(clear, format("/FontMatrix {} readonly def\n", options.matrix));
    appendText(clear, "/FontBBox {0 -10 600 900} readonly def\n"
        "/Encoding 256 array\n"
        "0 1 255 {1 index exch /.notdef put} for\n"
        "dup 65 /A put\n"
        "dup 66 /square put\n"
        "dup 67 /Aacute put\n"
        "dup 68 /square put\n"
        "dup 69 /bump put\n"
        "readonly def\n"
        "currentdict end\n"
        "currentfile eexec\n");
    Array<uint8_t> secret;
    appendText(secret, "dup /Private 8 dict dup begin\n"
        "/RD{string currentfile exch readstring pop}executeonly def\n"
        "/ND{noaccess def}executeonly def\n"
        "/NP{noaccess put}executeonly def\n");
    appendText(secret, format("/lenIV {} def\n/Subrs 5 array\n", lenIV));
    auto appendSubrs = [&](PrStringView square) {
        appendEntry(secret, "dup 0", "3 0 callothersubr pop pop setcurrentpoint return", "NP", lenIV);
        appendEntry(secret, "dup 1", "0 1 callothersubr return", "NP", lenIV);
        appendEntry(secret, "dup 2", "0 2 callothersubr return", "NP", lenIV);
        appendEntry(secret, "dup 3", "-99 0 rmoveto return", "NP", lenIV);
        appendEntry(secret, "dup 4", square, "NP", lenIV);
    };
    appendSubrs("500 hlineto 500 vlineto -500 hlineto closepath return");
    if (options.lowResolutionSubrs) {
        appendText(secret, "ND\n/Subrs 5 array\n");
        appendSubrs("100 hlineto 100 vlineto -100 hlineto closepath return");
    }
    appendText(secret, "ND\n2 index /CharStrings 6 dict dup begin\n");
    appendEntry(secret, "/.notdef", "0 250 hsbw endchar", "ND", lenIV);
    appendEntry(secret, "/square", "50 600 hsbw 0 100 rmoveto 4 callsubr endchar", "ND", lenIV);
    appendEntry(secret, "/A", "0 500 hsbw 0 0 rmoveto 250 700 rlineto 250 -700 rlineto closepath endchar", "ND", lenIV);
    appendEntry(secret, "/acute", "100 300 hsbw 0 750 rmoveto 100 0 rlineto -50 100 rlineto closepath endchar", "ND", lenIV);
    appendEntry(secret, "/Aacute", "0 500 hsbw 100 150 0 65 194 seac", "ND", lenIV);
    // A flex from (0, 100) through (50, 120) and (100, 120) to (100, 100), as its reference point and six points.
    appendEntry(secret, "/bump",
        "0 400 hsbw 0 0 rmoveto 0 100 rlineto 1 callsubr 50 20 rmoveto 2 callsubr -50 0 rmoveto 2 callsubr "
            "25 0 rmoveto 2 callsubr 25 0 rmoveto 2 callsubr 25 0 rmoveto 2 callsubr 25 0 rmoveto 2 callsubr "
            "0 -20 rmoveto 2 callsubr 50 100 100 0 callsubr 0 -100 rlineto closepath endchar", "ND", lenIV);
    appendText(secret, "end\nend\nreadonly put\nnoaccess put\ndup/FontName get exch definefont pop\n"
        "mark currentfile closefile\n");
    Array<uint8_t> encrypted = encrypt(secret, 55665, options.firstRandom);
    Array<uint8_t> trailer;
    for (uint32_t i = 0; i < 8; ++i)
        appendText(trailer, "0000000000000000000000000000000000000000000000000000000000000000\n");
    appendText(trailer, "cleartomark\n");

    Array<uint8_t> out;
    if (form == Form_Pfb) {
        auto segment = [&](uint8_t type, const Array<uint8_t>& data) {
            out.push(0x80);
            out.push(type);
            for (uint32_t shift = 0; shift < 32; shift += 8)
                out.push(uint8_t(data.count() >> shift));
            out.append(data.data(), data.count());
        };
        segment(1, clear);
        segment(2, encrypted);
        segment(1, trailer);
        out.push(0x80);
        out.push(3);
        return out;
    }
    out.append(clear.data(), clear.count());
    if (form == Form_Hex) {
        static const char digits[] = "0123456789abcdef";
        for (uint32_t i = 0; i < encrypted.count(); ++i) {
            out.push(uint8_t(digits[encrypted[i] >> 4]));
            out.push(uint8_t(digits[encrypted[i] & 15]));
            if (i % 32 == 31)
                out.push('\n');
        }
        out.push('\n');
    } else {
        out.append(encrypted.data(), encrypted.count());
    }
    out.append(trailer.data(), trailer.count());
    return out;
}

// Appends an INDEX of `items` to a CFF font, with offsets of one byte.
void appendIndex(Array<uint8_t>& out, const PrByteView* items, uint32_t count) {
    out.push(0);
    out.push(uint8_t(count));
    if (count == 0)
        return;
    out.push(1);
    uint32_t offset = 1;
    out.push(uint8_t(offset));
    for (uint32_t i = 0; i < count; ++i) {
        offset += uint32_t(items[i].size);
        out.push(uint8_t(offset));
    }
    for (uint32_t i = 0; i < count; ++i)
        out.append(items[i].data, uint32_t(items[i].size));
}

// Appends a DICT's operand in five bytes, whatever its value.
void appendDictInt(Array<uint8_t>& out, uint32_t value) {
    out.push(29);
    for (int32_t shift = 24; shift >= 0; shift -= 8)
        out.push(uint8_t(value >> shift));
}

// Returns a bare CFF font of three glyphs, whose Private DICT is `privateDict`: .notdef; glyph 1, a triangle of the
// default width; and glyph 2, a triangle whose charstring gives its width as 50 past the nominal width.
Array<uint8_t> cffFont(PrByteView privateDict) {
    const uint8_t notdef[] = {14};
    // 0 0 rmoveto 100 0 rlineto 0 100 rlineto endchar, and before it the width 50.
    const uint8_t triangle[] = {139, 139, 21, 239, 139, 5, 139, 239, 5, 14};
    const uint8_t wide[] = {189, 139, 139, 21, 239, 139, 5, 139, 239, 5, 14};
    const uint8_t name[] = {'T'};
    // The Top DICT's CharStrings and Private operators, whose offsets are filled in below.
    Array<uint8_t> top;
    appendDictInt(top, 0);
    top.push(17);
    appendDictInt(top, uint32_t(privateDict.size));
    appendDictInt(top, 0);
    top.push(18);
    Array<uint8_t> out;
    const uint8_t header[] = {1, 0, 4, 1};
    out.append(header, 4);
    PrByteView names[] = {PrByteView{name, 1}};
    appendIndex(out, names, 1);
    uint32_t topAt = out.count() + 5;
    PrByteView tops[] = {PrByteView{top.data(), top.count()}};
    appendIndex(out, tops, 1);
    appendIndex(out, nullptr, 0);
    appendIndex(out, nullptr, 0);
    uint32_t charStrings = out.count();
    PrByteView glyphs[] = {
        PrByteView{notdef, sizeof(notdef)}, PrByteView{triangle, sizeof(triangle)},
        PrByteView{wide, sizeof(wide)},
    };
    appendIndex(out, glyphs, 3);
    uint32_t privateAt = out.count();
    out.append(privateDict.data, uint32_t(privateDict.size));
    for (uint32_t shift = 0; shift < 32; shift += 8) {
        out[topAt + 4 - shift / 8] = uint8_t(charStrings >> shift);
        out[topAt + 15 - shift / 8] = uint8_t(privateAt >> shift);
    }
    return out;
}

void checkBounds(const PrFont* font, uint16_t glyph, PrRect expected) {
    PrRect bounds = prFontGlyphBounds(font, glyph);
    CHECK(bounds.left == doctest::Approx(expected.left));
    CHECK(bounds.top == doctest::Approx(expected.top));
    CHECK(bounds.right == doctest::Approx(expected.right));
    CHECK(bounds.bottom == doctest::Approx(expected.bottom));
}

// Returns a CID-keyed Type 1 font (CIDFontType 0) of CIDs 0 to 3, with its data in binary, or in hexadecimal if `hex`.
// CID 0 is .notdef, CID 1 a square that a subroutine of its font dictionary draws, in the first font dictionary, whose
// charstrings are encrypted and whose matrix is 0.001; CID 2 has no charstring; and CID 3 is a triangle, in the second
// font dictionary, whose charstrings are in the clear and whose matrix is 0.002.
Array<uint8_t> cidFont(bool hex) {
    Array<uint8_t> subr = charString("500 hlineto 500 vlineto -500 hlineto closepath return", 4);
    Array<uint8_t> glyphs[4] = {
        charString("0 250 hsbw endchar", 4),
        charString("50 600 hsbw 0 100 rmoveto 0 callsubr endchar", 4),
        {},
        charString("0 300 hsbw 0 0 rmoveto 125 350 rlineto 125 -350 rlineto closepath endchar", -1),
    };
    // The CIDMap: an entry of a byte of the font dictionary and four of the offset for each CID and one past them, then
    // the first dictionary's map of its one subroutine, then the subroutine and the charstrings.
    const uint32_t entries = 5;
    const uint32_t subrMap = entries * 5;
    uint32_t at = subrMap + 8;
    Array<uint8_t> data;
    auto put32 = [&](uint32_t value) {
        for (int32_t shift = 24; shift >= 0; shift -= 8)
            data.push(uint8_t(value >> shift));
    };
    uint32_t starts[5] = {};
    uint32_t next = at + subr.count();
    for (uint32_t cid = 0; cid < 4; ++cid) {
        starts[cid] = next;
        next += glyphs[cid].count();
    }
    starts[4] = next;
    for (uint32_t cid = 0; cid < entries; ++cid) {
        data.push(cid == 3 ? 1 : 0);
        put32(starts[cid]);
    }
    put32(at);
    put32(at + subr.count());
    data.append(subr.data(), subr.count());
    for (const Array<uint8_t>& glyph : glyphs)
        data.append(glyph.data(), glyph.count());

    Array<uint8_t> out;
    appendText(out, "%!PS-Adobe-3.0 Resource-CIDFont\n"
        "%%BeginResource: CIDFont (TestCid)\n"
        "/CIDInit /ProcSet findresource begin\n"
        "20 dict begin\n"
        "/CIDFontName /TestCid def\n"
        "/CIDFontType 0 def\n"
        "/CIDSystemInfo 3 dict dup begin\n"
        "/Registry (Test) def\n"
        "/Ordering (Shapes) def\n"
        "/Supplement 0 def\n"
        "end def\n"
        "/FontBBox [0 0 600 700] def\n"
        "/CIDMapOffset 0 def\n"
        "/FDBytes 1 def\n"
        "/GDBytes 4 def\n"
        "/CIDCount 4 def\n"
        "/FDArray 2 array\n"
        "dup 0\n"
        "%ADOBeginFontDict\n"
        "14 dict begin\n"
        "/FontName /TestCid-Square def\n"
        "/FontType 1 def\n"
        "/FontMatrix [0.001 0 0 0.001 0 0] def\n"
        "/Private 10 dict dup begin\n"
        "/OtherSubrs [ { } { } { } { systemdict /internaldict known not { pop 3 } if } ] def\n");
    appendText(out, format("/SubrMapOffset {} def\n/SDBytes 4 def\n/SubrCount 1 def\n", subrMap));
    appendText(out, "end def\n"
        "currentdict\n"
        "end\n"
        "%ADOEndFontDict\n"
        "put\n"
        "dup 1\n"
        "14 dict begin\n"
        "/FontName /TestCid-Triangle def\n"
        "/FontType 1 def\n"
        "/FontMatrix [0.002 0 0 0.002 0 0] def\n"
        "/Private 10 dict dup begin\n"
        "/lenIV -1 def\n"
        "/SubrMapOffset 0 def\n/SDBytes 4 def\n/SubrCount 0 def\n"
        "end def\n"
        "currentdict\n"
        "end\n"
        "put\n"
        "def\n");
    if (hex) {
        appendText(out, format("%%BeginData: {} Hex Bytes\n(Hex) {} StartData\n", data.count() * 2 + 1, data.count()));
        static const char digits[] = "0123456789abcdef";
        for (uint32_t i = 0; i < data.count(); ++i) {
            out.push(uint8_t(digits[data[i] >> 4]));
            out.push(uint8_t(digits[data[i] & 15]));
            if (i % 32 == 31)
                out.push('\n');
        }
        appendText(out, ">");
    } else {
        appendText(out, format("%%BeginData: {} Binary Bytes\n(Binary) {} StartData ", data.count() + 25,
            data.count()));
        out.append(data.data(), data.count());
    }
    appendText(out, "\n%%EndData\n%%EndResource\n");
    return out;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a bare CFF font draws the outlines and names the glyphs of the OpenType font that holds it") {
    Array<uint8_t> file = fontFile("NewCMMath-Regular.otf");
    Array<uint8_t> cff = tableOf(file, PR_FONT_TAG('C', 'F', 'F', ' '));
    REQUIRE(cff.count() != 0);
    CHECK(prFontCount(PrByteView{cff.data(), cff.count()}) == 1);
    const PrFont* open = createFont(file);
    const PrFont* bare = createFont(cff);
    REQUIRE(prFontGlyphCount(bare) == prFontGlyphCount(open));
    for (uint16_t glyph = 0; glyph < prFontGlyphCount(open); glyph += 97) {
        CAPTURE(glyph);
        Outline a = outlineOf(open, glyph);
        Outline b = outlineOf(bare, glyph);
        CHECK(a.verbs == b.verbs);
        REQUIRE(a.points.count() == b.points.count());
        for (uint32_t i = 0; i < a.points.count(); ++i) {
            CHECK(a.points[i].x == doctest::Approx(b.points[i].x));
            CHECK(a.points[i].y == doctest::Approx(b.points[i].y));
        }
        CHECK(prFontGlyphName(bare, glyph) == prFontGlyphName(open, glyph));
        CHECK(prFontGlyphAdvance(bare, glyph, 0) == doctest::Approx(prFontGlyphAdvance(open, glyph, 0)));
    }
    // Its names find its glyphs, its standard encoding gives A, and its cmap is made from its names.
    uint16_t a = prFontNamedGlyph(bare, "A");
    CHECK(a != 0);
    CHECK(prFontGlyphName(bare, a) == "A");
    CHECK(prFontEncodingGlyph(bare, 'A') == a);
    CHECK(prFontCodePointGlyph(bare, 'A') == a);
    CHECK(prFontNamedGlyph(bare, "no-such-glyph") == 0);
    prFontRelease(bare);
    prFontRelease(open);
}

TEST_CASE("an OpenType font of only its CFF and cmap tables draws its glyphs, selected by its cmap") {
    Array<uint8_t> file = fontFile("NewCMMath-Regular.otf");
    const uint32_t tags[] = {PR_FONT_TAG('C', 'F', 'F', ' '), PR_FONT_TAG('c', 'm', 'a', 'p')};
    const Array<uint8_t> tables[] = {tableOf(file, tags[0]), tableOf(file, tags[1])};
    Array<uint8_t> incomplete = sfntOf(PR_FONT_TAG('O', 'T', 'T', 'O'), tags, tables, 2);
    const PrFont* open = createFont(file);
    const PrFont* font = createFont(incomplete);
    CHECK(prFontGlyphCount(font) == prFontGlyphCount(open));
    // The math italic of U+1D44E, which no glyph name gives, is found through the font's own cmap.
    const uint32_t codePoints[] = {'A', 0x1D44E};
    for (uint32_t codePoint : codePoints) {
        CAPTURE(codePoint);
        uint16_t glyph = prFontCodePointGlyph(open, codePoint);
        REQUIRE(glyph != 0);
        CHECK(prFontCodePointGlyph(font, codePoint) == glyph);
        CHECK(outlineOf(font, glyph).points == outlineOf(open, glyph).points);
        CHECK(prFontGlyphAdvance(font, glyph, 0) == doctest::Approx(prFontGlyphAdvance(open, glyph, 0)));
    }
    prFontRelease(font);
    prFontRelease(open);
}

TEST_CASE("a CID-keyed CFF font finds its glyphs by CID") {
    Array<uint8_t> file = fontFile("NotoSansCJKkr-Regular-subset.otf");
    Array<uint8_t> cff = tableOf(file, PR_FONT_TAG('C', 'F', 'F', ' '));
    REQUIRE(cff.count() != 0);
    const PrFont* bare = createFont(cff);
    // Glyph 0 is CID 0, and each glyph after it is found by its CID; a CIDFont has no names or encoding.
    CHECK(prFontCidGlyph(bare, 0) == 0);
    uint32_t found = 0;
    for (uint32_t cid = 1; cid < 70000 && found < 3; ++cid) {
        uint16_t glyph = prFontCidGlyph(bare, cid);
        if (glyph != 0) {
            CHECK(glyph < prFontGlyphCount(bare));
            ++found;
        }
    }
    CHECK(found == 3);
    CHECK(prFontGlyphName(bare, 1).isNull());
    CHECK(prFontEncodingGlyph(bare, 'A') == 0);
    prFontRelease(bare);
}

TEST_CASE("a CFF DICT's real numbers are read, and an operator with an operand that is not one is ignored") {
    // defaultWidthX is 5e2, and nominalWidthX is 100.
    const uint8_t valid[] = {30, 0x5b, 0x2f, 20, 239, 21};
    const PrFont* font = createFont(cffFont(PrByteView{valid, sizeof(valid)}));
    CHECK(prFontGlyphAdvance(font, 1, 0) == doctest::Approx(0.5));
    CHECK(prFontGlyphAdvance(font, 2, 0) == doctest::Approx(0.15));
    prFontRelease(font);
    // An exponent without a significand, a second point, and a minus sign after the digits are no numbers:
    // defaultWidthX keeps its default of 0, and the DICT's operators after it are read.
    const uint8_t exponent[] = {30, 0xb2, 0xff, 20, 239, 21};
    const uint8_t points[] = {30, 0x1a, 0x2a, 0x3f, 20, 239, 21};
    const uint8_t minus[] = {30, 0x5e, 0xff, 20, 239, 21};
    PrByteView malformed[] = {
        PrByteView{exponent, sizeof(exponent)}, PrByteView{points, sizeof(points)},
        PrByteView{minus, sizeof(minus)},
    };
    for (PrByteView dict : malformed) {
        font = createFont(cffFont(dict));
        CHECK(prFontGlyphAdvance(font, 1, 0) == 0);
        CHECK(prFontGlyphAdvance(font, 2, 0) == doctest::Approx(0.15));
        prFontRelease(font);
    }
}

TEST_CASE("a Type 1 font's number that is not one is not read, and what it sets keeps its default") {
    // A FontMatrix with an exponent but no significand is not read, and the font is in thousandths of an em.
    Array<uint8_t> bytes = type1Font(Form_Binary, {.matrix = "[0.002 0 0 -e5 0 0]"});
    const PrFont* font = createFont(bytes);
    CHECK(prFontGlyphAdvance(font, prFontNamedGlyph(font, "square"), 0) == doctest::Approx(0.6));
    prFontRelease(font);
    bytes = type1Font(Form_Binary, {.matrix = "[0.002 0 0 0.002 0 0]"});
    font = createFont(bytes);
    CHECK(prFontGlyphAdvance(font, prFontNamedGlyph(font, "square"), 0) == doctest::Approx(1.2));
    prFontRelease(font);
}

TEST_CASE("a Type 1 font converts to the outlines, names, encoding and widths of its program") {
    // Each form of the encrypted part; charstrings in the clear, where the byte of -99 is a parenthesis that does not
    // open a string; an encrypted part whose first byte is a space, or the NUL of 0xd9 encrypted; and a font of two
    // Subrs, read by the first.
    struct Case {
        Form form;
        Type1Options options;
    };
    const Case cases[] = {
        {Form_Binary, {}},
        {Form_Hex, {}},
        {Form_Pfb, {}},
        {Form_Binary, {.lenIV = -1}},
        {Form_Binary, {.firstRandom = 0xd9}},
        {Form_Binary, {.firstRandom = 0xd9 ^ ' '}},
        {Form_Binary, {.lowResolutionSubrs = true}},
    };
    for (const Case& c : cases) {
        Form form = c.form;
        CAPTURE(int(form));
        CAPTURE(c.options.lenIV);
        CAPTURE(int(c.options.firstRandom));
        CAPTURE(c.options.lowResolutionSubrs);
        Array<uint8_t> bytes = type1Font(form, c.options);
        CHECK(prFontCount(PrByteView{bytes.data(), bytes.count()}) == 1);
        const PrFont* font = createFont(bytes);
        CHECK(prFontGlyphCount(font) == 6);
        CHECK(prFontGlyphName(font, 0) == ".notdef");
        uint16_t square = prFontNamedGlyph(font, "square");
        uint16_t a = prFontNamedGlyph(font, "A");
        uint16_t aacute = prFontNamedGlyph(font, "Aacute");
        uint16_t acute = prFontNamedGlyph(font, "acute");
        uint16_t bump = prFontNamedGlyph(font, "bump");
        CHECK((square != 0 && a != 0 && aacute != 0 && acute != 0 && bump != 0));

        // The encoding, a code after a glyph's first among them.
        CHECK(prFontEncodingGlyph(font, 65) == a);
        CHECK(prFontEncodingGlyph(font, 66) == square);
        CHECK(prFontEncodingGlyph(font, 67) == aacute);
        CHECK(prFontEncodingGlyph(font, 68) == square);
        CHECK(prFontEncodingGlyph(font, 69) == bump);
        CHECK(prFontEncodingGlyph(font, 70) == 0);

        // Widths from hsbw, and outlines in ems with y down, a subroutine's among them.
        CHECK(prFontGlyphAdvance(font, square, 0) == doctest::Approx(0.6));
        CHECK(prFontGlyphAdvance(font, a, 0) == doctest::Approx(0.5));
        checkBounds(font, square, PrRect{0.05f, -0.6f, 0.55f, -0.1f});
        checkBounds(font, a, PrRect{0, -0.7f, 0.5f, 0});

        // seac: A at the origin, and acute placed by adx - asb.
        checkBounds(font, aacute, PrRect{0, -0.85f, 0.5f, 0});
        Outline composed = outlineOf(font, aacute);
        Outline base = outlineOf(font, a);
        CHECK(composed.points.count() > base.points.count());
        bool foundAccent = false;
        for (PrVec2 p : composed.points)
            foundAccent = foundAccent || (prF32Abs(p.x - 0.15f) < 1e-4f && prF32Abs(p.y + 0.75f) < 1e-4f);
        CHECK(foundAccent);

        // The flex draws as its two curves, between its first and last points.
        Outline flex = outlineOf(font, bump);
        uint32_t cubics = 0;
        for (PrPathVerb verb : flex.verbs)
            cubics += verb == PrPathVerb_Cubic ? 1 : 0;
        CHECK(cubics == 2);
        checkBounds(font, bump, PrRect{0, -0.12f, 0.1f, 0});
        prFontRelease(font);
    }
}

TEST_CASE("a CID-keyed Type 1 font converts to a CID-keyed font of its CIDs, in its font dictionaries' matrices") {
    for (uint32_t form = 0; form < 2; ++form) {
        bool hex = form == 1;
        CAPTURE(hex);
        Array<uint8_t> bytes = cidFont(hex);
        CHECK(prFontCount(PrByteView{bytes.data(), bytes.count()}) == 1);
        const PrFont* font = createFont(bytes);
        REQUIRE(font != nullptr);
        CHECK(prFontGlyphCount(font) == 3);
        uint16_t square = prFontCidGlyph(font, 1);
        uint16_t triangle = prFontCidGlyph(font, 3);
        CHECK(square != 0);
        CHECK(triangle != 0);
        CHECK(prFontCidGlyph(font, 2) == 0);
        // The square's subroutine is its font dictionary's; the triangle's coordinates are twice the size.
        CHECK(prFontGlyphAdvance(font, square, 0) == doctest::Approx(0.6));
        checkBounds(font, square, PrRect{0.05f, -0.6f, 0.55f, -0.1f});
        CHECK(prFontGlyphAdvance(font, triangle, 0) == doctest::Approx(0.6));
        checkBounds(font, triangle, PrRect{0, -0.7f, 0.5f, 0});
        prFontRelease(font);
    }
}

TEST_CASE("a TrueType font names its glyphs by its post table and selects them by a cmap subtable") {
    Array<uint8_t> file = fontFile("Arimo-Regular.ttf");
    const PrFont* font = createFont(file);
    uint16_t a = prFontCodePointGlyph(font, 'A');
    CHECK(prFontGlyphName(font, a) == "A");
    CHECK(prFontNamedGlyph(font, "A") == a);
    bool found = false;
    CHECK(prFontCmapGlyph(font, 3, 1, 'A', &found) == a);
    CHECK(found);
    CHECK(prFontCmapGlyph(font, 7, 7, 'A', &found) == 0);
    CHECK(!found);
    prFontRelease(font);
}

TEST_CASE("a font without a Unicode cmap maps the characters of its symbol or Macintosh one") {
    Array<uint8_t> ahem = fontFile("Ahem.ttf");
    constexpr uint32_t kCmap = PR_FONT_TAG('c', 'm', 'a', 'p');
    // The tables that a font opens with, in the order of their tags.
    const uint32_t tags[] = {
        kCmap, PR_FONT_TAG('g', 'l', 'y', 'f'), PR_FONT_TAG('h', 'e', 'a', 'd'), PR_FONT_TAG('h', 'h', 'e', 'a'),
        PR_FONT_TAG('h', 'm', 't', 'x'), PR_FONT_TAG('l', 'o', 'c', 'a'), PR_FONT_TAG('m', 'a', 'x', 'p'),
    };
    // Returns the glyph of `codePoint` in the font with the subtable alone, which is of format 6 and maps `code` to 5.
    auto glyphOf = [&](uint8_t platform, uint32_t code, uint8_t language, uint32_t codePoint) {
        const uint8_t cmap[] = {
            0, 0, 0, 1, 0, platform, 0, 0, 0, 0, 0, 12,
            0, 6, 0, 12, 0, language, uint8_t(code >> 8), uint8_t(code), 0, 1, 0, 5,
        };
        Array<uint8_t> tables[7];
        tables[0].append(Span(cmap));
        for (uint32_t i = 1; i < 7; ++i)
            tables[i] = tableOf(ahem, tags[i]);
        const PrFont* font = createFont(sfntOf(0x00010000, tags, tables, 7));
        uint16_t glyph = prFontCodePointGlyph(font, codePoint);
        prFontRelease(font);
        return glyph;
    };
    CHECK(glyphOf(3, 0xf041, 0, 'A') == 5);
    CHECK(glyphOf(3, 0xf041, 0, 0xf041) == 5);
    CHECK(glyphOf(3, 0xf041, 0, 0x141) == 0);
    CHECK(glyphOf(1, 'A', 0, 'A') == 5);
    CHECK(glyphOf(1, 0x80, 0, 0xc4) == 5);
    CHECK(glyphOf(1, 0x80, 0, 0x80) == 0);
    // The Turkish letters replace six characters of Mac Roman.
    CHECK(glyphOf(1, 0xda, 0, 0x2044) == 5);
    CHECK(glyphOf(1, 0xda, 18, 0x2044) == 0);
    CHECK(glyphOf(1, 0xda, 18, 0x11e) == 5);
}

TEST_CASE("glyph names map to code points by the Adobe Glyph List") {
    uint32_t out[4] = {};
    CHECK(prFontGlyphNameCodePoints("A", PrFontGlyphNames_Agl, out, 4) == 1);
    CHECK(out[0] == 'A');
    CHECK(prFontGlyphNameCodePoints("Aacute", PrFontGlyphNames_Agl, out, 4) == 1);
    CHECK(out[0] == 0xc1);
    // A suffix after a period is dropped, and components separated by underscores each map.
    CHECK(prFontGlyphNameCodePoints("f_f_i.liga", PrFontGlyphNames_Agl, out, 4) == 3);
    CHECK((out[0] == 'f' && out[1] == 'f' && out[2] == 'i'));
    CHECK(prFontGlyphNameCodePoints("uni20AC0041", PrFontGlyphNames_Agl, out, 4) == 2);
    CHECK((out[0] == 0x20ac && out[1] == 'A'));
    CHECK(prFontGlyphNameCodePoints("u1F600", PrFontGlyphNames_Agl, out, 4) == 1);
    CHECK(out[0] == 0x1f600);
    // Lowercase digits, surrogates and unknown names map to nothing.
    CHECK(prFontGlyphNameCodePoints("uni20ac", PrFontGlyphNames_Agl, out, 4) == 0);
    CHECK(prFontGlyphNameCodePoints("uniD800", PrFontGlyphNames_Agl, out, 4) == 0);
    CHECK(prFontGlyphNameCodePoints("g123", PrFontGlyphNames_Agl, out, 4) == 0);
    // The Zapf Dingbats list, before the Adobe Glyph List for that font.
    CHECK(prFontGlyphNameCodePoints("a1", PrFontGlyphNames_ZapfDingbats, out, 4) == 1);
    CHECK(out[0] == 0x2701);
    CHECK(prFontGlyphNameCodePoints("a1", PrFontGlyphNames_Agl, out, 4) == 0);
    CHECK(prFontGlyphNameCodePoints("space", PrFontGlyphNames_ZapfDingbats, out, 4) == 1);
    CHECK(out[0] == ' ');
}
