#include "text/backends/builtin/src/ot_arabic.h"

#include "pr/sort.h"

namespace pr_impl {

namespace {

// A letter, and the character of its isolated form, which those of its final, initial and medial forms follow. A letter
// that does not join the next has the first two at most.
struct Letter {
    uint16_t codePoint;
    uint16_t isolated;
    uint8_t formCount;
};

constexpr Letter kLetters[] = {
    {0x621, 0xfe80, 1}, {0x622, 0xfe81, 2}, {0x623, 0xfe83, 2}, {0x624, 0xfe85, 2}, {0x625, 0xfe87, 2},
    {0x626, 0xfe89, 4}, {0x627, 0xfe8d, 2}, {0x628, 0xfe8f, 4}, {0x629, 0xfe93, 2}, {0x62a, 0xfe95, 4},
    {0x62b, 0xfe99, 4}, {0x62c, 0xfe9d, 4}, {0x62d, 0xfea1, 4}, {0x62e, 0xfea5, 4}, {0x62f, 0xfea9, 2},
    {0x630, 0xfeab, 2}, {0x631, 0xfead, 2}, {0x632, 0xfeaf, 2}, {0x633, 0xfeb1, 4}, {0x634, 0xfeb5, 4},
    {0x635, 0xfeb9, 4}, {0x636, 0xfebd, 4}, {0x637, 0xfec1, 4}, {0x638, 0xfec5, 4}, {0x639, 0xfec9, 4},
    {0x63a, 0xfecd, 4}, {0x641, 0xfed1, 4}, {0x642, 0xfed5, 4}, {0x643, 0xfed9, 4}, {0x644, 0xfedd, 4},
    {0x645, 0xfee1, 4}, {0x646, 0xfee5, 4}, {0x647, 0xfee9, 4}, {0x648, 0xfeed, 2}, {0x649, 0xfeef, 4},
    {0x64a, 0xfef1, 4}, {0x671, 0xfb50, 2}, {0x679, 0xfb66, 4}, {0x67a, 0xfb5e, 4}, {0x67b, 0xfb52, 4},
    {0x67e, 0xfb56, 4}, {0x67f, 0xfb62, 4}, {0x680, 0xfb5a, 4}, {0x683, 0xfb76, 4}, {0x684, 0xfb72, 4},
    {0x686, 0xfb7a, 4}, {0x687, 0xfb7e, 4}, {0x688, 0xfb88, 2}, {0x68c, 0xfb84, 2}, {0x68d, 0xfb82, 2},
    {0x68e, 0xfb86, 2}, {0x691, 0xfb8c, 2}, {0x698, 0xfb8a, 2}, {0x6a4, 0xfb6a, 4}, {0x6a6, 0xfb6e, 4},
    {0x6a9, 0xfb8e, 4}, {0x6ad, 0xfbd3, 4}, {0x6af, 0xfb92, 4}, {0x6b1, 0xfb9a, 4}, {0x6b3, 0xfb96, 4},
    {0x6ba, 0xfb9e, 2}, {0x6bb, 0xfba0, 4}, {0x6be, 0xfbaa, 4}, {0x6c0, 0xfba4, 2}, {0x6c1, 0xfba6, 4},
    {0x6c5, 0xfbe0, 2}, {0x6c6, 0xfbd9, 2}, {0x6c7, 0xfbd7, 2}, {0x6c8, 0xfbdb, 2}, {0x6c9, 0xfbe2, 2},
    {0x6cb, 0xfbde, 2}, {0x6cc, 0xfbfc, 4}, {0x6d0, 0xfbe4, 4}, {0x6d2, 0xfbae, 2}, {0x6d3, 0xfbb0, 2},
};

// Alef maksura has its initial and medial forms, which only Uighur uses, apart from the others.
constexpr uint32_t kAlefMaksura = 0x649;
constexpr uint32_t kAlefMaksuraInitial = 0xfbe8;

// Returns the character of a form of a letter, or zero for none.
uint32_t formOf(const Letter& letter, uint32_t form) {
    if (form >= letter.formCount)
        return 0;
    if (letter.codePoint == kAlefMaksura && form >= OtArabicLookup_Initial)
        return kAlefMaksuraInitial + form - OtArabicLookup_Initial;
    return letter.isolated + form;
}

// A ligature of two characters.
struct Ligature {
    uint16_t first;
    uint16_t second;
    uint16_t ligature;
};

// Lam and alef, which are never written apart: the initial or the medial form of lam, and the final form of an alef.
constexpr Ligature kLamAlef[] = {
    {0xfedf, 0xfe82, 0xfef5}, {0xfedf, 0xfe84, 0xfef7}, {0xfedf, 0xfe88, 0xfef9}, {0xfedf, 0xfe8e, 0xfefb},
    {0xfee0, 0xfe82, 0xfef6}, {0xfee0, 0xfe84, 0xfef8}, {0xfee0, 0xfe88, 0xfefa}, {0xfee0, 0xfe8e, 0xfefc},
};

// A vowel sign, which is written on the shadda rather than over it.
constexpr Ligature kShadda[] = {
    {0x651, 0x64c, 0xfc5e}, {0x651, 0x64d, 0xfc5f}, {0x651, 0x64e, 0xfc60}, {0x651, 0x64f, 0xfc61},
    {0x651, 0x650, 0xfc62}, {0x651, 0x670, 0xfc63},
};

void put16(RawArray<uint8_t>& out, uint32_t value) {
    out.push(uint8_t(value >> 8));
    out.push(uint8_t(value));
}

// Writes a lookup of one subtable, up to the start of the subtable.
void putLookup(RawArray<uint8_t>& out, uint32_t type, OtLookupFlags flags) {
    put16(out, type);
    put16(out, flags);
    put16(out, 1);
    put16(out, 8);
}

// Writes the lookup that replaces each letter with one of its forms.
void putForms(OtFace* face, uint32_t form, RawArray<uint8_t>& out) {
    struct Pair {
        uint16_t glyph;
        uint16_t replacement;
    };
    RawArray<Pair> pairs{};
    for (const Letter& letter : kLetters) {
        uint32_t character = formOf(letter, form);
        uint16_t glyph = otFaceGlyph(face, letter.codePoint);
        uint16_t replacement = character != 0 ? otFaceGlyph(face, character) : uint16_t(0);
        if (glyph != 0 && replacement != 0 && glyph != replacement)
            pairs.push(Pair{glyph, replacement});
    }
    stableSortItems(pairs.span(), [](const Pair& a, const Pair& b) { return a.glyph < b.glyph; });
    if (pairs.count != 0) {
        putLookup(out, 1, OtLookupFlag_IgnoreMarks);
        put16(out, 2);
        put16(out, 6 + pairs.count * 2);
        put16(out, pairs.count);
        for (const Pair& pair : pairs)
            put16(out, pair.replacement);
        put16(out, 1);
        put16(out, pairs.count);
        for (const Pair& pair : pairs)
            put16(out, pair.glyph);
    }
    pairs.reset();
}

// Writes the lookup of the ligatures that the font has glyphs for. Each has a set of its own subtable's coverage, so
// the sets of a first glyph are together.
void putLigatures(OtFace* face, Span<const Ligature> ligatures, OtLookupFlags flags, RawArray<uint8_t>& out) {
    struct Found {
        uint16_t first;
        uint16_t second;
        uint16_t ligature;
    };
    RawArray<Found> found{};
    for (const Ligature& ligature : ligatures) {
        Found glyphs{
            otFaceGlyph(face, ligature.first), otFaceGlyph(face, ligature.second), otFaceGlyph(face, ligature.ligature),
        };
        if (glyphs.first != 0 && glyphs.second != 0 && glyphs.ligature != 0)
            found.push(glyphs);
    }
    stableSortItems(found.span(), [](const Found& a, const Found& b) { return a.first < b.first; });
    uint32_t setCount = 0;
    for (uint32_t i = 0; i < found.count; ++i)
        setCount += i == 0 || found.data[i].first != found.data[i - 1].first;
    if (setCount != 0) {
        constexpr uint32_t kLigatureSize = 6;
        putLookup(out, 4, flags);
        uint32_t coverageSize = 4 + setCount * 2;
        uint32_t header = 6 + setCount * 2;
        put16(out, 1);
        put16(out, header);
        put16(out, setCount);
        // A set is its count, the offset of each ligature, and the ligatures.
        auto setEnd = [&](uint32_t start) {
            uint32_t end = start + 1;
            while (end < found.count && found.data[end].first == found.data[start].first)
                ++end;
            return end;
        };
        uint32_t offset = header + coverageSize;
        for (uint32_t i = 0; i < found.count; i = setEnd(i)) {
            put16(out, offset);
            offset += 2 + (setEnd(i) - i) * (2 + kLigatureSize);
        }
        put16(out, 1);
        put16(out, setCount);
        for (uint32_t i = 0; i < found.count; i = setEnd(i))
            put16(out, found.data[i].first);
        for (uint32_t i = 0; i < found.count; i = setEnd(i)) {
            uint32_t count = setEnd(i) - i;
            put16(out, count);
            for (uint32_t k = 0; k < count; ++k)
                put16(out, 2 + count * 2 + k * kLigatureSize);
            for (uint32_t k = i; k < i + count; ++k) {
                put16(out, found.data[k].ligature);
                put16(out, 2);
                put16(out, found.data[k].second);
            }
        }
    }
    found.reset();
}

} // namespace

OtLookup* otFaceArabicLookup(OtFace* face, OtArabicLookup lookup) {
    if (!face->arabicLookups[0].isRead) {
        uint32_t starts[OtArabicLookup_Count + 1] = {};
        RawArray<uint8_t>& bytes = face->arabicBytes;
        for (uint32_t i = 0; i < OtArabicLookup_Count; ++i) {
            if (i < OtArabicLookup_LamAlef)
                putForms(face, i, bytes);
            else if (i == OtArabicLookup_LamAlef)
                putLigatures(face, Span<const Ligature>(kLamAlef, 8), OtLookupFlag_IgnoreMarks, bytes);
            else
                putLigatures(face, Span<const Ligature>(kShadda, 6), 0, bytes);
            starts[i + 1] = bytes.count;
        }
        // The bytes have the place that they keep once they are all written.
        for (uint32_t i = 0; i < OtArabicLookup_Count; ++i) {
            OtTable table{bytes.data + starts[i], starts[i + 1] - starts[i]};
            uint16_t number = uint16_t(kOtMaxLookups + 1 + i);
            otFaceReadLookup(face, OtLayout_Substitution, table, number, &face->arabicLookups[i]);
        }
    }
    return &face->arabicLookups[lookup];
}

} // namespace pr_impl
