// PDF documents (ISO 32000-2, 7.7): the catalog, the page tree and what its pages inherit, each page's boxes and space,
// and the resources that a page's content names. A document is a typed view of the objects of a file (pr/pdf_file.h),
// which pr/pdf_draw.h draws page by page.
//
// The page tree is read whole when the document is created, in the order of its kids. A node that the walk reaches
// again, a kid that is neither a page nor a node, and a /Count that disagrees with the pages below are diagnosed, and
// the walk keeps what it can: each page once, in tree order. Its depth is bounded. A walk that finds the file's
// cross-reference data wrong, and so rebuilds it in a new revision (pr/pdf_file.h), walks the tree again in that
// revision.
//
// A document may be used from any number of threads at once, as its file may.

#pragma once

#include "pr/base.h"
#include "pr/font_set.h"
#include "pr/geom.h"
#include "pr/pdf.h"
#include "pr/pdf_file.h"
#include "pr/pdf_writer.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A document read from a file.
typedef struct PrPdfDocument PrPdfDocument;

// How a document is read.
typedef struct PrPdfDocumentOptions {
    // The list that the document adds the page tree's diagnostics to, or null for none. It must outlive the call that
    // creates the document.
    PrPdfDiagnostics* PR_NULLABLE diagnostics;

    // The fonts that substitute for the fonts that the document names but does not embed (ISO 32000-2, 9.6.2.2 and
    // 9.8), or null for none, whose text then draws nothing. A substitute is matched by the font's name, through the
    // aliases of the set, and by its descriptor: its flags, weight and slope. The standard 14 fonts are asked of the
    // set by the families Times, Helvetica, Courier, Symbol and ZapfDingbats, and a CIDFont of a CJK character
    // collection by the set's fallback family for the collection's script. The set must outlive the document.
    PrFontSet* PR_NULLABLE fonts;
} PrPdfDocumentOptions;

// No diagnostics.
PrPdfDocumentOptions prPdfDocumentOptionsDefault(void);

// Creates the document of `file`, which must outlive it, and reads its page tree. A null `options` means the defaults.
// Returns InvalidData if the trailer's /Root is not a dictionary. A catalog without a page tree is a document of no
// pages, with a diagnostic. `*out` is the document if the status is Ok, and null otherwise.
PrStatus prPdfDocumentCreate(PrPdfFile* file, const PrPdfDocumentOptions* PR_NULLABLE options,
    PrPdfDocument* PR_NULLABLE* PR_NONNULL out);

// Frees the document. The file is not freed.
void prPdfDocumentDestroy(PrPdfDocument* PR_NULLABLE document);

// The file that the document reads.
PrPdfFile* prPdfDocumentFile(const PrPdfDocument* document);

// The catalog (ISO 32000-2, 7.7.2), a dictionary.
PrPdfValue prPdfDocumentCatalog(const PrPdfDocument* document);

// ---------------------------------------------------------------------------------------------------------------------
// Pages

// The boxes of a page (ISO 32000-2, 14.11.2).
enum {
    PrPdfBox_Media,
    PrPdfBox_Crop,
    PrPdfBox_Bleed,
    PrPdfBox_Trim,
    PrPdfBox_Art,
    PrPdfBox_Count,
};
typedef uint8_t PrPdfBox;

// A page object (ISO 32000-2, 7.7.3.3), with what it inherits from the nodes above it (7.7.3.4) resolved. Its values
// are valid until the file is destroyed.
typedef struct PrPdfPage {
    PrPdfReference object;          // the page object, or number kPrPdfObjectNone for a direct one
    PrPdfValue dictionary;

    // Each box in default user space, normalized so that its minimum corner, `left` and `top`, comes first. A box that
    // the page lacks, or gives as anything other than a rectangle, takes its default: the crop box takes the media box,
    // and the others the crop box. Every box is clipped to the media box. A page without a media box of nonzero area
    // takes US Letter.
    PrRect boxes[PrPdfBox_Count];

    uint32_t rotation;              // the clockwise turn of the page as it shows: 0, 90, 180 or 270 degrees
    float userUnit;                 // the size of a unit of default user space, in points (ISO 32000-2, 14.11.2.1)
    PrPdfValue resources;           // the resource dictionary, resolved, or null
    PrPdfValue contents;            // the content stream or the array of them, resolved, or null
} PrPdfPage;

// The index of no page.
PR_CONSTANT uint32_t kPrPdfPageNone = 0xffffffffu;

// What a document is shown for: on a display, or printed. It decides which annotations show (ISO 32000-2, 12.5.3), and
// the states of the optional content groups that the default configuration's usage application dictionaries manage for
// the event of the intent, View or Print (8.11.4.4).
enum {
    PrPdfIntent_Display,
    PrPdfIntent_Print,
};
typedef uint8_t PrPdfIntent;

// The number of pages.
uint32_t prPdfDocumentPageCount(const PrPdfDocument* document);

// Returns the page at `index`, which is less than the page count.
PrPdfPage prPdfDocumentPage(const PrPdfDocument* document, uint32_t index);

// Writes a document of the pages at `indexes`, in that order, through `writer`, which then has written the whole file
// (prPdfWriterFinish): a catalog and a page tree of the pages, each page with what it inherits as its own entries, and
// every object that the pages reach, renumbered, with each stream's data as the file holds it. Nothing else of the
// catalog is written. The document is not encrypted: an encrypted file's values are written as their plaintext, without
// the crypt filters that the file applied. A reference to a page that is not written, as a link's destination holds, is
// written as null. Each index is less than the page count, and names a page once.
void prPdfDocumentWritePages(const PrPdfDocument* document, const uint32_t* indexes, uint32_t count, PrPdfWriter* writer);

// Returns the extent of the page's space, which is its crop box, rotated, in points: the crop box's size times the user
// unit, with its axes swapped for a quarter turn.
PrVec2 prPdfPageExtent(const PrPdfPage* page);

// Returns the transform from the page's default user space to its space. The page's space has its origin at the top
// left of the page as it shows, x to the right and y down, in points. Its content is drawn there.
PrDAffine2 prPdfPageTransform(const PrPdfPage* page);

// ---------------------------------------------------------------------------------------------------------------------
// Destinations

// How a destination shows its page (ISO 32000-2, Table 149).
enum {
    PrPdfFit_XYZ,                   // left, top and zoom
    PrPdfFit_Fit,                   // the whole page
    PrPdfFit_FitH,                  // the page's width, at top
    PrPdfFit_FitV,                  // the page's height, at left
    PrPdfFit_FitR,                  // the rectangle of left, top, right and bottom
    PrPdfFit_FitB,                  // the bounding box of the page's contents
    PrPdfFit_FitBH,                 // that box's width, at top
    PrPdfFit_FitBV,                 // that box's height, at left
};
typedef uint8_t PrPdfFit;

// A destination (ISO 32000-2, 12.3.2): a page, and the view of it. The coordinates are in the page's default user
// space, and a coordinate that the destination does not give, or leaves as it is with null, is NaN; so is a zoom of XYZ
// that is null or zero, which keeps the zoom. A destination that a name or a string names (12.3.2.3) keeps that name,
// the bytes of the name or the string, which the file holds.
typedef struct PrPdfDestination {
    uint32_t page;                  // the index of the page, or kPrPdfPageNone
    PrPdfFit fit;
    float left;
    float top;
    float right;
    float bottom;
    float zoom;
    PrStringView name;
} PrPdfDestination;

// Reads the destination `value` into `*out`: an explicit destination, an array (12.3.2.2); a name, which the catalog's
// Dests names, or a string, which the Dests name tree of its Names names (12.3.2.3); or a dictionary whose D is one of
// these, as a named destination's value may be. A page is named by its page object, or, as writers of remote
// destinations do, by its index. Returns false, with `*out` a destination of no page, if it leads to no page of the
// document.
bool prPdfDocumentDestination(const PrPdfDocument* document, const PrPdfValue* value, PrPdfDestination* out);

// Returns the point of the page's space (prPdfPageTransform) that `destination`, which leads to a page of the document,
// shows at the top left of the view: its left and top, mapped from the page's default user space, where a coordinate
// that the destination leaves as it is, or does not give, is NaN. A destination that fits the whole page (Fit, FitB)
// shows the page's top left.
PrVec2 prPdfDestinationPoint(const PrPdfDocument* document, const PrPdfDestination* destination);

// ---------------------------------------------------------------------------------------------------------------------
// Resources

// The categories of a resource dictionary (ISO 32000-2, Table 34).
enum {
    PrPdfResource_ExtGState,
    PrPdfResource_ColorSpace,
    PrPdfResource_Pattern,
    PrPdfResource_Shading,
    PrPdfResource_XObject,
    PrPdfResource_Font,
    PrPdfResource_Properties,
    PrPdfResource_Count,
};
typedef uint8_t PrPdfResource;

// Returns the key of a resource dictionary that holds the resources of `category`, as "ExtGState".
PrStringView prPdfResourceName(PrPdfResource category);

// Returns the resource named `name` in `category` of `resources`, a resource dictionary or a reference to one,
// resolved. Returns null if the dictionary has no such resource, or if `resources` is not a dictionary.
PrPdfValue prPdfDocumentFindResource(const PrPdfDocument* document, const PrPdfValue* resources, PrPdfResource category,
    PrStringView name);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
