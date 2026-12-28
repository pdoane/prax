// Arimo, which tests that lay out text set it in. A test that includes this defines PR_FONTS_DIR, the folder of the
// test fonts.

#pragma once

#include "pr/font.h"
#include "pr/font_set.h"
#include "pr/layout_tree.h"
#include "pr/string.h"
#include "pr/text_builtin.h"
#include "pr/text_font.h"

#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

using namespace pr;

// Arimo at 20 px with a shaper, which a tree that lays out text sets its text in by default (treeDesc).
struct ArimoFont {
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextBuiltinCreate();
    PrTextFont* font = nullptr;

    ArimoFont() {
        String path = format("{}/Arimo-Regular.ttf", PR_FONTS_DIR);
        const PrFont* PR_NULLABLE face = nullptr;
        REQUIRE(prFontCreate(openFile(path), 0, nullptr, &face) == PrStatus_Ok);
        PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
        prFontSetAdd(fonts, &descriptor, face);
        prFontRelease(face);
        prFontSetSetDefaultFamily(fonts, prFontFamilyFromName("Arimo"));
        PrFontStyle style = prFontStyleDefault();
        style.size = 20;
        PrTextFontDesc desc{.set = fonts, .style = style};
        font = prTextFontCreate(&desc);
    }

    ~ArimoFont() {
        prTextFontRelease(font);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
    }

    ArimoFont(const ArimoFont&) = delete;
    ArimoFont& operator=(const ArimoFont&) = delete;

    PrLayoutTreeDesc treeDesc() const { return PrLayoutTreeDesc{.font = font, .shaper = shaper, .targetPixelRatio = 1}; }
};

} // namespace harness

PR_ASSUME_NONNULL_END
