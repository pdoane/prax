// PDFs as sources (documents.h): how they load and draw, for the switches in documents.cpp. Nothing outside those
// switches calls them. A loader returns null for a file it cannot read.

#pragma once

#include "pr/draw_picture.h"
#include "pr/font.h"
#include "pr/pdf_document.h"
#include "pr/semantic.h"
#include "pr/texture_cache.h"
#include "pr/vec.h"

#include <filesystem>
#include <memory>
#include <utility>
#include <vector>

PR_ASSUME_NONNULL_BEGIN

namespace viewer {

// A PDF, read and drawn by lib/pdf, with the fonts that it names and does not embed substituted from the viewer's fonts
// and those of its suite's settings file (tools/suite/suite_render.h), hinted as `hinting` says. Its viewport shows its
// pages as a paged view shows a printed page's (prHtmlViewSetPaged): down the viewport, kPageGap px apart, each
// centered across the widest page and the stack across the viewport, each page the size of its crop box in CSS pixels,
// over white paper. Nothing is drawn between or around the pages. The viewport scrolls through the stack, as far as its
// last draw's extent lets it. A draw records only the pages that it shows, each once while it stays shown, and again
// while an image that it draws has not arrived in `textures`, the cache that its images realize in. The file's
// diagnostics, and each page's the first time it is recorded, are written to stderr, where the viewer reports what its
// sources recover from. `password` opens an encrypted file, and its pages draw for `intent`, with the annotations that
// show for it. A file that does not open returns null, with why in `*failure` (documents.h).
struct LoadFailure;
struct PdfSource;
std::shared_ptr<PdfSource> loadPdf(const std::filesystem::path& path, const std::string& password, PrPdfIntent intent,
    const std::filesystem::path& settings, PrFontHinting hinting, PrFontHinter* PR_NULLABLE hinter,
    PrTextureCache* PR_NULLABLE textures, LoadFailure* failure);
void drawPdf(PdfSource& pdf, PrDrawRecorder* recorder, float width, float height);

// The viewport's scroll offset and the width that it scrolls through, which any thread may read and set while another
// draws.
PrVec2 pdfScroll(const PdfSource& pdf);
void pdfScrollTo(PdfSource& pdf, PrVec2 offset);
float pdfContentWidth(const PdfSource& pdf);

// Returns the PDF's semantic tree (pr/pdf_semantics.h), which the source keeps, with `placements` of each of its pages
// where the last draw showed it in the viewport, in CSS pixels, clipped to the viewport, or with an empty clip for a
// page that does not show. The pages that show are read, and the others keep what an earlier call read of them. The
// tree changes only as a later call reads pages.
const PrSemanticTree* pdfSemantics(PdfSource& pdf, std::vector<PrSemanticPlacement>* placements);

// The PDF's pages as files of one page each (prPdfDocumentWritePages), in the viewer's cache, in order, each with its
// extent in CSS pixels: its crop box, rotated, as loadPdf shows it, and decrypted if `password` opens it. Each version
// of the file is split once. Returns none for a file that lib/pdf cannot read.
std::vector<std::pair<std::filesystem::path, PrVec2>> pdfPageFiles(const std::filesystem::path& path,
    const std::string& password);

// The PDF's pages one by one, as a writer takes them: the number of pages, and page `index` recorded into a picture of
// its own, which the caller releases, in CSS pixels from its top left over white paper, with its extent.
uint32_t pdfPageCount(const PdfSource& pdf);
const PrDrawPicture* pdfRecordPage(PdfSource& pdf, uint32_t index, PrVec2* extent);

} // namespace viewer

PR_ASSUME_NONNULL_END
