// The PDF viewer: the document that shows a PDF inline in a navigable (html/#pdf-viewer-supported).
//
// html - https://html.spec.whatwg.org/multipage/document-lifecycle.html#read-ua-inline
// rfc8118 - https://www.rfc-editor.org/rfc/rfc8118
//
// The engine supports a PDF viewer, which is its one plugin (html/#plugin). A navigable whose response is a PDF gets a
// document for inline content that doesn't have a DOM (html/#navigate-ua-inline): an HTML document of an opaque origin
// that runs no script, which the engine builds to show the PDF. Its body holds a section for each page, a region whose
// name is the page's number, and in it an embed element that the viewer instantiates for the page. That embed is a
// replaced element of the page's size, its crop box rotated and scaled by its user unit, in CSS pixels at 72 points to
// the inch. The pages go down the document, centered on a neutral background, each shrunk to the viewport's width if it
// is wider, so that the document scrolls through them in the navigable's own scrolling and zooms with the page's zoom.
//
// A page draws its PDF content lazily: only while it is near the viewport, which an intersection observer of the
// document reports, does its embed have a painter. The painter records the page once, in the page's space, and plays
// that recording at whatever size it is shown, again until the recording awaits an image that has since arrived. The
// PDF reads its fonts from the host's font set, and decodes its streams and images with the host's codecs into the
// host's texture cache.
//
// A PDF that does not read shows a document that says so. A fragment of the URL that names a page (#page=N, RFC 8118's
// open parameters) scrolls to that page.
//
// The document's semantics are the PDF's (pr/pdf_semantics.h), not its sections': its pages are replaced content, so
// that the structure of the PDF, which spans them, is what a reader reads. Each page of the PDF's tree shows where its
// embed does.
//
// A host navigates the viewer through pr/html_pdf.h: the page most in view, which each rendering update finds once it
// has laid the document out, a move to a page or a destination, and the PDF, whose pages it shows as thumbnails.

#pragma once

#include "pr/atomic.h"
#include "pr/color.h"
#include "pr/css_intersection_observer.h"
#include "pr/dom.h"
#include "pr/draw_picture.h"
#include "pr/html.h"
#include "pr/html_page.h"
#include "pr/html_pdf.h"
#include "pr/image.h"
#include "pr/layout_tree.h"
#include "pr/mutex.h"
#include "pr/pdf_document.h"
#include "pr/pdf_file.h"
#include "pr/pdf_semantics.h"
#include "pr/pdf_text.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/semantic.h"
#include "pr/string_view.h"
#include "pr/text_selection.h"
#include "pr/texture_cache.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct HtmlPdfDocument;

// A page of a PDF, as its embed element shows it: its size, and the recording of its content, which the threads that
// paint it share.
struct HtmlPdfPage {
    HtmlPdfDocument* pdf;
    uint32_t index;
    PrVec2 extent;                      // the page's space, in points (prPdfPageExtent)
    PrMutex lock;
    const PrDrawPicture* PR_NULLABLE recording;  // its content in its space, guarded by `lock`, or null
    RawArray<PrRect> highlight;                  // what the viewer's selection covers of it, in its space, under `lock`
    PrColor16 highlightColor;                    // the highlight's color, guarded by `lock`
};

// A recording of a page that a PDF keeps for its thumbnail, and the state of the texture cache that it was drawn in:
// the cache's arrivals and its generation (prTextureCacheArrivals, prTextureCacheGeneration), and when it was last
// asked for, by the PDF's count of asks.
struct HtmlPdfThumbnail {
    uint32_t page;
    const PrDrawPicture* recording;
    uint64_t arrivals;
    uint64_t generation;
    uint64_t used;
};

// A PDF that a viewer shows, which the window's viewer, each page's element, each painter of a page and the hosts that
// read it hold a reference to. Pages are painted on the threads that record scenes, and thumbnails drawn on any, which
// read the file and the document at once.
struct HtmlPdfDocument {
    Atomic<uint32_t> references;
    PrPdfFile* file;
    PrPdfDocument* document;
    const PrImageCodecSet* PR_NULLABLE codec;
    PrTextureCache* PR_NULLABLE textures;
    uint32_t pageCount;
    HtmlPdfPage* pages;

    // The recordings kept for thumbnails, at most kPrHtmlPdfThumbnails, in no order, and the count of asks for them,
    // guarded by `thumbnailLock`.
    PrMutex thumbnailLock;
    RawArray<HtmlPdfThumbnail> thumbnails;
    uint64_t thumbnailAsks;
};

// The viewer of a window's PDF viewer document, which the window owns: the PDF, or null for the error document of a PDF
// that does not read, the embed element of each page, which it holds a reference to, the observer that tells the viewer
// which pages are near the viewport, the page most in view, and the selection of the PDF's text.
struct HtmlPdfViewer {
    PrHtmlWindow* window;
    HtmlPdfDocument* PR_NULLABLE pdf;
    RawArray<PrDomElement*> embeds;
    PrCssIntersectionObserver* PR_NULLABLE observer;
    uint32_t current;
    bool scrollPending;     // the document's fragment waits for the first rendering update to scroll to its page

    // The PDF's text, read as the pointer first presses a page, and its selection, which is empty until a press makes
    // one. A drag extends the selection that its press made, keeping whole the unit that the press selected.
    PrPdfText* PR_NULLABLE text;
    PrPdfSemantics* PR_NULLABLE semantics;      // the PDF's semantics, made as they are first asked for
    bool selected;
    PrTextSelection selection;
    PrTextSelection pressed;
    PrTextUnit unit;
    RawArray<uint32_t> highlighted;             // the pages whose highlight is not empty, increasing
};

// Returns true if `type` is a PDF viewer MIME type (html/#pdf-viewer-mime-types): application/pdf or text/pdf, compared
// by essence without regard to case. These are the types that the PDF viewer plugin supports.
bool htmlIsPdfMimeType(PrStringView type);

// Builds the page's new document, which is loading, as the PDF viewer's document of the PDF `bytes`, or as the error
// document of a PDF that does not read. The window owns the viewer that shows the PDF until it closes (htmlPdfReset).
void htmlPdfLoad(PrHtmlPage* page, PrStringView bytes);

// The viewer's steps of a rendering update of the window: the first scrolls to the page that the document's fragment
// names, once the document is laid out.
void htmlPdfFrame(PrHtmlWindow* window);

// The viewer's steps of a rendering update of the window once the update has laid the document out, as its intersection
// observations do: it finds the page most in view (prHtmlPdfViewerCurrentPage).
void htmlPdfFrameLaidOut(PrHtmlWindow* window);

// Scrolls the window's PDF viewer document to the page that `fragment` names, as RFC 8118's open parameters give it
// (page=N), and returns true. Returns false for a window whose document is not a PDF viewer's, or a fragment that names
// no page, which scrolls as any document's fragment does.
bool htmlPdfScrollToFragment(PrHtmlWindow* window, PrStringView fragment);

// Frees the window's viewer, if it has one, as its document goes away.
void htmlPdfReset(PrHtmlWindow* window);

// Returns the semantic tree of the PDF that the window's viewer document shows, made the first time that it is asked
// for, with none of its pages read; or null for a window whose document is not a PDF viewer's that shows a PDF. It is
// valid until the viewer goes away.
PrSemanticTree* PR_NULLABLE htmlPdfSemantics(PrHtmlWindow* window);

// Returns the embed element that shows the page at `index` of the window's PDF, and writes the extent of the page's
// space, in points, to `extent`; or returns null if the window's viewer document has no such page.
PrDomElement* PR_NULLABLE htmlPdfPageElement(PrHtmlWindow* window, uint32_t index, PrVec2* extent);

// Writes the natural size of the PDF page that the embed element shows, in CSS pixels, and returns true, or returns
// false for an element that is not a page of a PDF viewer document.
bool htmlPdfPageNaturalSize(const PrDomElement* element, PrLayoutNaturalSize* out);

// ---------------------------------------------------------------------------------------------------------------------
// Selection
//
// The viewer selects the PDF's text as a reader does: the pointer presses and drags over the pages, the highlight shows
// over what is selected, and a copy writes its text. The selection is the viewer's own, a selection of the geometry of
// the PDF's text (pr/pdf_text.h) across its pages, since the pages are replaced content whose text no node of the
// document holds. It stays apart from the document's selection (selection-api), whose boundary points cannot name a
// position in a page's text: the document's selection never holds the pages' text, and the viewer's selection is not
// the document's. The view routes the pointer and the keys to it: a press of the primary button on a page, a drag from
// one, and a press anywhere else in the document, which empties it; and a copy and a select-all in the document, ahead
// of the document's own. A point of a page is given in CSS pixels from the top left of its embed's content box, which
// shows the page at `size`.

// Returns true if `element` is a page of a PDF viewer document.
bool htmlPdfIsPage(const PrDomElement* element);

// Selects what a press of the primary button at `point` of the page `element` selects: with `extend`, the selection
// from its anchor to the point; otherwise, where `presses` is 1, 2, 3 or more, an empty selection at the point, the
// word, the line or the block of text at it.
void htmlPdfPress(PrDomElement* element, PrVec2 point, PrVec2 size, uint32_t presses, bool extend);

// Extends the selection that the last press made to `point` of the page `element`, keeping whole the unit that the
// press selected.
void htmlPdfDrag(PrDomElement* element, PrVec2 point, PrVec2 size);

// Empties the selection of the window's viewer, if it has one.
void htmlPdfDeselect(PrHtmlWindow* window);

// Selects all of the PDF's text, and returns true, or returns false for a window whose document is not a PDF viewer's.
bool htmlPdfSelectAll(PrHtmlWindow* window);

// Writes the text that the window's viewer selects to `out`, as a copy gives it, and returns true; or returns false if
// the window's document is not a PDF viewer's, or its selection is empty. The caller releases the string.
bool htmlPdfSelectedText(PrHtmlWindow* window, PrRawString* out);

} // namespace pr_impl

// The public handles of a PDF and of a viewer (pr/html_pdf.h).
struct PrHtmlPdf : pr_impl::HtmlPdfDocument {};
struct PrHtmlPdfViewer : pr_impl::HtmlPdfViewer {};

PR_ASSUME_NONNULL_END
