// Translating plays: the one walk that translators share, which draws a play through another API or format, such as a
// document's content or a Canvas 2D context.
//
// A translator draws each item as natively as its format allows. An item that the format has a form of draws in that
// form (native). An item that the library breaks into what the format draws draws in pieces (lowered): a border or a
// decoration into fills, a stroke that the format cannot express into its outline, a nine-slice into images, an image
// brush of one tile into a clipped image. Anything else is drawn by a renderer into pixels that the format places as an
// image where they lie (rasterized). The format's capabilities decide, item by item.
//
// The walk keeps what every translator would otherwise repeat: the space of the transforms from the root and its
// snapping, the area that the clips let through, culling, embedded pictures, scopes under a transform that collapses
// the plane, the marks and the area that their content covers. A format receives drawing in paint order through its
// hooks (PrDrawTranslateFormat), each scope that it opens closed in nesting order.
//
// What is rasterized reads only what the walk renders, so drawing that reads what lies beneath it, as a blend mode, an
// operator or a backdrop that the format lacks does, is rasterized with everything beneath it back to the start of the
// layer or the play that it is drawn into. A rasterized scope is one image, in the first mark that the scope holds, so
// a structure still reaches it, and the image carries the text of the glyph runs that it holds.
//
// An image of a texture holds only the texels that can show where it is drawn, and no more of them than the
// rasterizer's density asks for: past twice the raster scale, it holds a mip level of them.

#pragma once

#include "pr/base.h"
#include "pr/color.h"
#include "pr/draw.h"
#include "pr/draw_items.h"
#include "pr/draw_play.h"
#include "pr/draw_renderer.h"
#include "pr/font.h"
#include "pr/geom.h"
#include "pr/gpu.h"
#include "pr/pixels.h"
#include "pr/texture.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Capabilities

// What a format draws beyond what every format draws: fills and centered strokes of paths in a color, glyph runs of
// outlines, images of texels, clips to paths, and layers with an opacity.
enum {
    PrDrawTranslateFlag_Knockout = 1 << 0,         // knockout layers
    PrDrawTranslateFlag_BrushedStrokes = 1 << 1,   // strokes painted with a brush that the format paints

    // Layers masked by a mask in sRGB or by its alpha: the walk draws the mask's brush in a Mask scope (alpha or
    // luminance, inverted or not) at the end of the layer.
    PrDrawTranslateFlag_Masks = 1 << 2,

    // Premultiplied textures of the rasterizer's device, which the format reads itself: their images hold no texels in
    // memory (PrDrawTranslateImage).
    PrDrawTranslateFlag_Textures = 1 << 3,

    PrDrawTranslateFlag_Shadows = 1 << 4,          // box shadows painted in a color (PrDrawTranslateFormat::shadow)
};
typedef uint8_t PrDrawTranslateFlags;

// The capabilities of a format, from which the walk decides how each item draws.
typedef struct PrDrawTranslateCaps {
    uint32_t blendModes;                // for each PrDrawBlendMode that the format blends by, 1 << the mode
    uint32_t composites;                // for each PrDrawComposite that the format composites by, 1 << the operator
    PrDrawTranslateFlags flags;

    // Returns true if the format paints `brush`, in the brush's space, natively. Null for a format without brushes.
    bool (*PR_NULLABLE brush)(const PrDrawBrush* brush);

    // Returns true if the format applies `filter` natively, in the layer's space: to a layer's contents, or to what
    // lies beneath a layer if `backdrop`. Null for a format without filters.
    bool (*PR_NULLABLE filter)(const PrDrawFilter* filter, bool backdrop);
} PrDrawTranslateCaps;

// ---------------------------------------------------------------------------------------------------------------------
// Formats

// How a format paints a fill, a stroke or glyphs.
typedef struct PrDrawTranslatePaint {
    PrColor color;                              // straight alpha, which multiplies the brush
    const PrDrawBrush* PR_NULLABLE brush;       // a brush that the format paints natively, or null
    PrAffine2 brushToUser;                      // the brush's space to the space of the geometry, with a brush
    PrDrawComposite composite;
    PrDrawBlendMode blendMode;
} PrDrawTranslatePaint;

// The texels that an image holds, and the alpha that they are read with. Images with equal keys hold the same texels,
// so a format may keep one copy of them. A key of neither a texture nor a part matches no other. The key is
// padding-free, to compare and hash as bytes.
PR_NO_PADDING_BEGIN
typedef struct PrDrawTranslateImageKey {
    // For texels that the walk rendered for a format that keeps them (PrDrawTranslateFormat::held), the walk's number
    // for what it rendered, which it gives again for the same pixels; zero otherwise.
    uint64_t part;
    PrGpuTexture texture;       // zero for texels that the walk rendered
    PrIRect texels;             // the texels of the texture at its first level, which the image holds
    PrTextureAlpha alpha;
    uint8_t level;              // the mip level of `texels` that the image holds, each level half the one before
    uint8_t _pad[2];
} PrDrawTranslateImageKey;
PR_NO_PADDING_END

// An image that a format draws: texels in memory, of a texture on the rasterizer's device or of what the walk rendered,
// valid only during the hook that receives them. The image of a premultiplied texture holds no texels (a null
// `pixels.data`) with PrDrawTranslateFlag_Textures, where the format reads `key.texels` of `key.texture` itself, and
// nor does an image that the format said it holds (PrDrawTranslateFormat::held).
typedef struct PrDrawTranslateImage {
    PrDrawTranslateImageKey key;
    PrPixelView pixels;         // whose extent is the image's, with or without texels
    PrPixelFormat format;       // Rgba8, Bgra8 or RgbaF16

    // The text of the glyph runs that the walk rasterized into the image, in paint order, runs apart separated by a
    // space, or empty: a format that has text puts it in place of the image's for a reader.
    PrStringView text;
} PrDrawTranslateImage;

// The kinds of scope that a format opens.
enum {
    PrDrawTranslateScopeKind_Clip,
    PrDrawTranslateScopeKind_Layer,
    PrDrawTranslateScopeKind_Mark,
    PrDrawTranslateScopeKind_Mask,     // the last scope of a masked layer: what it holds masks the layer
};
typedef uint8_t PrDrawTranslateScopeKind;

// A scope that a format opens, and closes with the same value.
typedef struct PrDrawTranslateScope {
    PrDrawTranslateScopeKind kind;

    // Layer and Mask: the area of the root's space that the layer's result may cover, never empty. Mark: when it
    // closes, the area of the root's space that its content covers, or empty.
    PrRect bounds;

    union {
        // Everything outside the geometry, placed by `transform` in the root's space, is cut away.
        struct {
            PrDrawGeometry geometry;
            PrAffine2 transform;
        } clip;

        // What the layer holds composites source-over into it. Its filter applies to that, over its backdrop, filtered,
        // if it has one, which reads what lies beneath it back to the nearest backdrop root. Its mask, opacity, blend
        // mode and operator then apply as it composites onto what lies beneath. The filters are those that the format
        // applies (PrDrawTranslateCaps::filter), measured in the layer's space, which `transform` places in the root's.
        struct {
            const PrDrawFilter* PR_NULLABLE filter;
            const PrDrawFilter* PR_NULLABLE backdrop;
            PrAffine2 transform;
            float opacity;
            PrDrawComposite composite;
            PrDrawBlendMode blendMode;
            bool isolated;
            bool knockout;
            bool backdropRoot;  // prDrawLayerIsBackdropRoot
        } layer;

        // What the scope holds is the mask: its alpha, or its luminance, or one minus either if `invert`.
        struct {
            PrDrawMaskMode mode;
            bool invert;
        } mask;

        uint64_t mark;          // the producer's key
    };
} PrDrawTranslateScope;

// What a format draws, which the walk calls in paint order with `context`. Geometry is in its own space, placed in the
// root's space by `transform`. A stroke is centered, maps its brush plainly, has one width along its length and caps
// its dashes as it caps its ends.
typedef struct PrDrawTranslateFormat {
    void* PR_NULLABLE context;
    PrDrawTranslateCaps caps;

    void (*fill)(void* PR_NULLABLE context, const PrDrawGeometry* geometry, PrAffine2 transform,
        const PrDrawTranslatePaint* paint);
    void (*stroke)(void* PR_NULLABLE context, const PrDrawGeometry* geometry, const PrDrawStroke* stroke,
        PrAffine2 transform, const PrDrawTranslatePaint* paint);

    // Draws a run of glyphs that are outlines, filled, or stroked by `stroke`.
    void (*glyphs)(void* PR_NULLABLE context, const PrFontGlyphRun* run, PrAffine2 transform,
        const PrDrawStroke* PR_NULLABLE stroke, const PrDrawTranslatePaint* paint);

    // Draws the texels of `source`, in the image's texels, stretched over `destination` and sampled by `sampling`. The
    // paint has no brush, and its color is white at the image's opacity.
    void (*image)(void* PR_NULLABLE context, const PrDrawTranslateImage* image, PrRect source, PrRect destination,
        PrAffine2 transform, PrDrawSampling sampling, const PrDrawTranslatePaint* paint);

    // Draws a box's shadow: `shape` blurred by a Gaussian of `sigma` and cut to outside `caster` for a drop shadow, or
    // what lies outside `shape` blurred and cut to inside `caster` for an inner shadow. The paint has no brush. Set
    // with PrDrawTranslateFlag_Shadows, and null without it.
    void (*PR_NULLABLE shadow)(void* PR_NULLABLE context, PrDrawShadowKind kind, PrCornerRect shape,
        PrCornerRect caster, float sigma, PrAffine2 transform, const PrDrawTranslatePaint* paint);

    void (*push)(void* PR_NULLABLE context, const PrDrawTranslateScope* scope);
    void (*pop)(void* PR_NULLABLE context, const PrDrawTranslateScope* scope);

    // For a format that keeps what the walk rendered from one draw to the next, as an executor does from frame to
    // frame, or null. Returns true if the format holds the texels of `key`, which the walk rendered for it before: the
    // walk then renders nothing, and draws an image of that key without texels. The walk gives the same key only to the
    // same pixels, and gives it again only while the pictures and the textures that they were rendered from hold still.
    bool (*PR_NULLABLE held)(void* PR_NULLABLE context, const PrDrawTranslateImageKey* key);
} PrDrawTranslateFormat;

// ---------------------------------------------------------------------------------------------------------------------
// Translators

// Walks plays for one format, and keeps its storage from one play to the next. One thread uses a translator at a time.
typedef struct PrDrawTranslator PrDrawTranslator;

// Creates a translator that draws through `format`. It rasterizes with `rasterizer`, a renderer on a device that keeps
// its texels in memory, such as the CPU renderer on a memory device, at `rasterScale` target pixels per unit of the
// root's space, and reads the texels of the textures that plays draw from that device, at no more than twice that
// density. Without a rasterizer, what would rasterize draws nothing, and textures are not read. The rasterizer outlives
// the translator.
PrDrawTranslator* prDrawTranslatorCreate(const PrDrawTranslateFormat* format,
    PrDrawRenderer* PR_NULLABLE rasterizer, float rasterScale);
void prDrawTranslatorDestroy(PrDrawTranslator* PR_NULLABLE translator);

// Draws `play` through the format, placed in the root's space by `transform`, over `area` of the root's space, which is
// what shows. The root's space is the target's: snapped edges round to its units, and a Pixels item's target pixels are
// its units.
void prDrawTranslatorDraw(PrDrawTranslator* translator, const PrDrawPlay* play, PrDAffine2 transform, PrRect area);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
