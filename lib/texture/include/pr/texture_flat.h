// Flat textures: each picture as one 2D texture of one plane, as a consumer that samples a picture through a single 2D
// texture and a fixed-function sampler needs it.
//
// A picture that a 2D texture holds is that texture. One in a layer of an array texture is a view of the layer, which
// shares its texels. One of Y'CbCr (PrTextureView::ycbcr) is its resolve into an RGB texture (prTextureYcbcrResolve), a
// copy of the planes' texels: a texture of a planar format is only sampled, and its planes are written before it is
// first sampled, as a decoder makes a texture for each picture, so the copy stays current while the texture lives.
//
// A consumer may ask for more than the texels as they are (PrTextureFlatAsk): a region of its own, mip levels, or a
// limit of brightness. The flat texture is then a copy, as it is for a picture of straight alpha, which a sampler
// cannot filter: every copy is premultiplied, so a consumer reads every flat texture as premultiplied or opaque. A copy
// is of the texels that the view's change count names (PrTextureView::changes), and is made again for a view of
// another.
//
// A set of flat textures makes each once for a view and an ask, however many consumers take it, and frees it when the
// last returns it, so that a picture that many draws sample is viewed, resolved or copied once.

#pragma once

#include "pr/base.h"
#include "pr/gpu.h"
#include "pr/status.h"
#include "pr/texture.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The flat textures of one GPU device. It is used by one thread at a time.
typedef struct PrTextureFlats PrTextureFlats;

// Creates the set for `device`, which outlives it.
PrTextureFlats* prTextureFlatsCreate(PrGpuDevice* device);

// Frees the set. Every reference that it gave must have been returned.
void prTextureFlatsDestroy(PrTextureFlats* PR_NULLABLE flats);

// What a consumer asks of a picture's flat texture beyond its texels as they are.
typedef struct PrTextureFlatAsk {
    // A part of the view's texture, in its texels, that the flat texture holds alone, resampled onto the whole of a
    // texture of `extent`: a tile that repeats on its own, or whose mip levels read nothing past it. Filtering reads
    // the texels within `region` rounded out, so a region of whole texels at its own extent is copied exactly. An empty
    // region asks for every texel of the picture's texture, at its extent.
    PrRect region;
    PrUVec2 extent;

    // The brightest color that a texel holds, as a multiple of SDR white (prColorLimit): a brighter one is scaled down
    // to it. Zero asks for none. A format whose texels never pass 1 needs none of 1 or more.
    float limit;

    // Whether a copy has every mip level down to one texel, which the device makes from its first, or one level. It
    // makes no copy of its own: a texture's own levels are as its owner made them.
    bool levels;

    // Whether the region is copied in parts, apart: the cuts part it into three along each axis, as a nine-slice parts
    // its source, and each part's whole texels lie at their own texels in a cell of their own
    // (prTextureFlatPlaceParts), padded by their edge texels, so that filtering a part at any level of the copy reads
    // nothing of another part. The copy then has at most kPrTextureFlatPartLevels levels, and `extent` is the layout's.
    bool parts;

    // Whether the consumer reads straight alpha itself, premultiplying what one tap reads, as a sampler that does not
    // filter does: a picture of straight alpha is then its texels as they are, unless the rest of the ask copies it.
    bool straight;
    float cutsX[2];             // in texels of the view's texture, within the region
    float cutsY[2];
} PrTextureFlatAsk;

// Returns true if a flat texture of a picture of `format` is limited to `limit` (PrTextureFlatAsk::limit): its texels
// may be brighter.
bool prTextureFlatLimits(PrGpuFormat format, float limit);

// Takes a reference to the flat texture of the picture that `view` holds, as `ask` asks for it, or as it is if `ask` is
// null: its texture, a view of its layer, its resolve into RGB, or a copy, made on the first take and recorded as
// device work (prGpuCommandsBeginDeviceWork). Writes it to `*out`, or zero on failure. A copy holds premultiplied
// texels of the format's family: 8 bits a channel, sRGB encoded if the view's format is, or half floats for a deeper
// format; an opaque picture's copy has an alpha of one. The set holds a reference to `view`'s texture while it keeps a
// texture made from it. Returns Limit if the device has no memory or handle left for a texture, NotSupported if it
// cannot resolve or copy the picture, as a device that runs no shaders cannot, and Lost if it is lost.
PrStatus prTextureFlatsTake(PrTextureFlats* flats, const PrTextureView* view, const PrTextureFlatAsk* PR_NULLABLE ask,
    PrGpuTexture* out);

// Returns a reference that prTextureFlatsTake took. The last return of a texture that the set made frees it, after the
// work submitted before the return.
void prTextureFlatsReturn(PrTextureFlats* flats, PrGpuTexture flat);

// The most levels of a copy in parts, and the texels that each part's cell is padded by on each side: what one level's
// bilinear filter, at the last level, reads past a part's edge.
enum { kPrTextureFlatPartLevels = 5, kPrTextureFlatPartGutter = 2 << (kPrTextureFlatPartLevels - 1) };

// Where a copy in parts that `ask` asks for places each part: the texels of part `i` along x, from cutsX and the
// region's edges, lie in the copy moved by `shiftX[i]`, and likewise along y; and the copy's extent.
void prTextureFlatPlaceParts(const PrTextureFlatAsk* ask, float* shiftX, float* shiftY, PrUVec2* extent);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
