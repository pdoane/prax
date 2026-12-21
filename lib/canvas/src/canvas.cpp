// The 2D rendering context of a canvas: CanvasRenderingContext2D, and the paths, gradients and patterns that it draws.
//
// html - https://html.spec.whatwg.org/

#include "pr/canvas.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/color_space.h"
#include "pr/count_of.h"
#include "pr/css.h"
#include "pr/draw_filter.h"
#include "pr/draw_picture.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/hash_index.h"
#include "pr/layout_style.h"
#include "pr/mem.h"
#include "pr/path_stroke.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"

#include "canvas/src/canvas_path.h"
#include "canvas/src/canvas_text.h"

namespace pr_impl {

namespace {

// A compositing and blending operator by its name (html/#dom-context-2d-globalcompositeoperation): a <composite-mode>,
// which blends normally, or a <blend-mode>, which composites source-over (compositing-1/#canvascompositingandblending).
struct CanvasOperation {
    const char* name;
    PrDrawComposite composite;
    PrDrawBlendMode blendMode;
};

constexpr CanvasOperation kOperations[] = {
    {"source-over", PrDrawComposite_SourceOver, PrDrawBlendMode_Normal},
    {"source-in", PrDrawComposite_SourceIn, PrDrawBlendMode_Normal},
    {"source-out", PrDrawComposite_SourceOut, PrDrawBlendMode_Normal},
    {"source-atop", PrDrawComposite_SourceAtop, PrDrawBlendMode_Normal},
    {"destination-over", PrDrawComposite_DestinationOver, PrDrawBlendMode_Normal},
    {"destination-in", PrDrawComposite_DestinationIn, PrDrawBlendMode_Normal},
    {"destination-out", PrDrawComposite_DestinationOut, PrDrawBlendMode_Normal},
    {"destination-atop", PrDrawComposite_DestinationAtop, PrDrawBlendMode_Normal},
    {"lighter", PrDrawComposite_PlusLighter, PrDrawBlendMode_Normal},
    {"copy", PrDrawComposite_Copy, PrDrawBlendMode_Normal},
    {"xor", PrDrawComposite_Xor, PrDrawBlendMode_Normal},
    {"clear", PrDrawComposite_Clear, PrDrawBlendMode_Normal},
    {"normal", PrDrawComposite_SourceOver, PrDrawBlendMode_Normal},
    {"multiply", PrDrawComposite_SourceOver, PrDrawBlendMode_Multiply},
    {"screen", PrDrawComposite_SourceOver, PrDrawBlendMode_Screen},
    {"overlay", PrDrawComposite_SourceOver, PrDrawBlendMode_Overlay},
    {"darken", PrDrawComposite_SourceOver, PrDrawBlendMode_Darken},
    {"lighten", PrDrawComposite_SourceOver, PrDrawBlendMode_Lighten},
    {"color-dodge", PrDrawComposite_SourceOver, PrDrawBlendMode_ColorDodge},
    {"color-burn", PrDrawComposite_SourceOver, PrDrawBlendMode_ColorBurn},
    {"hard-light", PrDrawComposite_SourceOver, PrDrawBlendMode_HardLight},
    {"soft-light", PrDrawComposite_SourceOver, PrDrawBlendMode_SoftLight},
    {"difference", PrDrawComposite_SourceOver, PrDrawBlendMode_Difference},
    {"exclusion", PrDrawComposite_SourceOver, PrDrawBlendMode_Exclusion},
    {"hue", PrDrawComposite_SourceOver, PrDrawBlendMode_Hue},
    {"saturation", PrDrawComposite_SourceOver, PrDrawBlendMode_Saturation},
    {"color", PrDrawComposite_SourceOver, PrDrawBlendMode_Color},
    {"luminosity", PrDrawComposite_SourceOver, PrDrawBlendMode_Luminosity},
};

// The serializations of the initial fill and stroke styles, of the initial shadow color and filter, and of the initial
// language, font and spacing.
constexpr PrStringView kBlack = "#000000";
constexpr PrStringView kTransparentBlack = "rgba(0, 0, 0, 0)";
constexpr PrStringView kNone = "none";
constexpr PrStringView kInherit = "inherit";
constexpr PrStringView kDefaultFont = "10px sans-serif";
constexpr PrStringView kZeroLength = "0px";

// The width of each value of fontStretch, as a percentage of the normal width (css-fonts-4/#font-width-prop).
constexpr float kStretchWidths[] = {50, 62.5f, 75, 87.5f, 100, 112.5f, 125, 150, 200};

// A spacing of the text styles (html/#dom-context-2d-letterspacing): a CSS <length> as its number and unit, and its
// serialization.
struct CanvasSpacing {
    double value;
    PrCssUnit unit;
    PrRawString text;
};

// A gradient (html/#canvasgradient). Its kind decides which geometry it uses: the line from `start` to `end`, the
// circles around them, or the angle around `start`.
struct CanvasGradient {
    uint32_t references;
    PrDrawBrushKind kind;
    PrDVec2 start;
    PrDVec2 end;
    double startRadius;
    double endRadius;
    double angle;

    // The stops in the order of their offsets. A stop comes after the stops that were added before it at its offset.
    RawArray<PrDrawColorStop> stops;
};

// A pattern (html/#canvaspattern): an image, repeated as `repetition` says, under its own transform.
struct CanvasPattern {
    uint32_t references;
    const PrTextureSource* image;               // the pattern holds a reference
    PrVec2 extent;                              // the image's extent in CSS pixels
    PrCanvasRepetition repetition;
    bool originClean;                           // the image is origin-clean (html/#concept-canvas-origin-clean)
    PrDAffine2 transform;
};

void gradientRelease(CanvasGradient* PR_NULLABLE gradient) {
    if (gradient == nullptr || --gradient->references != 0)
        return;
    gradient->stops.reset();
    prMemoryFree(gradient);
}

void patternRelease(CanvasPattern* PR_NULLABLE pattern) {
    if (pattern == nullptr || --pattern->references != 0)
        return;
    prTextureSourceRelease(pattern->image);
    prMemoryFree(pattern);
}

// A fill or stroke style (html/#dom-context-2d-fillstyle). Its kind decides which fields it uses.
struct CanvasStyleValue {
    PrCanvasStyleKind kind;
    PrColor color;                              // Color: straight alpha, extended sRGB
    PrRawString text;                           // Color: the serialization
    CanvasGradient* PR_NULLABLE gradient;       // Gradient: the style holds a reference
    CanvasPattern* PR_NULLABLE pattern;         // Pattern: the style holds a reference
};

// An area of the clipping region: a path in the bitmap's space, filled by its rule. The id names the area for the life
// of the context, so that a saved state shares it with the state that it was saved from.
struct CanvasClip {
    PrPath* path;
    uint64_t id;
    PrPathFillRule rule;
};

// The drawing state (html/#drawing-state).
struct CanvasState {
    PrDAffine2 transform;
    RawArray<CanvasClip> clips;                 // the clipping region is their intersection
    CanvasStyleValue styles[2];                 // by PrCanvasStyleRole
    double globalAlpha;
    uint32_t operation;                         // in kOperations
    bool smoothing;
    PrCanvasImageSmoothingQuality smoothingQuality;

    // The line styles.
    double lineWidth;
    double miterLimit;
    double dashOffset;
    RawArray<double> dashes;                       // an even count
    PrCanvasLineCap lineCap;
    PrCanvasLineJoin lineJoin;

    // The shadow styles. The color is straight alpha, in extended sRGB.
    PrDVec2 shadowOffset;
    double shadowBlur;
    PrColor shadowColor;
    PrRawString shadowText;

    // The current filter, as it was set, and its items resolved, which are none for "none".
    PrRawString filterText;
    RawArray<PrLayoutFilter> filters;

    // The text styles. The font holds a reference.
    CanvasFont* font;
    PrRawString lang;
    CanvasSpacing letterSpacing;
    CanvasSpacing wordSpacing;
    PrCanvasTextAlign textAlign;
    PrCanvasTextBaseline textBaseline;
    PrCanvasDirection direction;
    PrCanvasFontKerning fontKerning;
    PrCanvasFontStretch fontStretch;
    PrCanvasFontVariantCaps fontVariantCaps;
    PrCanvasTextRendering textRendering;
};

// What a context draws its bitmap into: the texture on the device of the renderer that presents it, or the pixels in
// memory that a CPU renderer draws.
enum {
    CanvasTarget_Device,
    CanvasTarget_Memory,
    CanvasTarget_Count,
};
typedef uint8_t CanvasTarget;

// An image that the context's pictures draw: a source that the texture caches realize, or pixels that putImageData
// wrote. The pictures draw `texture`, which the context makes hold the image's texture on the device of a target before
// it draws into that target, so that one picture draws on either.
struct CanvasImage {
    const PrTextureSource* PR_NULLABLE source;      // the image holds a reference; null for written pixels
    uint8_t* PR_NULLABLE texels;                    // written pixels, premultiplied and encoded in the bitmap's format
    PrUVec2 extent;                                 // of `texels`
    PrTexture* texture;

    // The image's texture on each target's device, once the target asked for it, each with a reference.
    const PrTexture* PR_NULLABLE realized[CanvasTarget_Count];

    uint32_t uses;                                  // the segments, and the pending drawing, that draw the image
    uint64_t pending;                               // the pending drawing that last drew it (CanvasContext::serial)
};

// Drawing that is recorded and waits to be drawn into some target: a picture, the images that it draws, and the number
// of operations that it holds.
struct CanvasSegment {
    const PrDrawPicture* picture;
    RawArray<CanvasImage*> images;
    uint32_t operations;
};

struct CanvasContext {
    PrCanvasSettings settings;
    const PrDomElement* PR_NULLABLE element;

    // The owner's callback, and whether it was called since the last snapshot or presentation.
    PrCanvasChangedFn PR_NULLABLE changedFn;
    void* PR_NULLABLE changedContext;
    bool notified;

    // The bitmap: premultiplied encoded extended sRGB in `format`. A bitmap of no area, past kPrCanvasBitmapMaxSize, or
    // without a renderer has no pixels, and no texture.
    PrUVec2 extent;
    PrPixelFormat format;
    bool originClean;
    uint64_t version;                            // raised by every change to what the bitmap shows
    const PrTextureSource* PR_NULLABLE snapshot; // the pixels as an image, until they next change

    // The device target: the renderer that presents the context, its device and cache, the bitmap's texture there and
    // the texture that pages draw it as, and the frame that draws into it, which names `drawing` until it is prepared
    // again.
    PrDrawRenderer* PR_NULLABLE renderer;
    PrGpuDevice* PR_NULLABLE device;
    PrTextureCache* PR_NULLABLE textures;       // realizes the images that the context draws on `device`
    PrGpuTexture texture;
    PrTexture* PR_NULLABLE bitmap;
    PrDrawFrame* PR_NULLABLE frame;
    const PrDrawPicture* PR_NULLABLE drawing;

    // The memory target: the CPU renderer that draws the bitmap's pixels, its device and the cache there, or none, and
    // the pixels, once a read or the CPU drew them. While `inMemory` is set, the pixels are what the bitmap holds, and
    // the device's texture is uploaded from them when it is presented, which `uploaded` says it was since they changed.
    PrDrawRenderer* PR_NULLABLE rasterizer;
    PrGpuDevice* PR_NULLABLE rasterizerDevice;
    PrTextureCache* PR_NULLABLE rasterizerTextures;
    uint8_t* PR_NULLABLE pixels;
    bool inMemory;
    bool uploaded;

    // The drawing that is recorded and not yet a segment, the images that it draws, its operations, and the clips that
    // it holds open (the ids of the areas of a clipping region, outermost first).
    PrDrawRecorder* recorder;                  // has begun the pending picture
    bool recorded;                             // the pending picture holds a draw
    RawArray<CanvasImage*> pendingImages;
    uint32_t pendingOperations;
    uint64_t serial;                            // raised by each commit of the pending drawing
    RawArray<uint64_t> openClips;
    uint64_t nextClipId;

    // The segments that some target may not hold yet, or that a read may yet replay: those since the last one that
    // covers the bitmap whole, past those that every target holds. `drawn` counts those that each target holds, and
    // `operations` their operations.
    RawArray<CanvasSegment> segments;
    uint32_t drawn[CanvasTarget_Count];
    uint32_t operations;

    // The images that the segments and the pending drawing draw, and those of sources by the source.
    RawArray<CanvasImage*> images;
    KeyIndex imageIndex;

    CanvasState state;
    RawArray<CanvasState> saved;                // the drawing state stack, oldest first
    CanvasPath path;                            // the current default path, in the bitmap's space

    RawArray<float> dashes;                     // scratch: the dash list as floats

    // The owner's source of what text is set with, the initial font, which holds a reference, and text set for the last
    // call that drew or measured it.
    PrCanvasTextSourceFn PR_NULLABLE textSourceFn;
    void* PR_NULLABLE textSourceContext;
    CanvasFont* defaultFont;
    CanvasText text;
};

// The most segments, and the most operations, that a context on a GPU device keeps for a read to replay. Past either,
// the context draws in memory.
constexpr uint32_t kMaxSegments = 256;
constexpr uint32_t kMaxOperations = 16384;

PrAffine2 affineOf(PrDAffine2 transform) {
    return prAffine2FromDAffine2(transform);
}

bool affineIsFinite(PrDAffine2 t) {
    return canvasIsFinite(t.a, t.b, t.c, t.d, t.e, t.f);
}

bool invertible(PrDAffine2 transform) {
    PrDAffine2 inverse{};
    return prDAffine2Invert(transform, &inverse);
}

// Returns the extended sRGB of a used color, with straight alpha. A missing component is zero.
PrColor srgbOf(const PrCssUsedColor& color) {
    double in[3];
    for (uint32_t i = 0; i < 3; ++i)
        in[i] = (color.missing & (1u << i)) != 0 ? 0 : color.components[i];
    double out[3] = {in[0], in[1], in[2]};
    if (color.space != PrColorSpace_Srgb)
        prColorConvert(color.space, PrColorSpace_Srgb, in, out);
    double alpha = (color.missing & 8u) != 0 ? 0 : color.alpha;
    return PrColor{float(out[0]), float(out[1]), float(out[2]), float(alpha)};
}

// Parses `text` as a CSS color (html/#parsed-as-a-css-color-value), and writes it and, if `serialization` is not null,
// its serialization. Returns false if it does not parse.
bool parseColor(PrStringView text, const PrDomElement* PR_NULLABLE element, PrColor* color,
        PrRawString* PR_NULLABLE serialization) {
    PrCssUsedColor parsed{};
    if (prCssParseColor(text, element, &parsed) != PrStatus_Ok)
        return false;
    *color = srgbOf(parsed);
    if (serialization != nullptr)
        *serialization = prCssUsedColorSerialize(&parsed, PrCssColorSerialization_HtmlCompatible);
    return true;
}

// --- Styles ---

void styleReset(CanvasStyleValue* style) {
    prRawStringReset(&style->text);
    gradientRelease(style->gradient);
    patternRelease(style->pattern);
    *style = CanvasStyleValue{};
}

void styleCopy(CanvasStyleValue* out, const CanvasStyleValue& from) {
    *out = from;
    out->text = prRawStringClone(&from.text);
    if (from.gradient != nullptr)
        ++from.gradient->references;
    if (from.pattern != nullptr)
        ++from.pattern->references;
}

// --- The drawing state ---

void stateInit(CanvasState* state, CanvasFont* font) {
    *state = CanvasState{};
    state->transform = prDAffine2Identity();
    for (CanvasStyleValue& style : state->styles)
        style = CanvasStyleValue{
            .kind = PrCanvasStyleKind_Color,
            .color = PrColor{0, 0, 0, 1},
            .text = prRawStringExternal(kBlack),
        };
    state->globalAlpha = 1;
    state->smoothing = true;
    state->smoothingQuality = PrCanvasImageSmoothingQuality_Low;
    state->lineWidth = 1;
    state->miterLimit = 10;
    state->lineCap = PrCanvasLineCap_Butt;
    state->lineJoin = PrCanvasLineJoin_Miter;
    state->shadowText = prRawStringExternal(kTransparentBlack);
    state->filterText = prRawStringExternal(kNone);
    canvasFontRetain(font);
    state->font = font;
    state->lang = prRawStringExternal(kInherit);
    state->letterSpacing = CanvasSpacing{.unit = PrCssUnit_Px, .text = prRawStringExternal(kZeroLength)};
    state->wordSpacing = CanvasSpacing{.unit = PrCssUnit_Px, .text = prRawStringExternal(kZeroLength)};
    state->textAlign = PrCanvasTextAlign_Start;
    state->textBaseline = PrCanvasTextBaseline_Alphabetic;
    state->direction = PrCanvasDirection_Inherit;
    state->fontKerning = PrCanvasFontKerning_Auto;
    state->fontStretch = PrCanvasFontStretch_Normal;
    state->fontVariantCaps = PrCanvasFontVariantCaps_Normal;
    state->textRendering = PrCanvasTextRendering_Auto;
}

void stateReset(CanvasState* state) {
    for (uint32_t i = 0; i < state->clips.count; ++i)
        prPathDestroy(state->clips.data[i].path);
    state->clips.reset();
    for (CanvasStyleValue& style : state->styles)
        styleReset(&style);
    state->dashes.reset();
    prRawStringReset(&state->shadowText);
    prRawStringReset(&state->filterText);
    state->filters.reset();
    canvasFontRelease(state->font);
    prRawStringReset(&state->lang);
    prRawStringReset(&state->letterSpacing.text);
    prRawStringReset(&state->wordSpacing.text);
}

void stateCopy(CanvasState* out, const CanvasState& from) {
    prMemCopy(out, &from, sizeof(CanvasState));
    out->clips = {};
    out->clips.reserve(from.clips.count);
    for (uint32_t i = 0; i < from.clips.count; ++i) {
        const CanvasClip& clip = from.clips.data[i];
        out->clips.push(CanvasClip{prPathClone(clip.path), clip.id, clip.rule});
    }
    for (uint32_t i = 0; i < 2; ++i)
        styleCopy(&out->styles[i], from.styles[i]);
    out->dashes = {};
    if (from.dashes.count != 0)
        out->dashes.append(from.dashes.span());
    out->shadowText = prRawStringClone(&from.shadowText);
    out->filterText = prRawStringClone(&from.filterText);
    out->filters = {};
    if (from.filters.count != 0)
        out->filters.append(from.filters.span());
    canvasFontRetain(from.font);
    out->lang = prRawStringClone(&from.lang);
    out->letterSpacing.text = prRawStringClone(&from.letterSpacing.text);
    out->wordSpacing.text = prRawStringClone(&from.wordSpacing.text);
}

// --- Text ---

// Parses `text` as a CSS <length> of spacing (html/#dom-context-2d-letterspacing). Returns false if it is not one.
bool parseSpacing(PrStringView text, CanvasSpacing* out) {
    PrCssValue* value = prCssValueCreate();
    bool parsed = prCssValueParseNumeric(text, value) == PrStatus_Ok && prCssValueSize(value) == 1;
    PrCssValueFields fields = parsed ? prCssValueFields(value, 0) : PrCssValueFields{};
    PrCssNumericType type{};
    bool length = parsed && fields.kind == PrCssValueKind_Dimension && prCssNumericTypeFromUnit(fields.number.unit, &type);
    for (uint32_t i = 0; length && i < PrCssNumericBaseType_Count; ++i)
        length = type.exponents[i] == (i == PrCssNumericBaseType_Length ? 1 : 0);
    if (length)
        *out = CanvasSpacing{fields.number.value, fields.number.unit, prCssValueSerialize(value, 0, 1)};
    prCssValueDestroy(value);
    return length;
}

// Returns a spacing in px for text of `size` px. A unit relative to the font is relative to that size, with the
// fallbacks of css-values-4/#font-relative-lengths, and the root's font is the initial 16px. A unit relative to the
// viewport has no viewport to measure, and is zero.
double spacingPx(const CanvasSpacing& spacing, double size) {
    double unit = 0;
    switch (spacing.unit) {
        case PrCssUnit_Px: unit = 1; break;
        case PrCssUnit_Cm: unit = 96 / 2.54; break;
        case PrCssUnit_Mm: unit = 96 / 25.4; break;
        case PrCssUnit_Q: unit = 96 / 101.6; break;
        case PrCssUnit_In: unit = 96; break;
        case PrCssUnit_Pc: unit = 16; break;
        case PrCssUnit_Pt: unit = 96.0 / 72; break;
        case PrCssUnit_Em: unit = size; break;
        case PrCssUnit_Rem: unit = 16; break;
        case PrCssUnit_Ex: unit = size / 2; break;
        case PrCssUnit_Cap: unit = size * 0.7; break;
        case PrCssUnit_Ch: unit = size / 2; break;
        case PrCssUnit_Ic: unit = size; break;
        case PrCssUnit_Lh: unit = size * 1.2; break;
        default: break;
    }
    return spacing.value * unit;
}

// --- The bitmap ---

// Returns true if the bitmap holds each channel in 8 bits, and false if it holds half floats.
bool holdsBytes(const CanvasContext* c) {
    return c->format == PrPixelFormat_Rgba8;
}

size_t strideOf(const CanvasContext* c) {
    return size_t(c->extent.x) * prPixelFormatSize(c->format);
}

PrRect bitmapRect(const CanvasContext* c) {
    return PrRect{0, 0, float(c->extent.x), float(c->extent.y)};
}

// Tells the owner that the bitmap should be presented, the first time after a snapshot or a presentation.
void notify(CanvasContext* c) {
    if (c->notified || c->changedFn == nullptr)
        return;
    c->notified = true;
    c->changedFn(c->changedContext);
}

// Records that what the bitmap shows may have changed.
void touched(CanvasContext* c) {
    ++c->version;
    notify(c);
}

// Records that the bitmap's pixels changed (touched), which makes the snapshot stale.
void changed(CanvasContext* c) {
    touched(c);
    prTextureSourceRelease(c->snapshot);
    c->snapshot = nullptr;
}

// Makes the bitmap's texture hold its GPU texture afresh, which a consumer that kept what it made from the texels reads
// as a change (PrTextureView::changes), once its pixels change on the device.
void bitmapChanged(CanvasContext* c) {
    PrTextureView view = prTextureViewWhole(c->device, c->texture, PrTextureAlpha_Premultiplied);
    prTextureSet(c->bitmap, c->device, &view, 0);
}

// Returns the device and the texture cache of a target.
PrGpuDevice* PR_NULLABLE deviceOf(const CanvasContext* c, CanvasTarget target) {
    return target == CanvasTarget_Memory ? c->rasterizerDevice : c->device;
}

PrTextureCache* PR_NULLABLE texturesOf(const CanvasContext* c, CanvasTarget target) {
    return target == CanvasTarget_Memory ? c->rasterizerTextures : c->textures;
}

// --- Images ---

uint64_t imageKey(const CanvasImage* image) {
    return uint64_t(reinterpret_cast<uintptr_t>(image->source));
}

void imageFree(CanvasImage* image) {
    // The texture may outlive the image in what a renderer keeps, so it lets go of the texture on the target's device.
    PrTextureView none{};
    prTextureSet(image->texture, nullptr, &none, 0);
    prTextureRelease(image->texture);
    for (const PrTexture* realized : image->realized)
        prTextureRelease(realized);
    prTextureSourceRelease(image->source);
    prMemoryFree(image->texels);
    prMemoryFree(image);
}

// Makes an image that draws nothing yet, which the pending drawing draws.
CanvasImage* imageCreate(CanvasContext* c) {
    CanvasImage* image = allocZeroed<CanvasImage>();
    PrTextureView none{};
    image->texture = prTextureCreate(nullptr, &none, 0);
    c->images.push(image);
    return image;
}

// Records that the pending drawing draws `image`.
void imageUse(CanvasContext* c, CanvasImage* image) {
    if (image->pending == c->serial)
        return;
    image->pending = c->serial;
    ++image->uses;
    c->pendingImages.push(image);
}

// Drops the uses of `used`, and frees the images that nothing draws any longer.
void imagesRelease(CanvasContext* c, RawArray<CanvasImage*>* used) {
    bool unused = false;
    for (CanvasImage* image : *used)
        unused |= --image->uses == 0;
    used->reset();
    if (!unused)
        return;
    uint32_t kept = 0;
    for (CanvasImage* image : c->images) {
        if (image->uses == 0)
            imageFree(image);
        else
            c->images.data[kept++] = image;
    }
    c->images.count = kept;
    c->imageIndex.clear();
    for (uint32_t at = 0; at < kept; ++at) {
        if (c->images.data[at]->source != nullptr)
            c->imageIndex.insert(imageKey(c->images.data[at]), at);
    }
}

// Makes the texture of an image on the device of `target`, unless it has one that holds what the image needs: a
// source's from the target's cache, which waits for it in memory, or written pixels uploaded. Returns false if the
// image has not arrived on the device.
bool realize(CanvasContext* c, CanvasImage* image, CanvasTarget target) {
    const PrTexture* PR_NULLABLE& realized = image->realized[target];
    if (image->source == nullptr) {
        if (realized != nullptr)
            return true;
        PrGpuDevice* device = deviceOf(c, target);
        PrGpuTextureDesc desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(c->format), image->extent,
            PrGpuTextureUsageFlag_Sampled);
        desc.name = "canvas pixels";
        PrGpuTexture texture{};
        if (prGpuTextureCreate(device, &desc, &texture) != PrStatus_Ok)
            return true;
        size_t stride = size_t(image->extent.x) * prPixelFormatSize(c->format);
        prGpuTextureWrite(device, texture, PrIVec2{0, 0}, PrPixelView{image->texels, stride, image->extent});
        PrTextureView view = prTextureViewWhole(device, texture, PrTextureAlpha_Premultiplied);
        realized = prTextureCreate(device, &view, 0);
        prGpuTextureRelease(device, texture);
        return true;
    }
    PrTextureCache* textures = texturesOf(c, target);
    if (textures == nullptr)
        return true;
    const PrTexture* texture = nullptr;
    PrTextureCacheAsk ask = prTextureCacheAskEncoded(0);
    PrTextureCacheState state;
    if (target == CanvasTarget_Memory)
        state = prTextureCacheWait(textures, image->source, ask, &texture);
    else
        state = prTextureCacheRealize(textures, image->source, ask, &texture);
    prTextureRelease(realized);
    realized = texture;
    return state != PrTextureCacheState_Pending;
}

// Makes the texture that pictures draw an image with hold the image's texture on the device of `target`, animating as
// it does.
void imageShow(const CanvasContext* c, CanvasImage* image, CanvasTarget target) {
    PrTextureView view{};
    PrTextureFlags flags = 0;
    if (image->realized[target] != nullptr) {
        prTextureView(image->realized[target], &view);
        flags = prTextureFlags(image->realized[target]);
    }
    prTextureSet(image->texture, view.texture.id != 0 ? deviceOf(c, target) : nullptr, &view, flags);
}

// Returns the image of `source`, which the pending drawing then draws. The device's cache starts to realize a new image
// at once, so that it may have arrived by the time the bitmap is drawn there.
CanvasImage* imageOf(CanvasContext* c, const PrTextureSource* source) {
    uint64_t key = uint64_t(reinterpret_cast<uintptr_t>(source));
    uint32_t at = c->imageIndex.find(key, [&](uint32_t i) { return imageKey(c->images.data[i]); });
    CanvasImage* image = at != kHashMissing ? c->images.data[at] : nullptr;
    if (image == nullptr) {
        image = imageCreate(c);
        prTextureSourceRetain(source);
        image->source = source;
        c->imageIndex.insert(key, c->images.count - 1);
        if (!c->inMemory)
            realize(c, image, CanvasTarget_Device);
    }
    imageUse(c, image);
    return image;
}

// --- Segments ---

// Begins the pending drawing, empty.
void beginPending(CanvasContext* c) {
    prDrawRecorderBegin(c->recorder);
    c->recorded = false;
    c->pendingOperations = 0;
    c->openClips.clear();
}

// Drops the first `count` segments.
void dropSegments(CanvasContext* c, uint32_t count) {
    if (count == 0)
        return;
    for (uint32_t i = 0; i < count; ++i) {
        CanvasSegment& segment = c->segments.data[i];
        c->operations -= segment.operations;
        prDrawPictureRelease(segment.picture);
        imagesRelease(c, &segment.images);
    }
    c->segments.erase(0, count);
    for (uint32_t& drawn : c->drawn)
        drawn = drawn > count ? drawn - count : 0;
}

// Closes the clips that the pending drawing holds open.
void closeClips(CanvasContext* c) {
    for (uint32_t i = 0; i < c->openClips.count; ++i)
        prDrawPop(c->recorder);
    c->openClips.clear();
}

// Makes the pending drawing a segment. A bitmap without alpha is drawn over opaque black at the end of each, so that
// what it holds stays opaque.
void commit(CanvasContext* c) {
    if (!c->recorded)
        return;
    closeClips(c);
    if (!c->settings.alpha) {
        PrDrawGeometry bitmap = prDrawGeometryRect(bitmapRect(c));
        PrDrawPaint black{.color = PrColor{0, 0, 0, 1}, .composite = PrDrawComposite_DestinationOver};
        prDrawShape(c->recorder, bitmap, black);
    }
    c->segments.push(CanvasSegment{
        .picture = prDrawRecorderFinish(c->recorder),
        .images = c->pendingImages,
        .operations = c->pendingOperations,
    });
    c->operations += c->pendingOperations;
    c->pendingImages = {};
    ++c->serial;
    beginPending(c);
}

// Discards the pending drawing.
void discard(CanvasContext* c) {
    imagesRelease(c, &c->pendingImages);
    ++c->serial;
    beginPending(c);
}

// Forgets the drawing before a draw that replaces every pixel of the bitmap: the pending drawing, and every segment,
// which no target needs to hold or a read to replay once the draw is drawn.
void replaceAll(CanvasContext* c) {
    discard(c);
    dropSegments(c, c->segments.count);
}

// Returns a picture that plays the segments from `first` up to `last`, with a reference. The pending drawing is empty.
const PrDrawPicture* playOf(CanvasContext* c, uint32_t first, uint32_t last) {
    if (last - first == 1) {
        prDrawPictureRetain(c->segments.data[first].picture);
        return c->segments.data[first].picture;
    }
    prDrawRecorderBegin(c->recorder);
    for (uint32_t i = first; i < last; ++i)
        prDrawEmbed(c->recorder, c->segments.data[i].picture, PrDVec2{0, 0});
    const PrDrawPicture* picture = prDrawRecorderFinish(c->recorder);
    beginPending(c);
    return picture;
}

// Draws the segments that the device's texture does not hold into it, with the renderer that presents the context, in
// commands that it submits, up to the first that draws an image that has not arrived on the device. Returns false if
// such a segment waits, or if the device still compiles what they draw with (PrStatus_Pending), and then they draw at a
// later presentation.
bool drawDevice(CanvasContext* c) {
    uint32_t first = c->drawn[CanvasTarget_Device];
    uint32_t last = first;
    bool arrived = true;
    for (; last < c->segments.count; ++last) {
        for (CanvasImage* image : c->segments.data[last].images)
            arrived &= realize(c, image, CanvasTarget_Device);
        if (!arrived)
            break;
    }
    if (last == first)
        return arrived;
    for (uint32_t i = first; i < last; ++i) {
        for (CanvasImage* image : c->segments.data[i].images)
            imageShow(c, image, CanvasTarget_Device);
    }
    const PrDrawPicture* picture = playOf(c, first, last);
    if (c->frame == nullptr)
        c->frame = prDrawFrameCreate(c->renderer);
    PrGpuCommands* commands = nullptr;
    if (prGpuCommandsBegin(c->device, nullptr, &commands)) {
        PrDrawPlay play{.picture = picture};
        PrDrawTarget target{.extent = c->extent, .format = c->format, .commands = commands};
        PrStatus prepared = prDrawFramePrepare(c->frame, &play, &target);
        if (prepared == PrStatus_Ok) {
            PrGpuSubresources all{};
            prGpuCommandsTextureBarrier(commands, c->texture, all, PrGpuAccessFlag_ShaderRead,
                PrGpuAccessFlag_ColorAttachment);
            PrGpuPassDesc desc = prGpuPassDescColor(c->texture, PrGpuLoad_Keep, PrColor{});
            PrGpuPass* pass = prGpuPassBegin(commands, &desc);
            prDrawFrameRender(c->frame, pass, PrIVec2{0, 0});
            prGpuPassEnd(pass);
            prGpuCommandsTextureBarrier(commands, c->texture, all, PrGpuAccessFlag_ColorAttachment,
                PrGpuAccessFlag_ShaderRead);
        }
        prGpuCommandsSubmit(commands);
        if (prepared == PrStatus_Pending) {
            // The frame names the picture until it is prepared again.
            prDrawPictureRelease(c->drawing);
            c->drawing = picture;
            return false;
        }
    }
    // The frame names the picture until it is prepared again.
    prDrawPictureRelease(c->drawing);
    c->drawing = picture;
    c->drawn[CanvasTarget_Device] = last;
    bitmapChanged(c);
    return arrived;
}

// Makes the bitmap's pixels in memory, as the bitmap starts. Returns false for a bitmap without pixels, or without a
// renderer that draws them.
bool makePixels(CanvasContext* c) {
    if (c->pixels != nullptr)
        return true;
    if (c->bitmap == nullptr || c->rasterizer == nullptr)
        return false;
    size_t size = strideOf(c) * c->extent.y;
    c->pixels = static_cast<uint8_t*>(prMemoryAlloc(size));
    prMemZero(c->pixels, size);
    if (!c->settings.alpha) {
        uint32_t count = c->extent.x * c->extent.y;
        if (holdsBytes(c)) {
            for (uint32_t i = 0; i < count; ++i)
                c->pixels[i * 4 + 3] = 255;
        } else {
            PrFloat16* halves = reinterpret_cast<PrFloat16*>(c->pixels);
            for (uint32_t i = 0; i < count; ++i)
                halves[i * 4 + 3] = prFloat16FromFloat(1);
        }
    }
    c->uploaded = false;
    return true;
}

// Draws the segments that the pixels do not hold into them on the CPU, with the images that they draw decoded first.
// The pixels exist.
void drawMemory(CanvasContext* c) {
    uint32_t first = c->drawn[CanvasTarget_Memory];
    uint32_t last = c->segments.count;
    if (first == last)
        return;
    for (uint32_t i = first; i < last; ++i) {
        for (CanvasImage* image : c->segments.data[i].images) {
            realize(c, image, CanvasTarget_Memory);
            imageShow(c, image, CanvasTarget_Memory);
        }
    }
    const PrDrawPicture* picture = playOf(c, first, last);
    PrDrawPlay play{.picture = picture};
    prDrawRendererRenderPixels(c->rasterizer, &play, PrPixels{c->pixels, strideOf(c), c->extent}, c->format);
    prDrawPictureRelease(picture);
    c->drawn[CanvasTarget_Memory] = last;
    c->uploaded = false;
    prTextureSourceRelease(c->snapshot);
    c->snapshot = nullptr;
}

// Drops the segments that every target holds. The pixels are a target whether or not they exist yet, since a read
// replays what they do not hold, unless no renderer draws them.
void dropHeld(CanvasContext* c) {
    uint32_t held = c->rasterizer != nullptr ? c->drawn[CanvasTarget_Memory] : c->segments.count;
    if (!c->inMemory && c->drawn[CanvasTarget_Device] < held)
        held = c->drawn[CanvasTarget_Device];
    dropSegments(c, held);
}

// Makes a context on a GPU device that keeps more segments than a read should replay draw in memory from then on.
void limitHistory(CanvasContext* c) {
    if (c->inMemory || (c->segments.count <= kMaxSegments && c->operations <= kMaxOperations) || !makePixels(c))
        return;
    c->inMemory = true;
    drawMemory(c);
    dropHeld(c);
}

// Brings the pixels in memory up to date with what the context drew. Returns false for a bitmap without pixels.
bool readPixels(CanvasContext* c) {
    commit(c);
    if (!makePixels(c))
        return false;
    drawMemory(c);
    dropHeld(c);
    limitHistory(c);
    return true;
}

// Brings the device's texture up to date with what the context drew, as far as the images that it draws have arrived
// there. Returns false if drawing waits for an image.
bool present(CanvasContext* c) {
    commit(c);
    if (c->bitmap == nullptr)
        return true;
    limitHistory(c);
    bool arrived = true;
    if (!c->inMemory) {
        arrived = drawDevice(c);
    } else if (makePixels(c)) {
        drawMemory(c);
        if (!c->uploaded) {
            prGpuTextureWrite(c->device, c->texture, PrIVec2{0, 0}, PrPixelView{c->pixels, strideOf(c), c->extent});
            bitmapChanged(c);
            c->uploaded = true;
        }
    }
    dropHeld(c);
    return arrived;
}

// Fills the bitmap with transparent black, or with opaque black for a bitmap without alpha: the drawing before is
// forgotten, and a draw clears the bitmap whole.
void clearBitmap(CanvasContext* c) {
    replaceAll(c);
    if (c->bitmap != nullptr) {
        PrDrawGeometry bitmap = prDrawGeometryRect(bitmapRect(c));
        PrDrawComposite composite = c->settings.alpha ? PrDrawComposite_Clear : PrDrawComposite_SourceOver;
        prDrawShape(c->recorder, bitmap, PrDrawPaint{.color = PrColor{0, 0, 0, 1}, .composite = composite});
        c->recorded = true;
        ++c->pendingOperations;
    }
    changed(c);
}

// Frees the bitmap, with what the context recorded for it.
void freeBitmap(CanvasContext* c) {
    replaceAll(c);
    prMemoryFree(c->pixels);
    c->pixels = nullptr;
    prTextureRelease(c->bitmap);
    c->bitmap = nullptr;
    if (c->texture.id != 0)
        prGpuTextureRelease(c->device, c->texture);
    c->texture = PrGpuTexture{};
}

// Allocates the bitmap at `extent`, transparent or opaque black, and frees the previous one. A bitmap that the device
// cannot make, or that has no device, has no pixels.
void allocateBitmap(CanvasContext* c, PrUVec2 extent) {
    freeBitmap(c);
    c->extent = extent;
    bool sized = extent.x != 0 && extent.y != 0 && extent.x <= kPrCanvasBitmapMaxSize &&
        extent.y <= kPrCanvasBitmapMaxSize;
    if (sized && c->device != nullptr) {
        PrGpuTextureDesc desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(c->format), extent,
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        desc.name = "canvas";
        if (prGpuTextureCreate(c->device, &desc, &c->texture) == PrStatus_Ok) {
            PrTextureView view = prTextureViewWhole(c->device, c->texture, PrTextureAlpha_Premultiplied);
            c->bitmap = prTextureCreate(c->device, &view, 0);
        } else {
            c->texture = PrGpuTexture{};
        }
    }
    clearBitmap(c);
}

// Brings the clips that the pending drawing holds open in line with the clipping region: the areas that both share,
// outermost first, stay open, and the rest of the region's are pushed.
void syncClips(CanvasContext* c) {
    const RawArray<CanvasClip>& clips = c->state.clips;
    uint32_t shared = 0;
    while (shared < c->openClips.count && shared < clips.count && c->openClips.data[shared] == clips.data[shared].id)
        ++shared;
    while (c->openClips.count > shared) {
        prDrawPop(c->recorder);
        c->openClips.pop();
    }
    for (uint32_t i = shared; i < clips.count; ++i) {
        PrDrawClip clip{.geometry = prDrawGeometryPath(clips.data[i].path, clips.data[i].rule)};
        prDrawPushClip(c->recorder, clip);
        c->openClips.push(clips.data[i].id);
    }
}

// Reads the pixel at `index` of pixels in `format`, premultiplied, as straight-alpha extended sRGB.
PrColor readPixel(const uint8_t* pixels, PrPixelFormat format, size_t index) {
    PrColor p{};
    if (format == PrPixelFormat_Rgba8) {
        const uint8_t* q = pixels + index * 4;
        p = PrColor{q[0] / 255.0f, q[1] / 255.0f, q[2] / 255.0f, q[3] / 255.0f};
    } else {
        const PrFloat16* q = reinterpret_cast<const PrFloat16*>(pixels) + index * 4;
        p = PrColor{prFloat16ToFloat(q[0]), prFloat16ToFloat(q[1]), prFloat16ToFloat(q[2]), prFloat16ToFloat(q[3])};
    }
    if (p.a <= 0)
        return PrColor{0, 0, 0, 0};
    return PrColor{p.r / p.a, p.g / p.a, p.b / p.a, p.a};
}

// Writes `color`, straight-alpha extended sRGB, premultiplied to the pixel at `index` of pixels in `format`. Without
// `alpha`, the pixel is opaque.
void writePixel(uint8_t* pixels, PrPixelFormat format, bool alpha, size_t index, PrColor color) {
    float a = alpha ? prF32Clamp(color.a, 0, 1) : 1;
    PrColor p{color.r * a, color.g * a, color.b * a, a};
    if (format == PrPixelFormat_Rgba8) {
        uint8_t* q = pixels + index * 4;
        const float channels[] = {p.r, p.g, p.b, p.a};
        for (uint32_t i = 0; i < 4; ++i)
            q[i] = uint8_t(prF32Round(prF32Clamp(channels[i], 0, 1) * 255));
        return;
    }
    PrFloat16* q = reinterpret_cast<PrFloat16*>(pixels) + index * 4;
    q[0] = prFloat16FromFloat(p.r);
    q[1] = prFloat16FromFloat(p.g);
    q[2] = prFloat16FromFloat(p.b);
    q[3] = prFloat16FromFloat(p.a);
}

// Reads the pixel at `index` of ImageData pixels of `format` as straight alpha in the data's space.
PrColor readData(const void* pixels, PrCanvasPixelFormat format, size_t index) {
    if (format == PrCanvasPixelFormat_RgbaUnorm8) {
        const uint8_t* q = static_cast<const uint8_t*>(pixels) + index * 4;
        return PrColor{q[0] / 255.0f, q[1] / 255.0f, q[2] / 255.0f, q[3] / 255.0f};
    }
    const PrFloat16* q = static_cast<const PrFloat16*>(pixels) + index * 4;
    return PrColor{prFloat16ToFloat(q[0]), prFloat16ToFloat(q[1]), prFloat16ToFloat(q[2]), prFloat16ToFloat(q[3])};
}

void writeData(void* pixels, PrCanvasPixelFormat format, size_t index, PrColor color) {
    if (format == PrCanvasPixelFormat_RgbaUnorm8) {
        uint8_t* q = static_cast<uint8_t*>(pixels) + index * 4;
        const float channels[] = {color.r, color.g, color.b, color.a};
        for (uint32_t i = 0; i < 4; ++i)
            q[i] = uint8_t(prF32Round(prF32Clamp(channels[i], 0, 1) * 255));
        return;
    }
    PrFloat16* q = static_cast<PrFloat16*>(pixels) + index * 4;
    q[0] = prFloat16FromFloat(color.r);
    q[1] = prFloat16FromFloat(color.g);
    q[2] = prFloat16FromFloat(color.b);
    q[3] = prFloat16FromFloat(color.a);
}

// Returns `color` with its components converted from `from` to `to`, sRGB or Display P3.
PrColor convertColor(PrColor color, PrColorSpace from, PrColorSpace to) {
    if (from == to)
        return color;
    double in[3] = {double(color.r), double(color.g), double(color.b)};
    double out[3];
    prColorConvert(from, to, in, out);
    return PrColor{float(out[0]), float(out[1]), float(out[2]), color.a};
}

// --- Paint ---

// Returns the sampling that images are drawn with (html/#dom-context-2d-imagesmoothingenabled).
PrDrawSampling samplingOf(const CanvasState& state) {
    if (!state.smoothing)
        return PrDrawSampling_Nearest;
    switch (state.smoothingQuality) {
        case PrCanvasImageSmoothingQuality_Medium: return PrDrawSampling_Mipmap;
        case PrCanvasImageSmoothingQuality_High: return PrDrawSampling_Cubic;
        default: return PrDrawSampling_Linear;
    }
}

// Writes the brush of a gradient, from gradient space into the space of the draw through `transform`. Returns false if
// the gradient paints nothing: it has no stops, its geometry is degenerate (html/#dom-context-2d-createlineargradient),
// or it is radial under a transform that collapses the plane.
bool gradientBrush(const CanvasGradient& g, PrDAffine2 transform, PrDrawBrush* out) {
    if (g.stops.count == 0)
        return false;
    PrVec2 start{float(g.start.x), float(g.start.y)};
    PrVec2 end{float(g.end.x), float(g.end.y)};
    switch (g.kind) {
        case PrDrawBrushKind_Linear:
            if (g.start.x == g.end.x && g.start.y == g.end.y)
                return false;
            *out = prDrawBrushLinear(start, end, g.stops.data, g.stops.count);
            break;
        case PrDrawBrushKind_Radial:
            if ((g.start.x == g.end.x && g.start.y == g.end.y && g.startRadius == g.endRadius) ||
                    !invertible(transform))
                return false;
            *out = prDrawBrushRadial(start, float(g.startRadius), end, float(g.endRadius), g.stops.data, g.stops.count);
            break;
        default:
            if (!invertible(transform))
                return false;
            *out = prDrawBrushConic(start, float(g.angle), g.stops.data, g.stops.count);
            break;
    }
    out->interpolationAlpha = PrDrawAlpha_Straight;
    out->transform = affineOf(transform);
    return true;
}

// Writes the brush of a pattern, from the pattern's space through its own transform and then `transform`. Returns false
// if the context draws no images, or if the pattern is under a transform that collapses the plane. Such a pattern
// paints nothing.
bool patternBrush(CanvasContext* c, const CanvasPattern& p, PrDAffine2 transform, PrDrawSampling sampling, PrDrawBrush* out) {
    PrDAffine2 mapped = prDAffine2Concat(p.transform, transform);
    if (c->textures == nullptr || !invertible(mapped))
        return false;
    CanvasImage* image = imageOf(c, p.image);
    const PrTextureDesc& desc = *prTextureSourceDesc(p.image);
    PrUVec2 pixels = prTextureDescDisplayedExtent(&desc);
    PrRect displayed{0, 0, float(pixels.x), float(pixels.y)};
    PrDrawSource source = prDrawSourceTexture(image->texture, displayed, desc.orientation);
    *out = prDrawBrushImage(source, PrRect{0, 0, p.extent.x, p.extent.y}, sampling);
    bool repeatX = p.repetition == PrCanvasRepetition_Repeat || p.repetition == PrCanvasRepetition_RepeatX;
    bool repeatY = p.repetition == PrCanvasRepetition_Repeat || p.repetition == PrCanvasRepetition_RepeatY;
    out->image.tiles.x = repeatX ? PrDrawExtend_Repeat : PrDrawExtend_None;
    out->image.tiles.y = repeatY ? PrDrawExtend_Repeat : PrDrawExtend_None;
    out->transform = affineOf(mapped);
    // The orientation applies to the finished brush. It swaps the axes that repeat, and it is concatenated with the
    // brush's transform.
    prDrawBrushImageUpright(out, desc.orientation, PrRect{0, 0, float(desc.extent.x), float(desc.extent.y)});
    return true;
}

// The paint of a draw: a color, or a brush that `paint` points to.
struct CanvasPaint {
    PrDrawPaint paint;
    PrDrawBrush brush;
};

// Writes the paint of style `role` at the global alpha (html/#drawing-model), with brush space mapped through
// `brushTransform` into the space of the draw. A style that paints nothing paints transparent black.
void paintOf(CanvasContext* c, PrCanvasStyleRole role, PrDAffine2 brushTransform, CanvasPaint* out) {
    const CanvasState& s = c->state;
    const CanvasStyleValue& style = s.styles[role];
    *out = CanvasPaint{};
    bool brushed = false;
    if (style.kind == PrCanvasStyleKind_Gradient)
        brushed = gradientBrush(*style.gradient, brushTransform, &out->brush);
    else if (style.kind == PrCanvasStyleKind_Pattern)
        brushed = patternBrush(c, *style.pattern, brushTransform, samplingOf(s), &out->brush);
    if (brushed) {
        out->brush.opacity = float(s.globalAlpha);
        out->paint.brush = &out->brush;
    } else if (style.kind == PrCanvasStyleKind_Color) {
        PrColor color = style.color;
        color.a *= float(s.globalAlpha);
        out->paint.color = color;
    }
}

// Returns the stroke of the line styles, in the space of the draw. Its dashes are valid until the next call.
PrDrawStroke strokeOf(CanvasContext* c) {
    const CanvasState& s = c->state;
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = float(s.lineWidth);
    stroke.shape.miterLimit = float(s.miterLimit);
    constexpr PrPathJoin kJoins[] = {PrPathJoin_Round, PrPathJoin_Bevel, PrPathJoin_Miter};
    constexpr PrPathCap kCaps[] = {PrPathCap_Butt, PrPathCap_Round, PrPathCap_Square};
    stroke.shape.join = kJoins[s.lineJoin];
    stroke.shape.startCap = kCaps[s.lineCap];
    stroke.shape.endCap = kCaps[s.lineCap];
    stroke.shape.dashCap = kCaps[s.lineCap];
    c->dashes.clear();
    for (uint32_t i = 0; i < s.dashes.count; ++i)
        c->dashes.push(float(s.dashes.data[i]));
    stroke.shape.dashes = c->dashes.count != 0 ? c->dashes.data : nullptr;
    stroke.shape.dashCount = c->dashes.count;
    stroke.shape.dashOffset = float(s.dashOffset);
    return stroke;
}

// Returns true if shadows are drawn (html/#when-shadows-are-drawn).
bool drawsShadow(const CanvasState& s) {
    return s.shadowColor.a > 0 && (s.shadowBlur > 0 || s.shadowOffset.x != 0 || s.shadowOffset.y != 0);
}

// Appends the nodes of the current filter to `builder`, reading what a draw paints, and returns the node of its result,
// or the draw itself for a filter that adds no node. A reference to a filter element draws as no filter, as one in a
// document that is not loaded does (html/#dom-context-2d-filter).
PrDrawFilterInput appendFilter(const CanvasState& s, PrDrawFilterBuilder* builder) {
    PrDrawFilterInput input = PrDrawFilterInput_Source;
    for (uint32_t i = 0; i < s.filters.count; ++i) {
        if (s.filters.data[i].kind != PrLayoutFilterKind_Source)
            input = prLayoutFilterAppend(&s.filters.data[i], input, PrImageEdgeMode_None, builder);
    }
    return input;
}

// Returns true if the current filter adds a node to what a draw paints.
bool hasFilter(const CanvasState& s) {
    for (uint32_t i = 0; i < s.filters.count; ++i) {
        if (s.filters.data[i].kind != PrLayoutFilterKind_Source)
            return true;
    }
    return false;
}

// Creates the filter of what a draw paints: the current filter, with one reference for the caller. Returns null for
// none.
const PrDrawFilter* PR_NULLABLE drawFilter(const CanvasState& s) {
    if (!hasFilter(s))
        return nullptr;
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    appendFilter(s, builder);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    return filter;
}

// Creates the filter that turns what a draw paints into its shadow (html/#shadows): the alpha of what it paints through
// the current filter, offset, blurred by half the shadow blur, and in the shadow's color.
const PrDrawFilter* shadowFilter(const CanvasState& s) {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    float sigma = float(s.shadowBlur / 2);
    PrDrawFilterNode shadow{.kind = PrDrawFilterKind_Shadow, .inputs = {appendFilter(s, builder)}};
    shadow.shadow = PrDrawFilterShadow{
        .offset = PrVec2{float(s.shadowOffset.x), float(s.shadowOffset.y)},
        .sigma = PrVec2{sigma, sigma},
        .color = s.shadowColor,
        .alone = true,
    };
    prDrawFilterBuilderAdd(builder, &shadow);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    return filter;
}

// Returns true if an operator changes what lies beneath where the source is transparent, so that a draw with it is a
// layer over the clipping region (html/#drawing-model). Clear changes only what the draw covers, so that clearing a
// shape erases that shape, which is what content draws it for.
bool unboundedOperation(PrDrawComposite composite) {
    return composite != PrDrawComposite_Clear && prDrawCompositeIsUnbounded(composite);
}

// Returns true if `rect`, mapped through `transform`, covers the bitmap.
bool coversBitmap(const CanvasContext* c, PrDAffine2 transform, double left, double top, double right, double bottom) {
    if (transform.b != 0 || transform.c != 0)
        return false;
    double x0 = transform.a * left + transform.e;
    double x1 = transform.a * right + transform.e;
    double y0 = transform.d * top + transform.f;
    double y1 = transform.d * bottom + transform.f;
    return prF64Min(x0, x1) <= 0 && prF64Max(x0, x1) >= double(c->extent.x) && prF64Min(y0, y1) <= 0 &&
        prF64Max(y0, y1) >= double(c->extent.y);
}

// Readies the pending drawing for a draw in the current compositing, and returns false if the bitmap has no pixels to
// draw into. A draw that replaces every pixel of the bitmap forgets the drawing before it: one that copies, which
// clears what it does not cover, and one that `covers` the bitmap with opaque paint, source-over, which the caller
// knows of its shape and paint. Either replaces only without a clip, and the second without a shadow or a filter.
bool beginDraw(CanvasContext* c, bool covers) {
    if (c->bitmap == nullptr)
        return false;
    const CanvasState& s = c->state;
    const CanvasOperation& operation = kOperations[s.operation];
    bool copies = operation.composite == PrDrawComposite_Copy;
    bool paints = covers && operation.composite == PrDrawComposite_SourceOver &&
        operation.blendMode == PrDrawBlendMode_Normal && !drawsShadow(s) && !hasFilter(s);
    if (s.clips.count == 0 && (copies || paints))
        replaceAll(c);
    syncClips(c);
    return true;
}

// Draws a shape as the drawing model says (html/#drawing-model), after beginDraw: `record` records it under
// `shapeTransform` with the paint that it is passed. `paint` holds the global alpha already. A shadow, and an operator
// that changes what lies beneath a transparent source, are layers in the bitmap's space around the shape.
template <typename Record>
void drawPainted(CanvasContext* c, PrDrawPaint paint, PrDAffine2 shapeTransform, Record record) {
    const CanvasState& s = c->state;
    const CanvasOperation& operation = kOperations[s.operation];
    PrDrawTransform transform{.affine = shapeTransform};
    auto shape = [&](PrDrawPaint shapePaint) {
        prDrawPushTransform(c->recorder, transform);
        record(shapePaint);
        prDrawPop(c->recorder);
    };
    // A layer whose operator changes what lies beneath a transparent source changes the whole clipping region.
    auto layerOf = [&](const PrDrawFilter* PR_NULLABLE filter) {
        PrDrawLayer layer = prDrawLayerDefault();
        layer.composite = operation.composite;
        layer.blendMode = operation.blendMode;
        layer.filter = filter;
        if (unboundedOperation(operation.composite))
            layer.bounds = bitmapRect(c);
        return layer;
    };
    PrDrawPaint plain = paint;
    plain.composite = PrDrawComposite_SourceOver;
    plain.blendMode = PrDrawBlendMode_Normal;
    if (drawsShadow(s)) {
        const PrDrawFilter* filter = shadowFilter(s);
        PrDrawLayer layer = layerOf(filter);
        prDrawPushLayer(c->recorder, &layer);
        shape(plain);
        prDrawPop(c->recorder);
        prDrawFilterRelease(filter);
    }
    const PrDrawFilter* filter = drawFilter(s);
    if (filter != nullptr || unboundedOperation(operation.composite)) {
        PrDrawLayer layer = layerOf(filter);
        prDrawPushLayer(c->recorder, &layer);
        shape(plain);
        prDrawPop(c->recorder);
        prDrawFilterRelease(filter);
    } else {
        paint.composite = operation.composite;
        paint.blendMode = operation.blendMode;
        shape(paint);
    }
    c->recorded = true;
    ++c->pendingOperations;
    touched(c);
}

// Draws a shape in style `role`, stroked with `stroke` unless it is null, with brush space mapped by `brushTransform`
// into the space of the shape (drawPainted). `covers` says that the shape covers the bitmap (beginDraw).
template <typename Record>
void drawStyled(CanvasContext* c, PrCanvasStyleRole role, const PrDrawStroke* PR_NULLABLE stroke,
        PrDAffine2 shapeTransform, PrDAffine2 brushTransform, bool covers, Record record) {
    const CanvasState& s = c->state;
    const CanvasStyleValue& style = s.styles[role];
    bool opaque = style.kind == PrCanvasStyleKind_Color && style.color.a >= 1 && s.globalAlpha >= 1;
    if (!beginDraw(c, covers && opaque && stroke == nullptr))
        return;
    CanvasPaint painted;
    paintOf(c, role, brushTransform, &painted);
    painted.paint.stroke = stroke;
    drawPainted(c, painted.paint, shapeTransform, record);
}

// Returns a copy of `path` mapped through `transform`.
PrPath* mappedPath(const PrPath* path, PrDAffine2 transform) {
    PrPath* mapped = prPathCreate();
    prPathAddPath(mapped, path, affineOf(transform));
    return mapped;
}

// Strokes `path`, in the space of `transform`, with the line styles (html/#trace-a-path) and the stroke style.
void strokePath(CanvasContext* c, const PrPath* path, PrDAffine2 transform) {
    PrPath* traced = prPathCreate();
    canvasPathPrune(path, traced);
    PrDrawStroke stroke = strokeOf(c);
    PrDrawGeometry geometry = prDrawGeometryPath(traced, PrPathFillRule_NonZero);
    drawStyled(c, PrCanvasStyleRole_Stroke, &stroke, transform, prDAffine2Identity(), false, [&](PrDrawPaint paint) {
        prDrawShape(c->recorder, geometry, paint);
    });
    prPathDestroy(traced);
}

// Returns the intended path of `path` (html/#intended-path) in the space of the current transform, as a new path that
// the caller frees. The current default path is mapped back from the bitmap's space. Returns null if the transform
// collapses the plane, where the current default path has no such space.
PrPath* PR_NULLABLE userPath(const CanvasContext* c, const CanvasPath* PR_NULLABLE path) {
    if (path != nullptr)
        return prPathClone(path->path);
    PrDAffine2 inverse{};
    if (!prDAffine2Invert(c->state.transform, &inverse))
        return nullptr;
    return mappedPath(c->path.path, inverse);
}

// Adds a stop to a gradient, after the stops at its offset.
void addStop(CanvasGradient* g, PrDrawColorStop stop) {
    uint32_t at = g->stops.count;
    while (at > 0 && g->stops.data[at - 1].offset > stop.offset)
        --at;
    g->stops.insert(at, stop);
}

// Returns the text styles as the text preparation algorithm reads them (html/#text-preparation-algorithm), with what
// inherits taken from `source`.
CanvasTextStyle textStyleOf(const CanvasContext* c, const PrCanvasTextSource& source) {
    const CanvasState& s = c->state;
    double size = double(prCssFontStyle(s.font->css).size);
    PrStringView lang = prRawStringView(&s.lang);
    PrLocale locale = lang == kInherit ? source.language : lang.size == 0 ? PrLocale(0) : prLocaleFromTag(lang);
    PrTextDirection direction = source.direction;
    if (s.direction == PrCanvasDirection_Ltr)
        direction = PrTextDirection_Ltr;
    else if (s.direction == PrCanvasDirection_Rtl)
        direction = PrTextDirection_Rtl;
    // The attributes that override the font's width and capitals do so only where they are not normal.
    PrTextCaps caps = PrTextCaps(s.fontVariantCaps);
    if (caps == PrTextCaps_Normal && prCssFontSmallCaps(s.font->css))
        caps = PrTextCaps_Small;
    float width;
    if (s.fontStretch != PrCanvasFontStretch_Normal)
        width = kStretchWidths[s.fontStretch];
    else
        width = prCssFontStyle(s.font->css).width;
    return CanvasTextStyle{
        .font = s.font,
        .align = s.textAlign,
        .baseline = s.textBaseline,
        .direction = direction,
        .locale = locale,
        .letterSpacing = spacingPx(s.letterSpacing, size),
        .wordSpacing = spacingPx(s.wordSpacing, size),
        .kerning = PrTextKerning(s.fontKerning),
        .caps = caps,
        .width = width,
    };
}

// Sets `text` in the text styles into the context's text. Returns false if the context sets no text.
bool setText(CanvasContext* c, PrStringView text) {
    PrCanvasTextSource source{};
    if (c->textSourceFn == nullptr || !c->textSourceFn(c->textSourceContext, &source))
        return false;
    return canvasTextSet(&c->text, text, textStyleOf(c, source), source.fonts, source.shaper);
}

// Fills or strokes text in style `role` (html/#dom-context-2d-filltext): the glyphs placed from (x, y), condensed
// across to `maxWidth` if they are wider.
void drawText(CanvasContext* c, PrStringView source, double x, double y, const double* PR_NULLABLE maxWidth,
        PrCanvasStyleRole role) {
    if (!canvasIsFinite(x, y) || (maxWidth != nullptr && (!canvasIsFinite(*maxWidth) || !(*maxWidth > 0))))
        return;
    if (c->bitmap == nullptr || !setText(c, source) || c->text.runs.count == 0)
        return;
    double scale = maxWidth != nullptr && c->text.width > *maxWidth ? *maxWidth / c->text.width : 1;
    PrDAffine2 local{.a = scale, .d = 1, .e = x, .f = y};
    PrDAffine2 brush{.a = 1 / scale, .d = 1, .e = -x / scale, .f = -y};
    PrDrawStroke stroke = strokeOf(c);
    drawStyled(c, role, role == PrCanvasStyleRole_Stroke ? &stroke : nullptr,
        prDAffine2Concat(local, c->state.transform), brush, false, [&](PrDrawPaint paint) {
            for (uint32_t i = 0; i < c->text.runs.count; ++i)
                prDrawGlyphs(c->recorder, &c->text.runs.data[i], PrVec2{0, 0}, paint);
        });
}

// Returns a source that holds a copy of the bitmap's pixels. Half-float pixels hold encoded values, as a target does.
// They are decoded to the linear values that a source of floats holds.
const PrTextureSource* snapshotOf(PrPixelView pixels, PrPixelFormat format, PrTextureAlpha alpha) {
    if (format != PrPixelFormat_RgbaF16)
        return prTextureSourceCreateCopy(pixels, format, alpha);
    PrUVec2 extent = pixels.extent;
    size_t stride = size_t(extent.x) * 8;
    uint8_t* linear = static_cast<uint8_t*>(prMemoryAlloc(stride * extent.y));
    bool premultiplied = alpha == PrTextureAlpha_Premultiplied;
    for (uint32_t y = 0; y < extent.y; ++y) {
        for (uint32_t x = 0; x < extent.x; ++x) {
            PrFloat16 texel[4];
            prMemCopy(texel, pixels.data + y * pixels.stride + x * 8, sizeof(texel));
            float a = alpha == PrTextureAlpha_None ? 1 : prF32Clamp(prFloat16ToFloat(texel[3]), 0, 1);
            for (uint32_t k = 0; k < 3; ++k) {
                float c = prFloat16ToFloat(texel[k]);
                if (premultiplied)
                    c = a > 0 ? c / a : 0;
                float decoded = prColorTransferDecode(PrColorTransfer_Srgb, prF32Abs(c));
                decoded = c < 0 ? -decoded : decoded;
                texel[k] = prFloat16FromFloat(premultiplied ? decoded * a : decoded);
            }
            prMemCopy(linear + y * stride + x * 8, texel, sizeof(texel));
        }
    }
    const PrTextureSource* source = prTextureSourceCreateCopy(PrPixelView{linear, stride, extent}, format, alpha);
    prMemoryFree(linear);
    return source;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrCanvasGradient : CanvasGradient {};
struct PrCanvasPattern : CanvasPattern {};
struct PrCanvasPath2D : CanvasPath {};
struct PrCanvas : CanvasContext {};

PrCanvasSettings prCanvasSettingsDefault(void) {
    return PrCanvasSettings{.alpha = true, .colorSpace = PrColorSpace_Srgb, .colorType = PrCanvasColorType_Unorm8};
}

uint32_t prCanvasPixelFormatSize(PrCanvasPixelFormat format) {
    return format == PrCanvasPixelFormat_RgbaUnorm8 ? 4 : 8;
}

// ---------------------------------------------------------------------------------------------------------------------
// CanvasGradient

PrCanvasGradient* prCanvasGradientCreateLinear(double x0, double y0, double x1, double y1) {
    PR_ASSERT(canvasIsFinite(x0, y0, x1, y1));
    PrCanvasGradient* g = allocZeroed<PrCanvasGradient>();
    g->references = 1;
    g->kind = PrDrawBrushKind_Linear;
    g->start = PrDVec2{x0, y0};
    g->end = PrDVec2{x1, y1};
    return g;
}

PrStatus prCanvasGradientCreateRadial(double x0, double y0, double r0, double x1, double y1, double r1,
        PrCanvasGradient* PR_NULLABLE* PR_NONNULL out) {
    PR_ASSERT(canvasIsFinite(x0, y0, r0, x1, y1, r1));
    *out = nullptr;
    if (r0 < 0 || r1 < 0)
        return PrStatus_OutOfRange;
    PrCanvasGradient* g = allocZeroed<PrCanvasGradient>();
    g->references = 1;
    g->kind = PrDrawBrushKind_Radial;
    g->start = PrDVec2{x0, y0};
    g->startRadius = r0;
    g->end = PrDVec2{x1, y1};
    g->endRadius = r1;
    *out = g;
    return PrStatus_Ok;
}

PrCanvasGradient* prCanvasGradientCreateConic(double startAngle, double x, double y) {
    PR_ASSERT(canvasIsFinite(startAngle, x, y));
    PrCanvasGradient* g = allocZeroed<PrCanvasGradient>();
    g->references = 1;
    g->kind = PrDrawBrushKind_Conic;
    g->start = PrDVec2{x, y};
    g->angle = startAngle;
    return g;
}

void prCanvasGradientRetain(PrCanvasGradient* gradient) {
    ++gradient->references;
}

void prCanvasGradientRelease(PrCanvasGradient* PR_NULLABLE gradient) {
    gradientRelease(gradient);
}

PrStatus prCanvasGradientAddColorStop(PrCanvasGradient* gradient, double offset, PrStringView color) {
    PR_ASSERT(!prF64IsNan(offset));
    if (!(offset >= 0 && offset <= 1))
        return PrStatus_OutOfRange;
    PrColor parsed{};
    if (!parseColor(color, nullptr, &parsed, nullptr))
        return PrStatus_Syntax;
    addStop(gradient, PrDrawColorStop{.offset = float(offset), .color = parsed});
    return PrStatus_Ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// CanvasPattern

PrCanvasPattern* prCanvasPatternCreate(const PrCanvasImageSource* source, PrCanvasRepetition repetition) {
    PrCanvasPattern* pattern = allocZeroed<PrCanvasPattern>();
    pattern->references = 1;
    prTextureSourceRetain(source->image);
    pattern->image = source->image;
    pattern->extent = source->extent;
    pattern->repetition = repetition;
    pattern->originClean = source->originClean;
    pattern->transform = prDAffine2Identity();
    return pattern;
}

void prCanvasPatternRetain(PrCanvasPattern* pattern) {
    ++pattern->references;
}

void prCanvasPatternRelease(PrCanvasPattern* PR_NULLABLE pattern) {
    patternRelease(pattern);
}

void prCanvasPatternSetTransform(PrCanvasPattern* pattern, PrDAffine2 transform) {
    if (affineIsFinite(transform))
        pattern->transform = transform;
}

// ---------------------------------------------------------------------------------------------------------------------
// Path2D

PrCanvasPath2D* prCanvasPath2DCreate(void) {
    PrCanvasPath2D* path = allocZeroed<PrCanvasPath2D>();
    canvasPathInit(path);
    return path;
}

PrCanvasPath2D* prCanvasPath2DCreateFromPathData(PrStringView data) {
    PrCanvasPath2D* path = prCanvasPath2DCreate();
    canvasPathAppendData(path, data);
    return path;
}

PrCanvasPath2D* prCanvasPath2DCreateCopy(const PrCanvasPath2D* path) {
    PrCanvasPath2D* copy = prCanvasPath2DCreate();
    canvasPathCopy(copy, *path);
    return copy;
}

void prCanvasPath2DDestroy(PrCanvasPath2D* PR_NULLABLE path) {
    if (path == nullptr)
        return;
    canvasPathReset(path);
    prMemoryFree(path);
}

void prCanvasPath2DAddPath(PrCanvasPath2D* path, const PrCanvasPath2D* other, PrDAffine2 transform) {
    canvasPathAddPath(path, *other, transform);
}

void prCanvasPath2DClosePath(PrCanvasPath2D* path) {
    canvasPathClose(path);
}

void prCanvasPath2DMoveTo(PrCanvasPath2D* path, double x, double y) {
    canvasPathMoveTo(path, prDAffine2Identity(), x, y);
}

void prCanvasPath2DLineTo(PrCanvasPath2D* path, double x, double y) {
    canvasPathLineTo(path, prDAffine2Identity(), x, y);
}

void prCanvasPath2DQuadraticCurveTo(PrCanvasPath2D* path, double cpx, double cpy, double x, double y) {
    canvasPathQuadraticCurveTo(path, prDAffine2Identity(), cpx, cpy, x, y);
}

void prCanvasPath2DBezierCurveTo(PrCanvasPath2D* path, double cp1x, double cp1y, double cp2x, double cp2y, double x,
        double y) {
    canvasPathBezierCurveTo(path, prDAffine2Identity(), cp1x, cp1y, cp2x, cp2y, x, y);
}

PrStatus prCanvasPath2DArcTo(PrCanvasPath2D* path, double x1, double y1, double x2, double y2, double radius) {
    return canvasPathArcTo(path, prDAffine2Identity(), x1, y1, x2, y2, radius);
}

void prCanvasPath2DRect(PrCanvasPath2D* path, double x, double y, double w, double h) {
    canvasPathRect(path, prDAffine2Identity(), x, y, w, h);
}

PrStatus prCanvasPath2DRoundRect(PrCanvasPath2D* path, double x, double y, double w, double h,
        const PrDVec2* PR_NULLABLE radii, uint32_t radiusCount) {
    return canvasPathRoundRect(path, prDAffine2Identity(), x, y, w, h, radii, radiusCount);
}

PrStatus prCanvasPath2DArc(PrCanvasPath2D* path, double x, double y, double radius, double startAngle,
        double endAngle, bool counterclockwise) {
    return canvasPathEllipse(path, prDAffine2Identity(), x, y, radius, radius, 0, startAngle, endAngle,
        counterclockwise);
}

PrStatus prCanvasPath2DEllipse(PrCanvasPath2D* path, double x, double y, double radiusX, double radiusY,
        double rotation, double startAngle, double endAngle, bool counterclockwise) {
    return canvasPathEllipse(path, prDAffine2Identity(), x, y, radiusX, radiusY, rotation, startAngle, endAngle,
        counterclockwise);
}

// ---------------------------------------------------------------------------------------------------------------------
// CanvasRenderingContext2D

PrCanvas* prCanvasCreate(const PrCanvasDesc* desc) {
    PR_ASSERT(desc->settings.colorSpace == PrColorSpace_Srgb || desc->settings.colorSpace == PrColorSpace_DisplayP3);
    PrCanvas* c = allocZeroed<PrCanvas>();
    c->settings = desc->settings;
    c->element = desc->element;
    // A bitmap holds 8 bits a channel only for unorm8 sRGB. Half floats hold the range of any other: float16 color, and
    // a Display P3 color space, whose colors are extended sRGB outside sRGB's gamut.
    bool bytes = c->settings.colorType == PrCanvasColorType_Unorm8 && c->settings.colorSpace == PrColorSpace_Srgb;
    c->format = bytes ? PrPixelFormat_Rgba8 : PrPixelFormat_RgbaF16;
    c->originClean = true;
    c->renderer = desc->renderer;
    c->device = desc->renderer != nullptr ? prDrawRendererDevice(desc->renderer) : nullptr;
    c->textures = desc->textures;
    // A renderer that draws in memory is the rasterizer, and draws the pixels that it presents. A context to be read
    // frequently draws them from the start.
    bool drawsInMemory = c->device != nullptr && prGpuDeviceHasNativeTarget(c->device, PrGpuNativeTargetKind_Pixels);
    c->rasterizer = drawsInMemory ? c->renderer : desc->rasterizer;
    c->rasterizerDevice = c->rasterizer != nullptr ? prDrawRendererDevice(c->rasterizer) : nullptr;
    c->rasterizerTextures = drawsInMemory ? c->textures : desc->rasterizerTextures;
    c->inMemory = c->rasterizer != nullptr && (drawsInMemory || c->settings.willReadFrequently);
    c->recorder = prDrawRecorderCreate();
    c->serial = 1;
    beginPending(c);
    c->textSourceFn = desc->textSource;
    c->textSourceContext = desc->textSourceContext;
    PrCssFont* font = nullptr;
    prCssFontCreate(kDefaultFont, nullptr, &font);
    PR_ASSERT(font != nullptr);
    c->defaultFont = canvasFontCreate(font);
    canvasTextInit(&c->text);
    stateInit(&c->state, c->defaultFont);
    canvasPathInit(&c->path);
    allocateBitmap(c, desc->extent);
    c->changedFn = desc->changed;
    c->changedContext = desc->changedContext;
    return c;
}

void prCanvasDestroy(PrCanvas* PR_NULLABLE canvas) {
    if (canvas == nullptr)
        return;
    freeBitmap(canvas);
    PR_ASSERT(canvas->images.count == 0);
    canvas->images.reset();
    canvas->imageIndex.reset();
    canvas->segments.reset();
    prDrawRecorderDestroy(canvas->recorder);
    prTextureSourceRelease(canvas->snapshot);
    prDrawFrameDestroy(canvas->frame);
    prDrawPictureRelease(canvas->drawing);
    stateReset(&canvas->state);
    for (uint32_t i = 0; i < canvas->saved.count; ++i)
        stateReset(&canvas->saved.data[i]);
    canvas->saved.reset();
    canvas->openClips.reset();
    canvas->dashes.reset();
    canvasPathReset(&canvas->path);
    canvasTextReset(&canvas->text);
    canvasFontRelease(canvas->defaultFont);
    prMemoryFree(canvas);
}

PrUVec2 prCanvasExtent(const PrCanvas* canvas) {
    return canvas->extent;
}

void prCanvasSetExtent(PrCanvas* canvas, PrUVec2 extent) {
    prCanvasReset(canvas);
    if (extent.x != canvas->extent.x || extent.y != canvas->extent.y)
        allocateBitmap(canvas, extent);
}

uint64_t prCanvasVersion(const PrCanvas* canvas) {
    return canvas->version;
}

const PrTextureSource* PR_NULLABLE prCanvasSnapshot(PrCanvas* canvas) {
    canvas->notified = false;
    if (!readPixels(canvas))
        return nullptr;
    if (canvas->snapshot == nullptr) {
        PrTextureAlpha alpha = canvas->settings.alpha ? PrTextureAlpha_Premultiplied : PrTextureAlpha_None;
        PrPixelView pixels{canvas->pixels, strideOf(canvas), canvas->extent};
        canvas->snapshot = snapshotOf(pixels, canvas->format, alpha);
    }
    prTextureSourceRetain(canvas->snapshot);
    return canvas->snapshot;
}

PrCanvasPresentation prCanvasPresent(PrCanvas* canvas) {
    canvas->notified = false;
    // The images that wait to arrive draw at a later presentation, which the owner makes when told.
    if (!present(canvas))
        notify(canvas);
    if (canvas->bitmap != nullptr)
        prTextureRetain(canvas->bitmap);
    return PrCanvasPresentation{.texture = canvas->bitmap, .revision = canvas->version};
}

bool prCanvasIsOriginClean(const PrCanvas* canvas) {
    return canvas->originClean;
}

PrCanvasSettings prCanvasGetContextAttributes(const PrCanvas* canvas) {
    return canvas->settings;
}

void prCanvasSave(PrCanvas* canvas) {
    CanvasState copy;
    stateCopy(&copy, canvas->state);
    canvas->saved.push(copy);
}

void prCanvasRestore(PrCanvas* canvas) {
    if (canvas->saved.count == 0)
        return;
    stateReset(&canvas->state);
    canvas->state = canvas->saved.last();
    canvas->saved.pop();
}

void prCanvasReset(PrCanvas* canvas) {
    clearBitmap(canvas);
    canvasPathClear(&canvas->path);
    for (uint32_t i = 0; i < canvas->saved.count; ++i)
        stateReset(&canvas->saved.data[i]);
    canvas->saved.clear();
    stateReset(&canvas->state);
    stateInit(&canvas->state, canvas->defaultFont);
}

bool prCanvasIsContextLost(const PrCanvas* canvas) {
    (void)canvas;
    return false;
}

void prCanvasScale(PrCanvas* canvas, double x, double y) {
    prCanvasTransform(canvas, PrDAffine2{.a = x, .d = y});
}

void prCanvasRotate(PrCanvas* canvas, double angle) {
    if (!canvasIsFinite(angle))
        return;
    double cosine = prF64Cos(angle);
    double sine = prF64Sin(angle);
    prCanvasTransform(canvas, PrDAffine2{.a = cosine, .b = sine, .c = -sine, .d = cosine});
}

void prCanvasTranslate(PrCanvas* canvas, double x, double y) {
    prCanvasTransform(canvas, PrDAffine2{.a = 1, .d = 1, .e = x, .f = y});
}

void prCanvasTransform(PrCanvas* canvas, PrDAffine2 transform) {
    if (affineIsFinite(transform))
        canvas->state.transform = prDAffine2Concat(transform, canvas->state.transform);
}

void prCanvasSetTransform(PrCanvas* canvas, PrDAffine2 transform) {
    if (affineIsFinite(transform))
        canvas->state.transform = transform;
}

void prCanvasResetTransform(PrCanvas* canvas) {
    canvas->state.transform = prDAffine2Identity();
}

PrDAffine2 prCanvasGetTransform(const PrCanvas* canvas) {
    return canvas->state.transform;
}

double prCanvasGlobalAlpha(const PrCanvas* canvas) {
    return canvas->state.globalAlpha;
}

void prCanvasSetGlobalAlpha(PrCanvas* canvas, double value) {
    if (value >= 0 && value <= 1)
        canvas->state.globalAlpha = value;
}

PrStringView prCanvasGlobalCompositeOperation(const PrCanvas* canvas) {
    return kOperations[canvas->state.operation].name;
}

void prCanvasSetGlobalCompositeOperation(PrCanvas* canvas, PrStringView value) {
    for (uint32_t i = 0; i < countOf(kOperations); ++i) {
        if (value == kOperations[i].name) {
            canvas->state.operation = i;
            return;
        }
    }
}

bool prCanvasImageSmoothingEnabled(const PrCanvas* canvas) {
    return canvas->state.smoothing;
}

void prCanvasSetImageSmoothingEnabled(PrCanvas* canvas, bool value) {
    canvas->state.smoothing = value;
}

PrCanvasImageSmoothingQuality prCanvasImageSmoothingQuality(const PrCanvas* canvas) {
    return canvas->state.smoothingQuality;
}

void prCanvasSetImageSmoothingQuality(PrCanvas* canvas, PrCanvasImageSmoothingQuality value) {
    canvas->state.smoothingQuality = value;
}

PrCanvasStyle prCanvasStyle(const PrCanvas* canvas, PrCanvasStyleRole role) {
    const CanvasStyleValue& style = canvas->state.styles[role];
    PrCanvasStyle out{.kind = style.kind};
    if (style.kind == PrCanvasStyleKind_Color)
        out.color = prRawStringView(&style.text);
    else if (style.kind == PrCanvasStyleKind_Gradient)
        out.gradient = static_cast<PrCanvasGradient*>(style.gradient);
    else
        out.pattern = static_cast<PrCanvasPattern*>(style.pattern);
    return out;
}

void prCanvasSetStyleColor(PrCanvas* canvas, PrCanvasStyleRole role, PrStringView color) {
    PrColor parsed{};
    PrRawString text = prRawStringNull();
    if (!parseColor(color, canvas->element, &parsed, &text))
        return;
    CanvasStyleValue* style = &canvas->state.styles[role];
    styleReset(style);
    *style = CanvasStyleValue{.kind = PrCanvasStyleKind_Color, .color = parsed, .text = text};
}

void prCanvasSetStyleGradient(PrCanvas* canvas, PrCanvasStyleRole role, PrCanvasGradient* gradient) {
    ++gradient->references;
    CanvasStyleValue* style = &canvas->state.styles[role];
    styleReset(style);
    *style = CanvasStyleValue{.kind = PrCanvasStyleKind_Gradient, .gradient = gradient};
}

void prCanvasSetStylePattern(PrCanvas* canvas, PrCanvasStyleRole role, PrCanvasPattern* pattern) {
    ++pattern->references;
    CanvasStyleValue* style = &canvas->state.styles[role];
    styleReset(style);
    *style = CanvasStyleValue{.kind = PrCanvasStyleKind_Pattern, .pattern = pattern};
    if (!pattern->originClean)
        canvas->originClean = false;
}

PrDVec2 prCanvasShadowOffset(const PrCanvas* canvas) {
    return canvas->state.shadowOffset;
}

void prCanvasSetShadowOffset(PrCanvas* canvas, PrDVec2 value) {
    if (canvasIsFinite(value.x))
        canvas->state.shadowOffset.x = value.x;
    if (canvasIsFinite(value.y))
        canvas->state.shadowOffset.y = value.y;
}

double prCanvasShadowBlur(const PrCanvas* canvas) {
    return canvas->state.shadowBlur;
}

void prCanvasSetShadowBlur(PrCanvas* canvas, double value) {
    if (canvasIsFinite(value) && value >= 0)
        canvas->state.shadowBlur = value;
}

PrStringView prCanvasShadowColor(const PrCanvas* canvas) {
    return prRawStringView(&canvas->state.shadowText);
}

void prCanvasSetShadowColor(PrCanvas* canvas, PrStringView value) {
    PrColor parsed{};
    PrRawString text = prRawStringNull();
    if (!parseColor(value, canvas->element, &parsed, &text))
        return;
    prRawStringReset(&canvas->state.shadowText);
    canvas->state.shadowText = text;
    canvas->state.shadowColor = parsed;
}

PrStringView prCanvasFilter(const PrCanvas* canvas) {
    return prRawStringView(&canvas->state.filterText);
}

void prCanvasSetFilter(PrCanvas* canvas, PrStringView value) {
    RawArray<PrLayoutFilter>& filters = canvas->state.filters;
    if (value == kNone) {
        filters.clear();
        prRawStringReplace(&canvas->state.filterText, value);
        return;
    }
    uint32_t count = 0;
    if (prCssParseFilterList(value, canvas->element, nullptr, 0, &count) != PrStatus_Ok)
        return;
    filters.resize(count);
    prCssParseFilterList(value, canvas->element, filters.data, count, &count);
    prRawStringReplace(&canvas->state.filterText, value);
}

void prCanvasClearRect(PrCanvas* canvas, double x, double y, double w, double h) {
    if (!canvasIsFinite(x, y, w, h) || w == 0 || h == 0 || canvas->bitmap == nullptr)
        return;
    double left = prF64Min(x, x + w);
    double top = prF64Min(y, y + h);
    double right = prF64Max(x, x + w);
    double bottom = prF64Max(y, y + h);
    // A clear of the whole bitmap leaves nothing of what was drawn before it.
    if (canvas->state.clips.count == 0 && coversBitmap(canvas, canvas->state.transform, left, top, right, bottom))
        replaceAll(canvas);
    syncClips(canvas);
    PrDrawTransform transform{.affine = canvas->state.transform};
    PrDrawGeometry rect = prDrawGeometryRect(PrRect{float(left), float(top), float(right), float(bottom)});
    prDrawPushTransform(canvas->recorder, transform);
    prDrawShape(canvas->recorder, rect, PrDrawPaint{.color = PrColor{0, 0, 0, 1}, .composite = PrDrawComposite_Clear});
    prDrawPop(canvas->recorder);
    canvas->recorded = true;
    ++canvas->pendingOperations;
    touched(canvas);
}

void prCanvasFillRect(PrCanvas* canvas, double x, double y, double w, double h) {
    if (!canvasIsFinite(x, y, w, h) || w == 0 || h == 0)
        return;
    double left = prF64Min(x, x + w);
    double top = prF64Min(y, y + h);
    double right = prF64Max(x, x + w);
    double bottom = prF64Max(y, y + h);
    PrDrawGeometry rect = prDrawGeometryRect(PrRect{float(left), float(top), float(right), float(bottom)});
    bool covers = coversBitmap(canvas, canvas->state.transform, left, top, right, bottom);
    drawStyled(canvas, PrCanvasStyleRole_Fill, nullptr, canvas->state.transform, prDAffine2Identity(), covers,
        [&](PrDrawPaint paint) { prDrawShape(canvas->recorder, rect, paint); });
}

void prCanvasStrokeRect(PrCanvas* canvas, double x, double y, double w, double h) {
    if (!canvasIsFinite(x, y, w, h) || (w == 0 && h == 0))
        return;
    // A rectangle with one side of zero length is a line, which a stroke caps at both ends instead of joining.
    PrPath* path = prPathCreate();
    prPathMoveTo(path, PrVec2{float(x), float(y)});
    if (w == 0 || h == 0) {
        prPathLineTo(path, PrVec2{float(x + w), float(y + h)});
    } else {
        prPathLineTo(path, PrVec2{float(x + w), float(y)});
        prPathLineTo(path, PrVec2{float(x + w), float(y + h)});
        prPathLineTo(path, PrVec2{float(x), float(y + h)});
        prPathClose(path);
    }
    strokePath(canvas, path, canvas->state.transform);
    prPathDestroy(path);
}

void prCanvasBeginPath(PrCanvas* canvas) {
    canvasPathClear(&canvas->path);
}

void prCanvasFill(PrCanvas* canvas, const PrCanvasPath2D* PR_NULLABLE path, PrPathFillRule rule) {
    // The current default path is in the bitmap's space already, and the brush is in the current transform's space.
    const PrPath* shape = path != nullptr ? path->path : canvas->path.path;
    PrDAffine2 shapeTransform = path != nullptr ? canvas->state.transform : prDAffine2Identity();
    PrDAffine2 brushTransform = path != nullptr ? prDAffine2Identity() : canvas->state.transform;
    PrDrawGeometry geometry = prDrawGeometryPath(shape, rule);
    drawStyled(canvas, PrCanvasStyleRole_Fill, nullptr, shapeTransform, brushTransform, false,
        [&](PrDrawPaint paint) { prDrawShape(canvas->recorder, geometry, paint); });
}

void prCanvasStroke(PrCanvas* canvas, const PrCanvasPath2D* PR_NULLABLE path) {
    PrPath* shape = userPath(canvas, path);
    if (shape == nullptr)
        return;
    strokePath(canvas, shape, canvas->state.transform);
    prPathDestroy(shape);
}

void prCanvasClip(PrCanvas* canvas, const PrCanvasPath2D* PR_NULLABLE path, PrPathFillRule rule) {
    PrPath* area = path != nullptr ? mappedPath(path->path, canvas->state.transform) : prPathClone(canvas->path.path);
    canvas->state.clips.push(CanvasClip{area, ++canvas->nextClipId, rule});
}

bool prCanvasIsPointInPath(const PrCanvas* canvas, const PrCanvasPath2D* PR_NULLABLE path, double x, double y,
        PrPathFillRule rule) {
    if (!canvasIsFinite(x, y))
        return false;
    PrVec2 point{float(x), float(y)};
    if (path == nullptr)
        return canvasPathContains(canvas->path.path, point, rule);
    PrPath* mapped = mappedPath(path->path, canvas->state.transform);
    bool inside = canvasPathContains(mapped, point, rule);
    prPathDestroy(mapped);
    return inside;
}

bool prCanvasIsPointInStroke(const PrCanvas* canvas, const PrCanvasPath2D* PR_NULLABLE path, double x, double y) {
    PrDAffine2 inverse{};
    if (!canvasIsFinite(x, y) || !prDAffine2Invert(canvas->state.transform, &inverse))
        return false;
    PrPath* shape = userPath(canvas, path);
    if (shape == nullptr)
        return false;
    PrDVec2 point = canvasMapPoint(inverse, x, y);
    PrDrawStroke stroke = strokeOf(const_cast<PrCanvas*>(canvas));
    bool inside = canvasPathStrokeContains(shape, &stroke.shape, PrVec2{float(point.x), float(point.y)});
    prPathDestroy(shape);
    return inside;
}

void prCanvasDrawFocusRing(PrCanvas* canvas, const PrCanvasPath2D* PR_NULLABLE path) {
    PrPath* shape = userPath(canvas, path);
    if (shape == nullptr)
        return;
    // The ring is a dark outline two of the bitmap's pixels wide, with no shadow, global alpha or operator. The path is
    // mapped to the bitmap and stroked there, so the transform does not scale the ring.
    if (canvas->bitmap != nullptr) {
        PrDrawStroke stroke = prDrawStrokeDefault();
        stroke.shape.width = 2;
        PrDrawPaint paint{.color = PrColor{0.0625f, 0.0625f, 0.0625f, 1}, .stroke = &stroke};
        PrPath* mapped = prPathCreate();
        prPathAddPath(mapped, shape, prAffine2FromDAffine2(canvas->state.transform));
        syncClips(canvas);
        PrDrawGeometry geometry = prDrawGeometryPath(mapped, PrPathFillRule_NonZero);
        prDrawShape(canvas->recorder, geometry, paint);
        prPathDestroy(mapped);
        canvas->recorded = true;
        ++canvas->pendingOperations;
        touched(canvas);
    }
    prPathDestroy(shape);
}

void prCanvasFillText(PrCanvas* canvas, PrStringView text, double x, double y, const double* PR_NULLABLE maxWidth) {
    drawText(canvas, text, x, y, maxWidth, PrCanvasStyleRole_Fill);
}

void prCanvasStrokeText(PrCanvas* canvas, PrStringView text, double x, double y, const double* PR_NULLABLE maxWidth) {
    drawText(canvas, text, x, y, maxWidth, PrCanvasStyleRole_Stroke);
}

PrCanvasTextMetrics prCanvasMeasureText(PrCanvas* canvas, PrStringView text) {
    if (!setText(canvas, text))
        return PrCanvasTextMetrics{};
    const CanvasText& t = canvas->text;
    bool inked = !prRectIsEmpty(t.ink);
    return PrCanvasTextMetrics{
        .width = t.width,
        .actualBoundingBoxLeft = inked ? -double(t.ink.left) : 0,
        .actualBoundingBoxRight = inked ? double(t.ink.right) : 0,
        .fontBoundingBoxAscent = -t.ascent,
        .fontBoundingBoxDescent = t.descent,
        .actualBoundingBoxAscent = inked ? -double(t.ink.top) : 0,
        .actualBoundingBoxDescent = inked ? double(t.ink.bottom) : 0,
        .emHeightAscent = -t.emTop,
        .emHeightDescent = t.emBottom,
        .hangingBaseline = -t.hanging,
        .alphabeticBaseline = -t.alphabetic,
        .ideographicBaseline = -t.ideographic,
    };
}

void prCanvasDrawImage(PrCanvas* canvas, const PrCanvasImageSource* source,
        double sx, double sy, double sw, double sh, double dx, double dy, double dw, double dh) {
    if (!canvasIsFinite(sx, sy, sw, sh, dx, dy, dw, dh) || sw == 0 || sh == 0 || dw == 0 || dh == 0)
        return;
    if (!source->originClean)
        canvas->originClean = false;
    // A negative extent counts from the far edge; the image is not flipped.
    if (sw < 0) {
        sx += sw;
        sw = -sw;
    }
    if (sh < 0) {
        sy += sh;
        sh = -sh;
    }
    if (dw < 0) {
        dx += dw;
        dw = -dw;
    }
    if (dh < 0) {
        dy += dh;
        dh = -dh;
    }
    // The source rectangle is clipped to the image, and the destination with it in proportion.
    double scaleX = dw / sw;
    double scaleY = dh / sh;
    double left = prF64Max(sx, 0);
    double top = prF64Max(sy, 0);
    double right = prF64Min(sx + sw, double(source->extent.x));
    double bottom = prF64Min(sy + sh, double(source->extent.y));
    if (right <= left || bottom <= top)
        return;
    double destLeft = dx + (left - sx) * scaleX;
    double destTop = dy + (top - sy) * scaleY;
    double destRight = dx + (right - sx) * scaleX;
    double destBottom = dy + (bottom - sy) * scaleY;
    // The source's CSS pixels map onto the pixels of its image as the image's orientation displays them.
    if (canvas->textures == nullptr || !beginDraw(canvas, false))
        return;
    CanvasImage* image = imageOf(canvas, source->image);
    const PrTextureDesc& desc = *prTextureSourceDesc(source->image);
    PrUVec2 pixels = prTextureDescDisplayedExtent(&desc);
    float texelsX = float(pixels.x) / source->extent.x;
    float texelsY = float(pixels.y) / source->extent.y;
    PrRect texels{float(left) * texelsX, float(top) * texelsY, float(right) * texelsX, float(bottom) * texelsY};
    PrRect destination{float(destLeft), float(destTop), float(destRight), float(destBottom)};
    PrDrawSampling sampling = PrDrawSampling(samplingOf(canvas->state) | PrDrawSamplingFlag_Gutter);
    PrDrawBrush brush = prDrawBrushImage(prDrawSourceTexture(image->texture, texels, desc.orientation), destination, sampling);
    prDrawBrushImageUpright(&brush, desc.orientation, PrRect{0, 0, float(desc.extent.x), float(desc.extent.y)});
    brush.opacity = float(canvas->state.globalAlpha);
    PrDrawGeometry rect = prDrawGeometryRect(destination);
    drawPainted(canvas, PrDrawPaint{.brush = &brush}, canvas->state.transform,
        [&](PrDrawPaint painted) { prDrawShape(canvas->recorder, rect, painted); });
}

void prCanvasGetImageData(PrCanvas* canvas, PrIVec2 origin, const PrCanvasImageData* data, void* out) {
    uint32_t pixelSize = prCanvasPixelFormatSize(data->format);
    prMemZero(out, size_t(data->extent.x) * data->extent.y * pixelSize);
    if (!readPixels(canvas))
        return;
    bool exact = holdsBytes(canvas) && data->format == PrCanvasPixelFormat_RgbaUnorm8 &&
        data->colorSpace == PrColorSpace_Srgb;
    for (uint32_t y = 0; y < data->extent.y; ++y) {
        int64_t row = int64_t(origin.y) + y;
        if (row < 0 || row >= int64_t(canvas->extent.y))
            continue;
        for (uint32_t x = 0; x < data->extent.x; ++x) {
            int64_t column = int64_t(origin.x) + x;
            if (column < 0 || column >= int64_t(canvas->extent.x))
                continue;
            size_t from = size_t(row) * canvas->extent.x + size_t(column);
            size_t to = size_t(y) * data->extent.x + x;
            if (exact) {
                // Bytes are unpremultiplied by rounding each channel to the nearest whole number.
                const uint8_t* q = canvas->pixels + from * 4;
                uint8_t* p = static_cast<uint8_t*>(out) + to * 4;
                uint32_t a = q[3];
                for (uint32_t i = 0; i < 3; ++i) {
                    uint32_t straight = a == 0 ? 0 : (q[i] * 255u + a / 2) / a;
                    p[i] = uint8_t(straight > 255 ? 255 : straight);
                }
                p[3] = uint8_t(a);
                continue;
            }
            PrColor color = convertColor(readPixel(canvas->pixels, canvas->format, from), PrColorSpace_Srgb,
                data->colorSpace);
            writeData(out, data->format, to, color);
        }
    }
}

void prCanvasPutImageData(PrCanvas* canvas, const PrCanvasImageData* data,
        const void* pixels, PrIVec2 origin, int32_t dirtyX, int32_t dirtyY, int32_t dirtyWidth, int32_t dirtyHeight) {
    // The dirty rectangle is clipped to the data, and then to the bitmap where the data's origin puts it.
    int64_t x0 = dirtyX;
    int64_t y0 = dirtyY;
    int64_t x1 = int64_t(dirtyX) + dirtyWidth;
    int64_t y1 = int64_t(dirtyY) + dirtyHeight;
    if (x1 < x0) {
        int64_t swap = x0;
        x0 = x1;
        x1 = swap;
    }
    if (y1 < y0) {
        int64_t swap = y0;
        y0 = y1;
        y1 = swap;
    }
    auto atLeast = [](int64_t value, int64_t low) { return value > low ? value : low; };
    auto atMost = [](int64_t value, int64_t high) { return value < high ? value : high; };
    x0 = atLeast(atLeast(x0, 0), -int64_t(origin.x));
    y0 = atLeast(atLeast(y0, 0), -int64_t(origin.y));
    x1 = atMost(atMost(x1, int64_t(data->extent.x)), int64_t(canvas->extent.x) - origin.x);
    y1 = atMost(atMost(y1, int64_t(data->extent.y)), int64_t(canvas->extent.y) - origin.y);
    if (canvas->bitmap == nullptr || x1 <= x0 || y1 <= y0)
        return;
    // Data over the whole bitmap leaves nothing of what was drawn before it.
    PrIVec2 at{int32_t(origin.x + x0), int32_t(origin.y + y0)};
    PrUVec2 extent{uint32_t(x1 - x0), uint32_t(y1 - y0)};
    if (at.x == 0 && at.y == 0 && extent.x == canvas->extent.x && extent.y == canvas->extent.y)
        replaceAll(canvas);
    // The pixels replace the bitmap's, premultiplied and encoded as it holds them, unclipped and uncomposited.
    CanvasImage* image = imageCreate(canvas);
    image->extent = extent;
    image->texels =
        static_cast<uint8_t*>(prMemoryAlloc(size_t(extent.x) * extent.y * prPixelFormatSize(canvas->format)));
    bool exact = holdsBytes(canvas) && data->format == PrCanvasPixelFormat_RgbaUnorm8 &&
        data->colorSpace == PrColorSpace_Srgb;
    for (uint32_t y = 0; y < extent.y; ++y) {
        for (uint32_t x = 0; x < extent.x; ++x) {
            size_t from = size_t(y0 + y) * data->extent.x + size_t(x0 + x);
            size_t to = size_t(y) * extent.x + x;
            if (exact) {
                // Bytes are premultiplied by rounding each channel to the nearest whole number.
                const uint8_t* p = static_cast<const uint8_t*>(pixels) + from * 4;
                uint8_t* q = image->texels + to * 4;
                uint32_t a = canvas->settings.alpha ? p[3] : 255;
                for (uint32_t i = 0; i < 3; ++i)
                    q[i] = uint8_t((p[i] * a + 127) / 255);
                q[3] = uint8_t(a);
                continue;
            }
            PrColor color = convertColor(readData(pixels, data->format, from), data->colorSpace, PrColorSpace_Srgb);
            writePixel(image->texels, canvas->format, canvas->settings.alpha, to, color);
        }
    }
    imageUse(canvas, image);
    PrDrawSource source = prDrawSourceTexture(image->texture, PrRect{0, 0, float(extent.x), float(extent.y)}, 0);
    prDrawPixels(canvas->recorder, source, at);
    canvas->recorded = true;
    ++canvas->pendingOperations;
    changed(canvas);
}

double prCanvasLineWidth(const PrCanvas* canvas) {
    return canvas->state.lineWidth;
}

void prCanvasSetLineWidth(PrCanvas* canvas, double value) {
    if (canvasIsFinite(value) && value > 0)
        canvas->state.lineWidth = value;
}

double prCanvasMiterLimit(const PrCanvas* canvas) {
    return canvas->state.miterLimit;
}

void prCanvasSetMiterLimit(PrCanvas* canvas, double value) {
    if (canvasIsFinite(value) && value > 0)
        canvas->state.miterLimit = value;
}

PrCanvasLineCap prCanvasLineCap(const PrCanvas* canvas) {
    return canvas->state.lineCap;
}

void prCanvasSetLineCap(PrCanvas* canvas, PrCanvasLineCap value) {
    canvas->state.lineCap = value;
}

PrCanvasLineJoin prCanvasLineJoin(const PrCanvas* canvas) {
    return canvas->state.lineJoin;
}

void prCanvasSetLineJoin(PrCanvas* canvas, PrCanvasLineJoin value) {
    canvas->state.lineJoin = value;
}

void prCanvasSetLineDash(PrCanvas* canvas, const double* PR_NULLABLE segments, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        if (!canvasIsFinite(segments[i]) || segments[i] < 0)
            return;
    }
    RawArray<double>& dashes = canvas->state.dashes;
    dashes.clear();
    if (count == 0)
        return;
    dashes.append(segments, count);
    if (count % 2 == 1)
        dashes.append(segments, count);
}

uint32_t prCanvasLineDashCount(const PrCanvas* canvas) {
    return canvas->state.dashes.count;
}

const double* PR_NULLABLE prCanvasGetLineDash(const PrCanvas* canvas) {
    return canvas->state.dashes.data;
}

double prCanvasLineDashOffset(const PrCanvas* canvas) {
    return canvas->state.dashOffset;
}

void prCanvasSetLineDashOffset(PrCanvas* canvas, double value) {
    if (canvasIsFinite(value))
        canvas->state.dashOffset = value;
}

PrStringView prCanvasLang(const PrCanvas* canvas) {
    return prRawStringView(&canvas->state.lang);
}

void prCanvasSetLang(PrCanvas* canvas, PrStringView value) {
    prRawStringReplace(&canvas->state.lang, value);
}

PrStringView prCanvasFont(const PrCanvas* canvas) {
    return prCssFontSerialization(canvas->state.font->css);
}

void prCanvasSetFont(PrCanvas* canvas, PrStringView value) {
    PrCssFont* font = nullptr;
    if (prCssFontCreate(value, canvas->element, &font) != PrStatus_Ok)
        return;
    canvasFontRelease(canvas->state.font);
    canvas->state.font = canvasFontCreate(font);
}

PrCanvasTextAlign prCanvasTextAlign(const PrCanvas* canvas) {
    return canvas->state.textAlign;
}

void prCanvasSetTextAlign(PrCanvas* canvas, PrCanvasTextAlign value) {
    canvas->state.textAlign = value;
}

PrCanvasTextBaseline prCanvasTextBaseline(const PrCanvas* canvas) {
    return canvas->state.textBaseline;
}

void prCanvasSetTextBaseline(PrCanvas* canvas, PrCanvasTextBaseline value) {
    canvas->state.textBaseline = value;
}

PrCanvasDirection prCanvasDirection(const PrCanvas* canvas) {
    return canvas->state.direction;
}

void prCanvasSetDirection(PrCanvas* canvas, PrCanvasDirection value) {
    canvas->state.direction = value;
}

PrStringView prCanvasLetterSpacing(const PrCanvas* canvas) {
    return prRawStringView(&canvas->state.letterSpacing.text);
}

void prCanvasSetLetterSpacing(PrCanvas* canvas, PrStringView value) {
    CanvasSpacing spacing{};
    if (!parseSpacing(value, &spacing))
        return;
    prRawStringReset(&canvas->state.letterSpacing.text);
    canvas->state.letterSpacing = spacing;
}

PrStringView prCanvasWordSpacing(const PrCanvas* canvas) {
    return prRawStringView(&canvas->state.wordSpacing.text);
}

void prCanvasSetWordSpacing(PrCanvas* canvas, PrStringView value) {
    CanvasSpacing spacing{};
    if (!parseSpacing(value, &spacing))
        return;
    prRawStringReset(&canvas->state.wordSpacing.text);
    canvas->state.wordSpacing = spacing;
}

PrCanvasFontKerning prCanvasFontKerning(const PrCanvas* canvas) {
    return canvas->state.fontKerning;
}

void prCanvasSetFontKerning(PrCanvas* canvas, PrCanvasFontKerning value) {
    canvas->state.fontKerning = value;
}

PrCanvasFontStretch prCanvasFontStretch(const PrCanvas* canvas) {
    return canvas->state.fontStretch;
}

void prCanvasSetFontStretch(PrCanvas* canvas, PrCanvasFontStretch value) {
    canvas->state.fontStretch = value;
}

PrCanvasFontVariantCaps prCanvasFontVariantCaps(const PrCanvas* canvas) {
    return canvas->state.fontVariantCaps;
}

void prCanvasSetFontVariantCaps(PrCanvas* canvas, PrCanvasFontVariantCaps value) {
    canvas->state.fontVariantCaps = value;
}

PrCanvasTextRendering prCanvasTextRendering(const PrCanvas* canvas) {
    return canvas->state.textRendering;
}

void prCanvasSetTextRendering(PrCanvas* canvas, PrCanvasTextRendering value) {
    canvas->state.textRendering = value;
}

void prCanvasClosePath(PrCanvas* canvas) {
    canvasPathClose(&canvas->path);
}

void prCanvasMoveTo(PrCanvas* canvas, double x, double y) {
    canvasPathMoveTo(&canvas->path, canvas->state.transform, x, y);
}

void prCanvasLineTo(PrCanvas* canvas, double x, double y) {
    canvasPathLineTo(&canvas->path, canvas->state.transform, x, y);
}

void prCanvasQuadraticCurveTo(PrCanvas* canvas, double cpx, double cpy, double x, double y) {
    canvasPathQuadraticCurveTo(&canvas->path, canvas->state.transform, cpx, cpy, x, y);
}

void prCanvasBezierCurveTo(PrCanvas* canvas, double cp1x, double cp1y, double cp2x, double cp2y, double x, double y) {
    canvasPathBezierCurveTo(&canvas->path, canvas->state.transform, cp1x, cp1y, cp2x, cp2y, x, y);
}

PrStatus prCanvasArcTo(PrCanvas* canvas, double x1, double y1, double x2, double y2, double radius) {
    return canvasPathArcTo(&canvas->path, canvas->state.transform, x1, y1, x2, y2, radius);
}

void prCanvasRect(PrCanvas* canvas, double x, double y, double w, double h) {
    canvasPathRect(&canvas->path, canvas->state.transform, x, y, w, h);
}

PrStatus prCanvasRoundRect(PrCanvas* canvas, double x, double y, double w,
        double h, const PrDVec2* PR_NULLABLE radii, uint32_t radiusCount) {
    return canvasPathRoundRect(&canvas->path, canvas->state.transform, x, y, w, h, radii, radiusCount);
}

PrStatus prCanvasArc(PrCanvas* canvas, double x, double y, double radius,
        double startAngle, double endAngle, bool counterclockwise) {
    return canvasPathEllipse(&canvas->path, canvas->state.transform, x, y, radius, radius, 0, startAngle, endAngle,
        counterclockwise);
}

PrStatus prCanvasEllipse(PrCanvas* canvas, double x, double y, double radiusX,
        double radiusY, double rotation, double startAngle, double endAngle, bool counterclockwise) {
    return canvasPathEllipse(&canvas->path, canvas->state.transform, x, y, radiusX, radiusY, rotation, startAngle,
        endAngle, counterclockwise);
}
