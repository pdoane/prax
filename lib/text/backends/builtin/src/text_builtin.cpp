// Prax's own shaper.
//
// Shaping a run decodes its characters, prepares and normalizes them to those that the font has glyphs for, and applies
// the lookups of the font's GSUB and then GPOS tables, or what Apple's fonts have in place of either. The header of
// each step says what it does. A run without the characters that a step is for skips the step, which for most text
// leaves the character map and the lookups.

#include "pr/text_builtin.h"

#include "pr/alloc.h"

#include "text/backends/builtin/src/aat_morph.h"
#include "text/backends/builtin/src/ot_normalize.h"
#include "text/backends/builtin/src/ot_position.h"
#include "text/backends/builtin/src/ot_script.h"
#include "text/backends/builtin/src/ot_shape.h"
#include "text/backends/builtin/src/ot_substitute.h"
#include "text/backends/shared/src/text_shared_font_cache.h"

namespace pr_impl {

namespace {

struct BuiltinBackend : PrTextShaper {
    TextSharedFontCache fonts;
    OtShape shape;
};

// Appends the glyphs to `out` in their order on the line, without those of characters that show nothing.
void writeGlyphs(const OtShape* shape, PrTextGlyphBuffer* out) {
    uint32_t count = shape->glyphs.end;
    const OtGlyph* data = shape->glyphs.storage.data;
    const OtPosition* positions = shape->positions.data;
    uint32_t shown = count;
    for (uint32_t i = 0; (shape->traits & OtTrait_Ignorable) != 0 && i < count; ++i)
        shown -= (data[i].traits & OtTrait_Ignorable) != 0;
    PrTextGlyph* to = prTextGlyphBufferAppend(out, shown);
    float scale = 1 / shape->font->unitsPerEm;
    bool isBackward = shape->direction == PrTextDirection_Rtl;
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t i = isBackward ? count - 1 - k : k;
        if ((data[i].traits & OtTrait_Ignorable) != 0)
            continue;
        const OtPosition& position = positions[i];
        *to++ = PrTextGlyph{
            .id = data[i].id,
            .cluster = data[i].cluster,
            .offset = PrVec2{float(position.xOffset) * scale, -float(position.yOffset) * scale},
            .advance = PrVec2{float(position.xAdvance) * scale, -float(position.yAdvance) * scale},
            .scale = 1,
        };
    }
}

bool createFace(PrTextShaper*, const PrFont* font, void* state) {
    otFaceOpen(font, static_cast<OtFace*>(state));
    return true;
}

void destroyFace(PrTextShaper*, void* state) {
    otFaceReset(static_cast<OtFace*>(state));
}

void createFont(PrTextShaper*, void*, const PrFont* font, void* state) {
    otFontOpen(font, static_cast<OtFont*>(state));
}

void destroyFont(PrTextShaper*, void* state) {
    otFontReset(static_cast<OtFont*>(state));
}

PrStatus shapeText(PrTextShaper* shaper, void* face, void* font, const PrTextRun* run, PrTextGlyphBuffer* out) {
    OtShape* shape = &static_cast<BuiltinBackend*>(shaper)->shape;
    otShapeOpen(shape, static_cast<OtFace*>(face), static_cast<OtFont*>(font), run);
    otShapePrepare(shape);
    otShapeNormalize(shape);
    otShapeSelectForms(shape);
    shape->lookups = 0;
    otShapeReadGlyphs(shape, shape->glyphs.storage.data, shape->glyphs.end);
    if (shape->plan->hasMorphs)
        aatShapeSubstitute(shape);
    else
        otShapeSubstitute(shape);
    otShapePosition(shape);
    writeGlyphs(shape, out);
    return PrStatus_Ok;
}

constexpr TextSharedFontStates kStates = {
    .faceSize = sizeof(OtFace),
    .fontSize = sizeof(OtFont),
    .createFace = createFace,
    .destroyFace = destroyFace,
    .createFont = createFont,
    .destroyFont = destroyFont,
    .shape = shapeText,
};

PrStatus shapeRun(PrTextShaper* shaper, const PrTextRun* run, PrTextGlyphBuffer* out) {
    return textSharedFontCacheShape(shaper, &static_cast<BuiltinBackend*>(shaper)->fonts, run, out);
}

void destroyBackend(PrTextShaper* shaper) {
    BuiltinBackend* backend = static_cast<BuiltinBackend*>(shaper);
    textSharedFontCacheReset(shaper, &backend->fonts);
    backend->shape.glyphs.storage.reset();
    backend->shape.positions.reset();
    backend->shape.features.reset();
    backend->shape.starts.sets.reset();
    backend->shape.ranges.reset();
    backend->shape.rangeFlags.reset();
    prMemoryFree(backend);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrTextShaper* prTextBuiltinCreate(void) {
    BuiltinBackend* backend = allocZeroed<BuiltinBackend>();
    backend->destroyFn = destroyBackend;
    backend->shapeFn = shapeRun;
    backend->fonts.states = &kStates;
    return backend;
}
