// PDF pages recorded as pictures (ISO 32000-2, 8 and 11): the interpreter of a page's content stream, which records
// what the content paints in the page's space (pr/pdf_document.h).
//
// The interpreter runs every operator of Table A.1 and keeps the whole graphics state (8.4) and text state (9.3). It
// draws paths, clipping, color in every color space family, images, form XObjects, shadings and patterns, and the
// transparency model, and text (9) as glyph runs that carry the text of their glyphs. Optional content (8.11) shows as
// the document's default configuration shows it, with the states that its usage application dictionaries give for the
// intent. A page's annotations draw over its content (12.5), each from its appearance stream (12.5.5), or, for an
// annotation of a common type without one, from an appearance made as viewers make it, and a widget from its field's
// value (12.7.4.3).
//
// Damaged content is recovered, never fatal: an operator with too few operands or operands of the wrong types is
// skipped, a keyword that names no operator is skipped, a restore without a save and an end without its beginning are
// ignored, and what the content leaves open at its end is closed. A resource that is missing draws nothing, and one
// that is damaged draws what of it can be read. Each recovery adds a diagnostic.

#pragma once

#include "pr/base.h"
#include "pr/draw_picture.h"
#include "pr/image.h"
#include "pr/pdf.h"
#include "pr/pdf_annotation.h"
#include "pr/pdf_document.h"
#include "pr/texture_cache.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What a page is drawn with.
typedef struct PrPdfDrawOptions {
    // The codecs that decode the images of a stream whose filter is an image codec's, such as DCTDecode. Without them,
    // such images draw nothing.
    const PrImageCodecSet* PR_NULLABLE codec;

    // The cache that images are drawn from, on the device of the renderer that draws the picture. Without it, images
    // draw nothing. The picture holds the images that it draws, and awaits those that have not arrived (prDrawRealize).
    PrTextureCache* PR_NULLABLE textures;

    // The list that the draw adds its diagnostics to, or null for none.
    PrPdfDiagnostics* PR_NULLABLE diagnostics;

    // What the page is drawn for, which decides the annotations that show and the states of optional content.
    PrPdfIntent intent;

    // The magnification that the page shows at, the page's space to the target's in points: what an annotation that
    // does not zoom (NoZoom) keeps its size against, and the zoom of optional content's usage. It is not the scale of
    // the draw, which the recording's transform gives.
    float zoom;

    // Whether the page's annotations draw over its content, as a page shows: false to draw its content alone, over
    // which prPdfAnnotationDraw may draw each annotation apart.
    bool annotations;
} PrPdfDrawOptions;

// No codecs, no cache and no diagnostics; drawn for a display at a zoom of one, with its annotations.
PrPdfDrawOptions prPdfDrawOptionsDefault(void);

// Records the page at `index`, in the page's space at the origin of the recording's current transform, clipped to the
// page's crop box. The page is drawn as its page group (ISO 32000-2, 11.4.7): isolated, and composited over what lies
// beneath it, which for a viewer is white paper. A null `options` means the defaults. The recorder's scopes are as they
// were when the call returns.
//
// A marked-content sequence with an MCID (ISO 32000-2, 14.7.5.2) is a mark of the picture (prDrawPushMark), keyed by
// prPdfMarkKey: the object that a marked-content reference names it by, which is the page for its own content and the
// stream for a form XObject's (Table 357), and the MCID.
void prPdfPageDraw(const PrPdfDocument* document, uint32_t index, const PrPdfDrawOptions* PR_NULLABLE options,
    PrDrawRecorder* recorder);

// Records the annotation at `annotation` of the page at `index` (prPdfPageAnnotations) as prPdfPageDraw draws it over
// the page's content: in the page's space at the origin of the recording's current transform, clipped to the page's
// crop box, if it shows for the options' intent and zoom (prPdfAnnotationShows), and nothing otherwise.
void prPdfAnnotationDraw(const PrPdfDocument* document, uint32_t index, uint32_t annotation,
    const PrPdfDrawOptions* PR_NULLABLE options, PrDrawRecorder* recorder);

// Returns the key of the marks of the marked-content sequence with `mcid` in the content of the object `object`.
static inline uint64_t prPdfMarkKey(uint32_t object, uint32_t mcid) {
    return ((uint64_t)object << 32) | mcid;
}

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
