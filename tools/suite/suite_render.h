// The render settings of a suite, which its harness and the viewer render its documents with.

#pragma once

#include "pr/color.h"
#include "pr/font_set.h"
#include "pr/string_ops.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace suite {

// The settings from a suite's render.txt.
struct SuiteRender {
    PrFontSet* PR_NULLABLE fonts;   // the fonts that the suite's text is set in, owned

    // What a Lottie animation and a PDF page are drawn over, transparent unless the settings name it.
    PrColor background;

    // True if an SVG document is drawn as an SVG image of the size that it is rendered at, as an img element shows it,
    // rather than as a standalone document in a viewport of that size.
    bool svgImage;

    // True if a reference PNG is composited over the background before it is compared, for references that keep the
    // transparency of what they drew over, as PDFium's renders of a page with transparency do.
    bool referencesOverBackground;
};

// Reads the settings file at `path` into `out`, with font paths relative to `root`. `out` is zeroed or was read before.
// Its fonts start as a new, empty set. Returns false if a line is not a setting or the file cannot be read. The file is
// suites/<suite>/render.txt, with one setting per line, and `#` starts a comment:
//
//   font <path>                 a font file that text is set in, relative to `root`
//   bundle <name>...            the fonts of font bundles, each by its name in pr/font_bundle.h without its prefix, as
//                               Standard14, which the program has as its resources, installed together in the order
//                               named (prFontBundleInstall)
//   system                      the system's fonts, which text is also set in (prFontSetSetSystem)
//   fallback                    the families of the fonts above, in the order they were added, as the families that
//                               text falls back to (prFontSetSetFallbackFamilies)
//   alias <name> = <family>     a family name, or a generic family's keyword, that matches another family's faces
//                               (prFontSetAlias, prFontSetSetGeneric)
//   default <family>            the family that text falls back to after the families it names
//                               (prFontSetSetDefaultFamily)
//   background white            a Lottie animation or a PDF page drawn over white, as a player page or a viewer shows
//                               it
//   svg image                   an SVG document drawn as an SVG image (SuiteRender::svgImage)
//   references over background  a reference PNG composited over the background (SuiteRender::referencesOverBackground)
bool suiteRenderRead(SuiteRender* out, PrStringView path, PrStringView root);

// Reads the font settings of the file at `path` into `fonts`, as suiteRenderRead does, and ignores the others. Returns
// false as suiteRenderRead does.
bool suiteRenderReadFonts(PrFontSet* fonts, PrStringView path, PrStringView root);

// Frees the font set, and zeroes the settings.
void suiteRenderReset(SuiteRender* render);

} // namespace suite

PR_ASSUME_NONNULL_END
