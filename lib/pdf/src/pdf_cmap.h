// CMaps (ISO 32000-2, 9.7.5 and 9.10.3): the maps from the codes of a string to CIDs, which a composite font's encoding
// is, and to Unicode, which a font's ToUnicode is. A CMap is read from the PostScript of its stream, or is one of the
// predefined CMaps that a font names (Table 116). The CMaps from the CIDs of the CJK character collections to Unicode
// give the text of a character whose font has no ToUnicode (9.10.2).

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/raw_array.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The most bytes of a code, and the most code points that one code maps to.
constexpr uint32_t kPdfCMapMaxCodeBytes = 4;
constexpr uint32_t kPdfCMapMaxCodePoints = 16;

// A range of the codespace: codes of `bytes` bytes, each byte within the bytes of `low` and `high` at its place.
struct PdfCMapCodespace {
    uint32_t low;
    uint32_t high;
    uint8_t bytes;
};

// Codes of `bytes` bytes from `low` to `high` mapped to consecutive values from `value`: CIDs, or for a range of
// Unicode, the index in the CMap's code points of the text of `low`, whose last code point the later codes increment. A
// range of Unicode whose `count` is not zero maps each code to a text of its own: `count` code points each.
struct PdfCMapRange {
    uint32_t low;
    uint32_t high;
    uint32_t value;
    uint8_t bytes;
    uint8_t length;                     // Unicode: the code points of each text
    bool each;                          // Unicode: each code has its own text, at value + (code - low) * length
};

// A CMap, with the ranges of the CMap that it uses (usecmap) folded in. Once finished, the ranges of each list are
// disjoint, and sorted by bytes, then low.
struct PdfCMap {
    RawArray<PdfCMapCodespace> codespaces;
    RawArray<PdfCMapRange> cids;
    RawArray<PdfCMapRange> notdefs;
    RawArray<PdfCMapRange> unicode;
    RawArray<uint32_t> codePoints;      // the texts of `unicode`
    bool vertical;                      // WMode 1

    // The Registry and Ordering of the CIDSystemInfo, NUL terminated, empty if it gives none.
    char registry[32];
    char ordering[32];
};

// Frees what the CMap holds, and empties it.
void pdfCMapReset(PdfCMap& cmap);

// pdfCMapParse, with `parent` called with `context`.
bool pdfCMapParseWith(PrByteView program, PdfCMap& cmap, void (*parent)(void* context, PrStringView name, PdfCMap& cmap),
    void* context);

// Reads the CMap of `program`, the PostScript of a CMap file or stream, into `cmap`, which is empty. `parent` is called
// with the name of a CMap that it uses, and folds that CMap's ranges into `cmap`. Returns false if the program defines
// no mapping and no codespace.
template <typename Parent>
bool pdfCMapParse(PrByteView program, PdfCMap& cmap, Parent parent) {
    return pdfCMapParseWith(program, cmap, [](void* context, PrStringView name, PdfCMap& out) {
        (*static_cast<Parent*>(context))(name, out);
    }, &parent);
}

// Makes `cmap` Identity-H or, if `vertical`, Identity-V: two-byte codes that are their own CIDs.
void pdfCMapIdentity(PdfCMap& cmap, bool vertical);

// Reads the predefined CMap of the name (Table 116), Identity-H and Identity-V among them, into `cmap`, which is empty.
// Returns false if no predefined CMap has the name.
bool pdfCMapPredefined(PrStringView name, PdfCMap& cmap);

// Reads the CMap from the CIDs of the character collection of `registry` and `ordering` to Unicode
// (<registry>-<ordering>-UCS2, 9.10.2) into `cmap`, which is empty: its codes are CIDs of two bytes. Returns false if
// the collection is not one of Adobe's CJK collections.
bool pdfCMapCollectionToUnicode(PrStringView registry, PrStringView ordering, PdfCMap& cmap);

// Returns true if the CID is a vertical form in the character collection of `collection`, a CMap that
// pdfCMapCollectionToUnicode read: the glyph that a character takes in vertical writing, which the collection's
// vertical CMaps map the character to and its horizontal CMaps do not.
bool pdfCMapVerticalForm(const PdfCMap& collection, uint32_t cid);

// Sorts the ranges after they are added, and makes those of each list disjoint: where ranges overlap, the one added
// later wins, as a CMap's own mappings win over those of the CMap that it uses.
void pdfCMapFinish(PdfCMap& cmap);

// Returns true if the codespace holds the code of `bytes` bytes.
bool pdfCMapInCodespace(const PdfCMap& cmap, uint32_t code, uint32_t bytes);

// Reads the code at the start of `data`, which holds `size` bytes, by the codespace (9.7.6.2), and returns its bytes,
// at least one if `size` is not zero. A code that no codespace range holds takes the bytes of the shortest range whose
// first byte holds it, or one byte, and maps to no CID. A CMap without a codespace reads codes of one byte.
uint32_t pdfCMapNextCode(const PdfCMap& cmap, const uint8_t* data, size_t size, uint32_t* code);

// Returns the CID of the code of `bytes` bytes, or the notdef CID that the CMap gives it, or 0.
uint32_t pdfCMapCid(const PdfCMap& cmap, uint32_t code, uint32_t bytes);

// Writes the code points of the code's text to `out` and returns how many: those of the code of `bytes` bytes, or if
// none, those of the code of any length. Returns 0 if the CMap gives the code no text.
uint32_t pdfCMapUnicode(const PdfCMap& cmap, uint32_t code, uint32_t bytes,
    uint32_t out[PR_NONNULL kPdfCMapMaxCodePoints]);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
