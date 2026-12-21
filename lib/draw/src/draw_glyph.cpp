// Glyphs as a consumer draws them.

#include "pr/draw_glyph.h"
#include "draw/src/draw_glyph.h"

#include "pr/alloc.h"
#include "pr/draw_glyph_backend.h"
#include "pr/float.h"
#include "pr/raw_array.h"

namespace pr_impl {

float drawGlyphHintedEm(const PrFont* font, PrAffine2 toTarget) {
    // Hinting fits an em only if its transform to the target is a plain scale.
    const PrAffine2& t = toTarget;
    if (prFontHinting(font) == PrFontHinting_None || t.b != 0 || t.c != 0 || !(t.a > 0) || !(prF32Abs(t.a - t.d) < 1e-4f * t.a))
        return 0;
    return t.a;
}

bool drawPhaseOf(PrVec2 point, bool wholeX, bool wholeY, DrawPhase* out) {
    // The nearest phase, as a count of phases from the origin, with ties toward positive infinity.
    constexpr float kPhases = float(kDrawGlyphPhases);
    constexpr float kLimit = float(1 << 28);
    float x = wholeX ? prF32Floor(point.x + 0.5f) * kPhases : prF32Floor(point.x * kPhases + 0.5f);
    float y = wholeY ? prF32Floor(point.y + 0.5f) * kPhases : prF32Floor(point.y * kPhases + 0.5f);
    if (!(prF32Abs(x) < kLimit) || !(prF32Abs(y) < kLimit))
        return false;
    int32_t qx = int32_t(x);
    int32_t qy = int32_t(y);
    constexpr int32_t kShift = 2;
    static_assert(kDrawGlyphPhases == 1u << kShift, "a phase is a count of quarters");
    *out = DrawPhase{
        .pixel = {qx >> kShift, qy >> kShift},
        .x = uint8_t(qx & int32_t(kDrawGlyphPhases - 1)),
        .y = uint8_t(qy & int32_t(kDrawGlyphPhases - 1)),
    };
    return true;
}

PrVec2 drawPhaseOffset(DrawPhase phase) {
    constexpr float kPhases = float(kDrawGlyphPhases);
    return PrVec2{float(phase.x) / kPhases, float(phase.y) / kPhases};
}

DrawGlyphStrike drawGlyphStrike(const PrFontGlyphRun* run, uint32_t index, PrAffine2 toTarget) {
    DrawGlyphStrike out{.font = run->font};
    out.fromEms = prDrawGlyphTransform(run, index);
    out.fromEms.e = 0;
    out.fromEms.f = 0;
    out.toTarget = toTarget;
    out.toTarget.e = 0;
    out.toTarget.f = 0;
    out.linear = prAffine2Concat(out.fromEms, out.toTarget);
    const PrAffine2& g = out.linear;
    out.pixelsPerEm = drawGlyphHintedEm(run->font, g);
    float em = prF32Max(prF32Abs(g.a), prF32Abs(g.d));
    out.phased = g.b == 0 && g.c == 0 && g.a > 0 && g.d > 0 && em <= kDrawGlyphMaxPhasedEm;
    if (out.pixelsPerEm > 0) {
        PrFontHinting hinting = prFontHinting(run->font);
        out.wholeX = hinting == PrFontHinting_Full;
        out.wholeY = hinting == PrFontHinting_Full || hinting == PrFontHinting_Light;
    }
    return out;
}

PrVec2 drawGlyphOrigin(const PrFontGlyphRun* run, uint32_t index, PrAffine2 toTarget) {
    PrVec2 at = run->glyphs[index].position;
    if (run->transforms != nullptr)
        at = at + PrVec2{run->transforms[index].e, run->transforms[index].f};
    return prAffine2MapPoint(toTarget, at);
}

PrAffine2 drawGlyphLanded(const DrawGlyphStrike& strike, const PrFontGlyphRun* run, uint32_t index, PrAffine2 toTarget) {
    DrawPhase phase{};
    PrVec2 origin = drawGlyphOrigin(run, index, toTarget);
    if (!strike.phased || !drawPhaseOf(origin, strike.wholeX, strike.wholeY, &phase))
        return toTarget;
    PrVec2 offset = drawPhaseOffset(phase);
    toTarget.e += float(phase.pixel.x) + offset.x - origin.x;
    toTarget.f += float(phase.pixel.y) + offset.y - origin.y;
    return toTarget;
}

} // namespace pr_impl

using namespace pr_impl;

struct PrDrawGlyphDecoderSet {
    RawArray<PrDrawGlyphDecoder*> decoders;    // owned, in priority order
};

PrAffine2 prDrawGlyphTransform(const PrFontGlyphRun* run, uint32_t index) {
    float oblique = prFontOblique(run->font);
    PrAffine2 t{run->size, 0, -oblique * run->size, run->size, 0, 0};
    if (run->transforms != nullptr)
        t = prAffine2Concat(t, run->transforms[index]);
    PrVec2 at = run->glyphs[index].position;
    return prAffine2Concat(t, prAffine2Translate(at));
}

bool prDrawGlyphPath(const PrFontGlyphRun* run, uint32_t index, const PrAffine2* PR_NULLABLE toTarget, PrPath* out) {
    PrAffine2 t = prDrawGlyphTransform(run, index);
    float pixelsPerEm = toTarget != nullptr ? drawGlyphHintedEm(run->font, prAffine2Concat(t, *toTarget)) : 0;
    return prFontGlyphOutline(run->font, run->glyphs[index].id, pixelsPerEm, t, out);
}

// ---------------------------------------------------------------------------------------------------------------------
// Glyph decoders

bool prDrawGlyphDecoderDecode(PrDrawGlyphDecoder* decoder, const PrFont* font, uint16_t glyph, float pixelsPerEm,
        const PrFontPalette* PR_NULLABLE palette, PrColor foreground, PrDrawRecorder* recorder) {
    return decoder->decodeFn(decoder, font, glyph, pixelsPerEm, palette, foreground, recorder);
}

void prDrawGlyphDecoderDestroy(PrDrawGlyphDecoder* PR_NULLABLE decoder) {
    if (decoder != nullptr && decoder->destroyFn != nullptr)
        decoder->destroyFn(decoder);
}

PrDrawGlyphDecoderSet* prDrawGlyphDecoderSetCreate(PrDrawGlyphDecoder* PR_NONNULL const* PR_NULLABLE decoders, uint32_t count) {
    PrDrawGlyphDecoderSet* set = allocZeroed<PrDrawGlyphDecoderSet>();
    if (count != 0)
        set->decoders.append(decoders, count);
    return set;
}

void prDrawGlyphDecoderSetDestroy(PrDrawGlyphDecoderSet* PR_NULLABLE set) {
    if (set == nullptr)
        return;
    for (PrDrawGlyphDecoder* decoder : set->decoders)
        prDrawGlyphDecoderDestroy(decoder);
    set->decoders.reset();
    prMemoryFree(set);
}

bool prDrawGlyphDecoderSetDecode(const PrDrawGlyphDecoderSet* set, const PrFont* font, uint16_t glyph,
        float pixelsPerEm, const PrFontPalette* PR_NULLABLE palette, PrColor foreground, PrDrawRecorder* recorder) {
    for (PrDrawGlyphDecoder* decoder : set->decoders) {
        if (prDrawGlyphDecoderDecode(decoder, font, glyph, pixelsPerEm, palette, foreground, recorder))
            return true;
    }
    return false;
}
