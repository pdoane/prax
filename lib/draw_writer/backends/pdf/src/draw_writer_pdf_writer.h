// The PDF writer's state, which its units share: the values of objects and the operations of content streams that
// lib/pdf writes the file from (draw_writer_pdf_output.h), the content of pages and forms (draw_writer_pdf_content.h),
// text and fonts (draw_writer_pdf_text.h), the join of marks to the semantic tree (draw_writer_pdf_structure.h), and
// the document (draw_writer_pdf.cpp).
//
// PDF 2.0 - ISO 32000-2:2020. Tagged PDF - ISO 32000-2, 14.7 and 14.8. PDF/UA-2 - ISO 14289-2. PDF/A-4 - ISO 19005-4.

#pragma once

#include "pr/draw_translate.h"
#include "pr/draw_writer_backend.h"
#include "pr/font.h"
#include "pr/font_subset.h"
#include "pr/hash_index.h"
#include "pr/path.h"
#include "pr/pdf.h"
#include "pr/pdf_writer.h"
#include "pr/raw_array.h"
#include "pr/text_buffer.h"

#include "draw_writer/backends/shared/src/draw_writer_shared.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Points per px: a px is a 96th of an inch, and PDF's default space has 72 points to the inch.
constexpr double kPdfPointsPerPx = 0.75;

// The reference to no object.
constexpr PrPdfReference kPdfNoObject = {kPrPdfObjectNone, 0};

// Returns true if `object` names an object.
inline bool pdfIsObject(PrPdfReference object) {
    return object.number != kPrPdfObjectNone;
}

// A font that the document shows text in, and the glyphs that it shows.
struct PdfFont {
    const PrFont* font;
    PrPdfReference object;              // the Type 0 font
    PrFontSubsetFormat format;
    RawArray<uint8_t> used;             // by glyph: nonzero if shown
    RawArray<double> widths;            // by glyph: its width in the font's widths, once it is shown
    RawArray<uint32_t> unicodeStart;    // by glyph: where its characters start in `unicode`, or zero for none
    RawArray<uint32_t> unicodeSize;     // by glyph
    PrTextBuffer unicode{};             // UTF-8, starting with one byte so that offsets are never zero

    // By glyph: the characters of the cluster that it first showed without characters of its own, where they start in
    // `unicode`, or zero for none, and their size, which map it if nothing else does.
    RawArray<uint32_t> clusterStart;
    RawArray<uint32_t> clusterSize;
};

// An image that the document holds once, however many times it is drawn.
struct PdfImage {
    PrDrawTranslateImageKey key;
    bool interpolate;
    PrPdfReference object;
};

// A graphics state of constant alphas, a blend mode and a soft mask. Padding-free, to compare and hash as bytes.
PR_NO_PADDING_BEGIN
struct PdfStateKey {
    float fill;
    float stroke;
    PrPdfReference mask;                // the soft mask's group, or kPdfNoObject
    PrDrawBlendMode blendMode;
    PrDrawMaskMode maskMode;
    bool maskInvert;
    uint8_t _pad;
};
PR_NO_PADDING_END

// A graphics state that the document holds once, however many times it is selected.
struct PdfState {
    PdfStateKey key;
    PrPdfReference object;
};

// A shading of a gradient: its kind, coordinates and extension, and the stops of its function, as bytes that equal
// shadings share. A pattern places a shading by a matrix.
struct PdfShading {
    uint32_t start;                     // where its bytes start in PdfWriter::shadingBytes
    uint32_t size;
    PrPdfReference object;
};

// A shading pattern: a shading placed by a matrix. Padding-free, to compare and hash as bytes.
PR_NO_PADDING_BEGIN
struct PdfPatternKey {
    uint32_t shading;                   // by shading
    PrAffine2 matrix;                   // as written
};
PR_NO_PADDING_END

// A pattern that the document holds once, however many times it paints.
struct PdfPattern {
    PdfPatternKey key;
    PrPdfReference object;
};

// The parameters of a content stream's graphics state that the writer tracks, so that it leaves out an operator that
// would set a parameter to the value that it holds. Saving and restoring the graphics state (q and Q) saves and
// restores them.
struct PdfGraphicsState {
    PrColor fill;                       // the nonstroking color, if `fillKnown`
    uint32_t extGState;                 // by state: the selected state, or kHashMissing for the initial alphas
    uint32_t font;                      // by font: the text font, or kHashMissing if it is not known
    double fontSize;                    // the text font size, as written
    double charSpacing;                 // the character spacing (Tc), as written
    uint8_t renderMode;                 // the text rendering mode
    bool fillKnown;
};

// The marked-content sequence that a stream has open (PdfContentStream::sequence): none, an artifact's, or a tagged
// mark's by its index in PdfWriter::openMarks.
constexpr uint32_t kPdfNoSequence = 0xffffffffu;
constexpr uint32_t kPdfArtifact = 0xfffffffeu;

// The kinds of content stream.
enum {
    PdfStreamKind_Page,
    PdfStreamKind_Layer,                // a layer's form, a transparency group
    PdfStreamKind_Mask,                 // a soft mask's group, which is no content of its own
};
typedef uint8_t PdfStreamKind;

// A content stream being written: a page's, or a form's.
struct PdfContentStream {
    PrTextBuffer content{};
    PrPdfReference object;              // the form, or the page for a page's stream
    uint32_t structParents;             // its key in the parent tree, if the document is tagged
    uint32_t nextMcid;
    PrDrawTranslateScope group;         // a form's layer or mask, with its bounding box in page px
    PdfStreamKind kind;

    // A layer's soft mask, once its Mask scope closed: its group, or kPdfNoObject.
    PrPdfReference mask;
    PrDrawMaskMode maskMode;
    bool maskInvert;

    PdfGraphicsState state;
    RawArray<PdfGraphicsState> saved;   // the states that q saved, innermost last

    // The text object that the stream has open, if `text`. Text runs that follow one another share it, and any other
    // operator closes it first. The text line matrix is as written, and moves from one run to the next by Td while its
    // linear part stays the same.
    bool text;
    PrAffine2 line;

    // The marked-content sequence that the stream has open, and the depth of saved states that it opened at. A sequence
    // opens when an operation paints, for the mark that the operation is in, and stays open for the operations that
    // follow in the same mark. Sequences of marked content do not nest within one another, and nest with the graphics
    // state, so a sequence closes before another opens, before the state that it opened in is restored, and before a
    // form is painted, whose sequences are its own.
    uint32_t sequence;
    uint32_t sequenceDepth;
};

// A mark's content as the document holds it: a marked-content sequence of a stream.
struct PdfMark {
    uint64_t key;
    uint32_t page;                      // the index of the page
    PrPdfReference stream;              // the form that holds it, or kPdfNoObject for the page's own stream
    uint32_t mcid;
    uint32_t structParents;
    PrRect bounds;                      // in page px: the whole mark's for its first sequence, and empty for the others
};

// A mark that a walk has open: whether the structure names its key, and its first sequence, once one opens.
struct PdfOpenMark {
    uint64_t key;
    bool tagged;
    uint32_t first;                     // by mark, or kHashMissing
};

// A page as the document holds it.
struct PdfWrittenPage {
    PrPdfReference object;
    PrPdfReference content;
    uint32_t structParents;
    PrVec2 extent;                      // px
    PrRect bleed;                       // px from the top left, empty for the whole page
    PrRect trim;                        // px from the top left, empty for the whole page
    RawArray<PrPdfReference> annotations;
};

// The writer: its options and the walk that draws its pages, the document being written, its objects and resources, the
// marks that the document's structure joins, and scratch.
struct PdfWriter : PrDrawWriter {
    PrDrawWriterOptions options;
    PrDrawTranslator* translator;
    PrDrawWriterDocumentDesc document;
    const PrSemanticTree* PR_NULLABLE semantics;

    PrPdfWriter* PR_NULLABLE file;      // the document's file, between its begin and its end
    PrPdfBuilder* values;               // the values of the object being written, cleared once it is written

    // The objects that every document has, reserved first.
    PrPdfReference catalog;
    PrPdfReference pageTree;
    PrPdfReference resources;           // the resources that every page and form shares

    RawArray<PdfWrittenPage> pages;
    RawArray<PdfContentStream> streams;        // the streams being written, innermost last
    uint32_t streamDepth;

    RawArray<PdfFont> fonts;
    KeyIndex fontIndex;
    RawArray<PdfImage> images;
    HashIndex imageIndex;               // `images`, by the hash of the key
    RawArray<PdfState> states;
    HashIndex stateIndex;
    RawArray<PdfShading> shadings;
    RawArray<uint8_t> shadingBytes;
    HashIndex shadingIndex;
    RawArray<PdfPattern> patterns;
    HashIndex patternIndex;
    RawArray<PrPdfReference> forms;     // by form
    PrPdfReference invert;              // the transfer function that inverts a soft mask, once one is needed

    // Tagging: the node that each key belongs to, the marks of each, and what each stream's parent tree entry holds.
    RawArray<uint64_t> keys;            // the structure's keys
    RawArray<uint32_t> keyNodes;        // by key: its node
    KeyIndex keyIndex;
    RawArray<PdfMark> marks;
    RawArray<PdfOpenMark> openMarks;
    uint32_t nextStructParents;
    PrPdfReference namespaceObject;     // the namespace of PDF 2.0's structure types
    PrPdfReference legacyNamespace;     // the namespace of PDF 1.7's
    bool accessible;                    // the structure gives what PDF/UA requires of its producer (pdfWriteStructure)

    // Scratch.
    RawArray<uint32_t> glyphStarts;     // by glyph of a run: where its characters start in the run's text
    RawArray<uint32_t> glyphSizes;      // by glyph of a run
    RawArray<uint32_t> clusterSizes;    // by glyph of a run: the size of its cluster's characters
    RawArray<uint64_t> clusterOrder;
    RawArray<int64_t> gaps;             // by glyph of a text line: its gap after the glyph before it, in thousandths
    RawArray<uint8_t> shown;            // the glyph ids of a string of a TJ array, each in two bytes
    RawArray<uint8_t> rgba;
    RawArray<uint8_t> rgb;
    RawArray<uint8_t> alpha;
    RawArray<PrDrawGradientStop> stops;
    PrPath* path;
};

} // namespace pr_impl

PR_ASSUME_NONNULL_END
