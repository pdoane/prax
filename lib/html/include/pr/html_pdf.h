// The PDF viewer: the document that a navigable shows a PDF in (html/#pdf-viewer-supported), and how a host navigates
// it, as a reader's interface beside the pages does.
//
// Every navigable whose document shows a PDF has a viewer, a top-level one as well as an iframe's, an embed's or an
// object's. Its document shows the pages down one scroll, which the reader scrolls through as through any document. The
// viewer adds what a reader's interface asks of it: the page most in view, which it finds as each rendering update lays
// the document out, so that a host shows it as the reader scrolls at no cost but a read; a move to a page or to a
// destination, such as an outline item's (pr/pdf_outline.h); and the PDF itself, which its host reads from any thread,
// such as a list of its pages' thumbnails.
//
// A viewer is used on the thread of its page's agent, as its window is, and is valid while its window's document is.
// The PDF that it shows is counted by references, which the viewer holds as long as it shows it, and may be used from
// any thread, at once.

#pragma once

#include "pr/base.h"
#include "pr/draw_picture.h"
#include "pr/html.h"
#include "pr/pdf_document.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The viewer of a window's document that shows a PDF.
typedef struct PrHtmlPdfViewer PrHtmlPdfViewer;

// A PDF that a viewer shows.
typedef struct PrHtmlPdf PrHtmlPdf;

// ---------------------------------------------------------------------------------------------------------------------
// Viewers

// Returns the viewer of the window's document, or null if the document is not a PDF viewer's that shows a PDF, as it is
// not while the PDF does not read.
PrHtmlPdfViewer* PR_NULLABLE prHtmlWindowPdfViewer(PrHtmlWindow* window);

// Returns the PDF that the viewer shows, which the viewer holds a reference to.
PrHtmlPdf* prHtmlPdfViewerPdf(const PrHtmlPdfViewer* viewer);

// Returns the index of the page most in view: the page whose box shows the most of its area in the viewport, or the
// page that the viewer last moved to (prHtmlPdfViewerGoToPage) or showed most of while it is still wholly in view, so
// that a page does not stop being current while the reader can see all of it. It is the page as the last rendering
// update laid the document out, and the first page before then.
uint32_t prHtmlPdfViewerCurrentPage(const PrHtmlPdfViewer* viewer);

// Scrolls the viewer's document so that the page at `index`, which is less than the page count, shows at the top of the
// viewport, as far as the document scrolls, and makes it the current page.
void prHtmlPdfViewerGoToPage(PrHtmlPdfViewer* viewer, uint32_t index);

// Scrolls the viewer's document to `destination` (pr/pdf_document.h), which leads to a page of the viewer's PDF: the
// point that the destination shows at the top left (prPdfDestinationPoint) shows there, as far as the document scrolls.
// Where the destination keeps the left, the document keeps its scroll along that axis; where it keeps the top, the top
// of the page shows at the top. The page becomes the current page. The viewer leaves the zoom as it is, which is the
// page's.
void prHtmlPdfViewerGoTo(PrHtmlPdfViewer* viewer, const PrPdfDestination* destination);

// ---------------------------------------------------------------------------------------------------------------------
// PDFs

// Adds a reference to the PDF, or releases one, which frees it once none remains.
void prHtmlPdfRetain(PrHtmlPdf* pdf);
void prHtmlPdfRelease(PrHtmlPdf* PR_NULLABLE pdf);

// Returns the PDF's document, which lives as long as the PDF does, from which its pages, their extents and its outline
// are read (pr/pdf_document.h, pr/pdf_outline.h).
const PrPdfDocument* prHtmlPdfDocument(const PrHtmlPdf* pdf);

// The most recordings of pages that a PDF keeps for thumbnails. A PDF keeps the recordings of the thumbnails that were
// asked for most recently, so that what a list of thumbnails shows of its pages costs a page's drawing once, and what
// the PDF keeps is bounded by the list's window and not by the document's length.
PR_CONSTANT uint32_t kPrHtmlPdfThumbnails = 64;

// Returns the recording of the page at `index` that the PDF keeps for its thumbnail, retained for the caller, or null
// if it keeps none: a picture that draws the page in its space (prPdfPageExtent), as the viewer draws the page, over no
// paper. Writes to `current` whether the recording is current: kept, and drawn since the last of the images that it
// awaits arrived. A caller shows a recording at a thumbnail's size, as a picture source (prDrawSourcePicture), which a
// renderer renders once at that size, and draws the page (prHtmlPdfThumbnailDraw) while the recording is not current.
const PrDrawPicture* PR_NULLABLE prHtmlPdfThumbnail(PrHtmlPdf* pdf, uint32_t index, bool* current);

// Draws the page at `index` into the recording that the PDF keeps for its thumbnail, unless the recording is current
// already, and keeps it as the recording asked for most recently. It costs a page's drawing, and reuses a recording
// that the viewer drew to show the page. Any thread may call it, as for each page at once.
void prHtmlPdfThumbnailDraw(PrHtmlPdf* pdf, uint32_t index);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
