// The glyph decoder of bitmap strikes.

#include "pr/draw_glyph_bitmap.h"

#include "pr/alloc.h"
#include "pr/draw_glyph_backend.h"
#include "pr/draw_picture.h"
#include "pr/image_texture_source.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"

namespace pr_impl {

namespace {

// The number of images whose sources the decoder keeps. Beyond it, the decoder drops the least recently used, and a
// picture that draws its image holds its texture.
constexpr uint32_t kOpenedImages = 64;

// A glyph's image from a strike, opened as a source, which the font, the glyph and the strike name.
struct OpenedImage {
    uint64_t font;
    uint16_t glyph;
    float strike;
    const PrTextureSource* PR_NULLABLE source;  // null for an image that did not open
    uint64_t used;
};

struct BitmapDecoder : PrDrawGlyphDecoder {
    PrMutex mutex;                          // held while it finds a source, which reads and writes what follows
    const PrImageCodecSet* codec;
    PrTextureCache* textures;
    RawArray<OpenedImage> images;
    uint64_t clock;
};

// Returns the source of the glyph's image, or null if it does not open, opening it once.
const PrTextureSource* PR_NULLABLE sourceOf(BitmapDecoder& d, const PrFont* font, uint16_t glyph,
        const PrFontGlyphImage& image) {
    uint64_t id = prFontId(font);
    ++d.clock;
    uint32_t oldest = 0;
    for (uint32_t i = 0; i < d.images.count; ++i) {
        OpenedImage& opened = d.images.data[i];
        if (opened.font == id && opened.glyph == glyph && opened.strike == image.pixelsPerEm) {
            opened.used = d.clock;
            return opened.source;
        }
        oldest = opened.used < d.images.data[oldest].used ? i : oldest;
    }
    const PrTextureSource* source = nullptr;
    prImageTextureSourceOpenBytes(image.bytes, d.codec, nullptr, PrImageTextureColor_Srgb, &source);
    OpenedImage opened{id, glyph, image.pixelsPerEm, source, d.clock};
    if (d.images.count < kOpenedImages) {
        d.images.push(opened);
    } else {
        prTextureSourceRelease(d.images.data[oldest].source);
        d.images.data[oldest] = opened;
    }
    return source;
}

bool decode(PrDrawGlyphDecoder* decoder, const PrFont* font, uint16_t glyph, float pixelsPerEm,
        const PrFontPalette* PR_NULLABLE, PrColor, PrDrawRecorder* recorder) {
    BitmapDecoder& d = *static_cast<BitmapDecoder*>(decoder);
    PrFontGlyphImage image{};
    if (!prFontGlyphImage(font, glyph, pixelsPerEm, &image))
        return false;
    prMutexLock(&d.mutex);
    const PrTextureSource* source = sourceOf(d, font, glyph, image);
    if (source != nullptr)
        prTextureSourceRetain(source);
    prMutexUnlock(&d.mutex);
    if (source == nullptr)
        return false;
    // A glyph is drawn at many sizes, so its texture has every mip level.
    PrTextureCacheAsk ask = prTextureCacheAskEncoded(PrTextureCacheFlag_Levels);
    ask.priority = PrTextureCachePriority_High;
    const PrTexture* texture = nullptr;
    bool realized = prTextureCacheRealize(d.textures, source, ask, &texture) != PrTextureCacheState_Failed;
    if (!realized || texture == nullptr) {
        prTextureSourceRelease(source);
        return false;
    }
    const PrTextureDesc& desc = *prTextureSourceDesc(source);
    PrUVec2 extent = prTextureDescDisplayedExtent(&desc);
    PrDrawSource drawn = prDrawSourceTexture(texture, PrRect{0, 0, float(extent.x), float(extent.y)}, desc.orientation);
    PrDrawBrush brush = prDrawBrushImage(drawn, image.bounds, PrDrawSampling_Mipmap);
    prDrawBrushImageUpright(&brush, desc.orientation, PrRect{0, 0, float(desc.extent.x), float(desc.extent.y)});
    // A mirrored image reflects about the vertical line through the middle of its bounds.
    if (image.mirrored) {
        PrDAffine2 mirror{-1, 0, 0, 1, double(image.bounds.left) + double(image.bounds.right), 0};
        prDrawPushTransform(recorder, PrDrawTransform{.affine = mirror});
    }
    prDrawShape(recorder, prDrawGeometryRect(image.bounds), PrDrawPaint{.brush = &brush});
    if (image.mirrored)
        prDrawPop(recorder);
    // The picture holds the texture now.
    prTextureRelease(texture);
    prTextureSourceRelease(source);
    return true;
}

void destroy(PrDrawGlyphDecoder* decoder) {
    BitmapDecoder* d = static_cast<BitmapDecoder*>(decoder);
    for (const OpenedImage& opened : d->images)
        prTextureSourceRelease(opened.source);
    d->images.reset();
    prMutexReset(&d->mutex);
    prMemoryFree(d);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrDrawGlyphDecoder* prDrawGlyphBitmapCreate(const PrImageCodecSet* codec, PrTextureCache* textures) {
    BitmapDecoder* d = allocZeroed<BitmapDecoder>();
    prMutexInit(&d->mutex);
    d->destroyFn = destroy;
    d->decodeFn = decode;
    d->codec = codec;
    d->textures = textures;
    return d;
}
