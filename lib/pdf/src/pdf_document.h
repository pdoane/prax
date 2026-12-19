// The document's state, and the typed reading of its objects that the interpreter shares: values found through the
// Arlington model's tables (pdf/src/pdf_model.h), numbers, rectangles and matrices, and diagnostics.

#pragma once

#include "pr/arena.h"
#include "pr/base.h"
#include "pr/font_set.h"
#include "pr/geom.h"
#include "pr/hash_index.h"
#include "pr/mutex.h"
#include "pr/pdf.h"
#include "pr/pdf_document.h"
#include "pr/pdf_file.h"
#include "pr/pdf_outline.h"
#include "pr/raw_array.h"
#include "pr/texture.h"

#include "pdf/src/pdf_model.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A page of the page tree, and the values of the inheritable keys that the nodes above it give, which the walk of the
// tree found: entries [firstInherited, firstInherited + inheritedCount) of the document's `inherited`, nearest first.
struct PdfDocumentPage {
    PrPdfReference object;
    PrPdfValue dictionary;
    uint32_t firstInherited;
    uint32_t inheritedCount;
};

struct PdfFont;
struct PdfPageAnnotations;

// A font that a document read, by its object, or for a direct dictionary by its entries, which the file holds for as
// long as it lives.
struct PdfDocumentFont {
    uintptr_t key;
    PdfFont* font;
};

// An image of a document turned into a texture, by what decides its pixels: its object, the color of a stencil mask,
// the rendering intent, and the default color spaces of the resources that it is drawn with.
struct PdfDocumentImage {
    uint64_t key;
    const PrTextureSource* source;
    uint32_t width;
    uint32_t height;
    bool interpolate;
};

// The most bytes of pixels that a document keeps of the images that its pages drew, past which it forgets those drawn
// least recently.
constexpr uint64_t kPdfDocumentImageBytes = uint64_t(256) << 20;

// A document: its file, its catalog, and its pages in the order of the page tree, with what each inherits; and the
// fonts that its pages read, which its threads share, and the set that substitutes for fonts that are not embedded; the
// images that its pages drew, which its threads share too, so that a page drawn again decodes none of them; and the
// annotations of the pages that were asked for them, with the appearances made for them, and the outline once it was
// asked for, which live as long as the document, since what a document returns of them does.
struct PdfDocument {
    PrPdfFile* file;
    PrPdfValue catalog;
    RawArray<PdfDocumentPage> pages;    // in tree order
    RawArray<uint32_t> pagesByObject;   // the indexes of the pages with objects, in order of their object numbers
    RawArray<PrPdfEntry> inherited;
    PrFontSet* PR_NULLABLE fonts;
    mutable PrMutex fontLock;           // guards `fontCache` and `fontIndex`
    mutable RawArray<PdfDocumentFont> fontCache;
    mutable KeyIndex fontIndex;                // by key
    mutable PrMutex imageLock;                 // guards `images` and `imageBytes`
    mutable RawArray<PdfDocumentImage> images; // drawn least recently first
    mutable uint64_t imageBytes;
    mutable PrMutex annotationLock;                                   // guards what follows
    mutable PdfPageAnnotations* PR_NULLABLE* PR_NULLABLE annotations; // by page, null for a page not read
    mutable Arena annotationArena;                                    // the annotations, and the strings that they hold
    mutable PrPdfBuilder* PR_NULLABLE appearanceBuilder;              // the values of the appearances made
    mutable PrPdfValue appearanceFont;                                // the font of their text where none is named,
                                                                      // once made
    mutable PrMutex outlineLock;                                      // guards what follows
    mutable bool outlineRead;                                         // true once the outline is read
    mutable RawArray<PrPdfOutlineItem> outline;                       // its items, in the order of its walk
    mutable RawArray<uint32_t> outlineByPage;                         // the items that lead to pages, by page and then
                                                                      // in order
    mutable Arena outlineArena;                                       // the items' titles
};

// Returns true, with the image of `key` that the document keeps in `*out`, its source retained for the caller, and
// makes it the image drawn most recently; or returns false.
bool pdfDocumentFindImage(const PdfDocument& document, uint64_t key, PdfDocumentImage* out);

// Keeps `image`, retaining its source, as the image drawn most recently, and forgets those drawn least recently while
// the images hold more than kPdfDocumentImageBytes. Another thread may have kept an image of the same key meanwhile,
// which `image` then replaces.
void pdfDocumentKeepImage(const PdfDocument& document, const PdfDocumentImage& image);

// Returns the font of the dictionary `font`, resolved, which is object `object` or a direct dictionary, read the first
// time that the document is asked for it. Diagnoses what that read finds damaged. Returns null for a dictionary that is
// no font.
const PdfFont* PR_NULLABLE pdfDocumentFont(const PdfDocument& document, const PrPdfValue& font, uint32_t object,
    PrPdfDiagnostics* PR_NULLABLE diagnostics);

// The deepest that page tree nodes, form XObjects, patterns and functions nest. A walk past it stops.
constexpr uint32_t kPdfDocumentMaxDepth = 64;

// Returns the value of `key` in the dictionary or stream `object`, resolved, or null.
PrPdfValue pdfDocumentGet(PrPdfFile* file, const PrPdfValue& object, PrStringView key);

// Returns the item at `index` of the array `array`, resolved, or null.
PrPdfValue pdfDocumentItem(PrPdfFile* file, const PrPdfValue& array, uint32_t index);

// Returns the value of `key` in `object`, a dictionary or a stream of the model's type `type`, resolved. A key that the
// model marks inheritable is looked for in the /Parent chain too (ISO 32000-2, 7.7.3.4). Returns null if no value is
// found, or if the value is of no type that the model allows the key, which a reader treats as absent.
PrPdfValue pdfDocumentFind(PrPdfFile* file, const PrPdfValue& object, PdfType type, PrStringView key);

// Returns the index of the page whose page object is object `object`, or kPrPdfPageNone if no page's is.
uint32_t pdfDocumentPageOf(const PdfDocument& document, uint32_t object);

// Returns the value of `key` in the name tree `tree` (ISO 32000-2, 7.9.6), resolved, or null if the tree has none. A
// walk of a tree that nests deeper than kPdfDocumentMaxDepth stops there.
PrPdfValue pdfDocumentNameTreeFind(PrPdfFile* file, const PrPdfValue& tree, PrByteView key);

// Returns the value of `key` of the page at `index`, resolved: its own, or else the one that it inherits, as the walk
// of the page tree found it. Returns null as pdfDocumentFind does.
PrPdfValue pdfDocumentPageFind(const PdfDocument& document, uint32_t index, PrStringView key);

// Write the number, the rectangle or the matrix that `value` holds, resolving references within it, and return true; or
// return false and leave `*out` unchanged. A rectangle is normalized so that its minimum corner comes first.
bool pdfDocumentNumber(PrPdfFile* file, const PrPdfValue& value, double* out);
bool pdfDocumentRect(PrPdfFile* file, const PrPdfValue& value, PrRect* out);
bool pdfDocumentMatrix(PrPdfFile* file, const PrPdfValue& value, PrAffine2* out);

// Reads up to `capacity` numbers of the array `value` into `out`, and returns how many it read: none if the value is
// not an array of numbers.
uint32_t pdfDocumentNumbers(PrPdfFile* file, const PrPdfValue& value, float* out, uint32_t capacity);

// Adds a diagnostic of `kind` about `object` to `diagnostics`, if it is not null, with the detail that `detail` gives.
void pdfDocumentDiagnose(PrPdfDiagnostics* PR_NULLABLE diagnostics, PrPdfDiagnosticKind kind, PrPdfReference object,
    PrStringView detail);

} // namespace pr_impl

// The public handle of a document.
struct PrPdfDocument : pr_impl::PdfDocument {};

PR_ASSUME_NONNULL_END
