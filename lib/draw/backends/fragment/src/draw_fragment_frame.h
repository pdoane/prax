// The fragment renderer's frame: the records that preparing a list builds, which the renderer uploads and its shaders
// evaluate for each pixel.
//
// Positions are in the target's pixels with y down, including in a layer. Colors, ramps and texels are premultiplied
// extended sRGB, encoded, and blend as they are stored. A frame for an 8-bit target holds colors in [0, 1]. A frame for
// an RgbaF16 target keeps colors outside that range, and draws every layer in half floats.
//
// This header defines the frame and what the shaders (draw_fragment.slang) compute from it. The constants and the
// records that the shaders read are draw_fragment_constants.h's and draw_fragment_records.h's, which the shaders
// include too.

#pragma once

#include "pr/base.h"
#include "pr/draw_fragment.h"
#include "pr/draw_glyph.h"
#include "pr/draw_list.h"
#include "pr/draw_lower.h"
#include "pr/draw_renderer.h"
#include "pr/float.h"
#include "pr/geom.h"
#include "pr/pixels.h"
#include "pr/vec.h"

#include "draw/backends/fragment/src/draw_fragment_constants.h"
#include "draw/backends/fragment/src/draw_fragment_records.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A surface over a rectangle of the target's pixels. The first pass into a layer clears it to transparent, and only
// later passes read it. The frame's beneath layer has no such pass. A precise layer holds half floats. Any other layer
// holds 8 bits per channel. Every layer of a frame for an RgbaF16 target is precise. A layer in the host's texture
// holds what that texture's format holds, and a snapshot holds what its layer holds (FragmentPass::copy).
//
// A layer of its own has its own texture, whose texel (0, 0) is the layer's pixel (0, 0). Its texture may be larger
// than its extent, and the texels beyond the extent are transparent, so a sampler that filters across the layer's edge
// reads transparent texels there. A shared layer (`atlas`) is a box of the texture of an atlas, which it shares with
// other layers: its pixel (0, 0) is the atlas's texel `at`, and the texels around the box hold other layers beyond a
// gutter of kFragmentBoxGutter transparent texels (FragmentAtlas).
struct FragmentLayer {
    uint32_t texture;               // its texture's number
    PrIVec2 origin;                 // its position and extent in the target's pixels
    PrUVec2 extent;
    PrDrawLayerCause cause;         // what made the layer (PrDrawStats::layerCauses)
    bool precise;
    bool exact;                     // true if its texture is exactly its extent, so a sampler wraps at its edges

    // True if its texture is exactly its extent, with every mip level down to one texel. A pass with `mipmaps` fills
    // the levels after the first.
    bool mipmapped;

    // The host's texture that is the layer's texture, as its index in the frame's `hostTextures` plus one, or zero for
    // a texture of the driver's. The host's texture keeps what it holds: a pass into it loads it, and the texture is at
    // the layer's origin, at its extent. It is in the host's format, which `precise` does not describe.
    uint32_t hostTexture;

    // True if the layer holds one channel of half floats: an alpha, in its red channel, which only filter steps read.
    bool single;

    // True if the driver keeps the layer's texture once the frame has drawn it, under the layer's texture number, until
    // a frame releases it (FragmentFrame::releases). Later frames read the texture by that number, as they read a
    // texture that the requests created, and no pass of theirs draws into it.
    bool kept;

    // The frame's passes that use the layer, as indices into its passes: from the first that draws into it to the last
    // that reads it. Outside them, the layer's texture may hold another layer of the frame. A layer that a pass into
    // the target reads, and one that no pass draws, is in use until the frame's end (kFragmentPassesEnd), since the
    // passes into the target render after every pass into a layer.
    uint32_t firstPass;
    uint32_t lastPass;

    // The atlas whose texture holds the layer, as its index in the frame's atlases plus one, or zero for a layer of its
    // own, and the atlas's texel at the layer's pixel (0, 0).
    uint32_t atlas;
    PrIVec2 at;
};

// A texture that several layers share, each in a box of its own (FragmentLayer::atlas). The passes of an atlas's layers
// are consecutive, and the device carries them out as one render pass into the atlas. That render pass first clears the
// whole atlas, and each layer's pass then draws only within its box, so the gutters stay transparent. No pass of an
// atlas reads a layer of the same atlas: each reads only layers that earlier render passes completed.
//
// The builder moves passes so that they share (shareLayers). A pass can move if it alone draws its layer, clears it
// first, draws nothing that the host draws beneath, and reads only layers whose passes all precede it. A pass that
// continues a layer after a list split, a copy into a snapshot, the pass that the host draws what lies beneath into, a
// pass that reads a layer's partial contents (a backdrop, a snapshot) and a pass into the target stay where the walk
// put them. A movable pass moves if its layer can share, or if it reads the layer of a moved pass. It runs just before
// the first pass that reads its layer and stays in place, or the place where a moved pass that reads its layer runs,
// whichever comes first. The moved passes that run at one place are ordered by their depth in the chains of moved
// passes that read one another, and the layers of each depth that hold the same kind of texels share atlases.
//
// A layer can share if it is small (kSharedLayerMaxTexels), is not kept, mipmapped or exact, and no paint samples it
// through a sampler's address modes. Every read of a shared layer then reads an entry of the frame's textures, which
// keeps within the box (FragmentReach_Box).
//
// So N small filtered groups under one parent, each a chain of the same steps, take one render pass for each step of
// the chain, however large N is.
struct FragmentAtlas {
    uint32_t texture;               // its texture's number, which no layer shares
    PrUVec2 extent;
    bool precise;                   // holds half floats, as its layers do
    bool single;                    // holds one channel of half floats (FragmentLayer::single)
    uint32_t firstPass;             // the passes that use its layers, from the first to the last (FragmentLayer)
    uint32_t lastPass;
};

// The last pass of a layer that the frame uses until its end.
constexpr uint32_t kFragmentPassesEnd = 0xffffffffu;

// A run of the frame's instances drawn into the target or a layer. A pass with a filter instead carries out the filter
// step over its instances' pixels, and the result replaces what the layer held there. A pass with `mipmaps` has no
// instances. It fills each mip level of its mipmapped layer after the first from the level before it, by the device's
// filter.
//
// A layer is drawn in one pass, and the target's instances are one pass. Only a read of a layer's partial contents, by
// a backdrop or a snapshot, splits the list (listSplits): the layer's pass ends before the read, and a later pass
// continues the layer. Each pass follows the passes of the layers that its instances and its filter read. The passes of
// the layers of one atlas are consecutive, and the device draws them in one render pass (FragmentAtlas).
//
// On a device that cannot read its target, an instance that reads the destination reads a snapshot of its layer
// instead: a layer of its own at the same place, into which a copy pass copies a box of the layer between the passes
// that draw into it. The instances that read one copy cover disjoint pixels within its box, so that each reads what the
// instances before the copy left. The list's own layer is never the target on such a device, since a list that reads
// the destination draws into a layer of its own (prDrawListReadsDestination).
struct FragmentPass {
    uint32_t layer;                 // the layer's index plus one, or zero for the target
    bool clear;                     // whether the layer is cleared to transparent first
    bool beneath;                   // whether the host first draws what lies beneath the target into the layer
    bool mipmaps;
    uint32_t filter;                // the filter step's index plus one, or zero for instances that paint
    uint32_t first;                 // the index of its first instance
    uint32_t count;

    // A copy pass copies `box`, in the target's pixels, from the layer into the snapshot layer `copy`, as its index
    // plus one, and draws nothing. A pass that draws reads the snapshot layer `snapshot`, as its index plus one, where
    // its instances read the destination, or reads the target if it is zero.
    uint32_t copy;
    PrIRect box;
    uint32_t snapshot;
};

// The pixels of the pass's attachment that the instance can draw, within `limit`: the bounds of its corners, moved by
// `offset` from the target's pixels to the attachment's, and widened by a pixel. An instance whose corners are not
// finite may draw anywhere within `limit`.
inline PrIRect fragmentInstancePixels(const FragmentInstance& i, PrVec2 offset, const PrIRect& limit) {
    PrVec2 corners[4];
    uint32_t count = 0;
    if ((i.flags & FragmentInstanceFlag_Coverage) == FragmentCoverage_Triangle) {
        for (uint32_t k = 0; k < 3; ++k)
            corners[count++] = i.corners[k];
    } else {
        const PrAffine2& m = i.transform;
        const float xs[2] = {i.bounds.left, i.bounds.right};
        const float ys[2] = {i.bounds.top, i.bounds.bottom};
        for (float y : ys) {
            for (float x : xs)
                corners[count++] = PrVec2{m.a * x + m.c * y + m.e, m.b * x + m.d * y + m.f};
        }
    }
    float lo[2] = {corners[0].x, corners[0].y};
    float hi[2] = {corners[0].x, corners[0].y};
    for (uint32_t k = 0; k < count; ++k) {
        const float p[2] = {corners[k].x, corners[k].y};
        for (uint32_t axis = 0; axis < 2; ++axis) {
            // A comparison with NaN is false, so a corner that is not finite fails both tests and the limit stands.
            if (!(p[axis] > -1e9f && p[axis] < 1e9f))
                return limit;
            lo[axis] = p[axis] < lo[axis] ? p[axis] : lo[axis];
            hi[axis] = p[axis] > hi[axis] ? p[axis] : hi[axis];
        }
    }
    PrIRect box{
        int32_t(prF32Floor(lo[0] + offset.x)) - 1, int32_t(prF32Floor(lo[1] + offset.y)) - 1,
        int32_t(prF32Ceil(hi[0] + offset.x)) + 1, int32_t(prF32Ceil(hi[1] + offset.y)) + 1,
    };
    return prIRectIntersect(box, limit);
}

// The fewest pixels of an instance that fragmentInstanceIsOpaque takes. A small opaque instance saves little by drawing
// without blending, and would part the runs of the Basic instances that it overlaps, such as a terminal's cells and
// their glyphs, into draws of their own.
constexpr float kFragmentOpaqueMinPixels = 16384;

// Returns true if the instance of Solid coverage replaces every pixel that it shades with its color: its quad lies on
// whole pixels within its clip's rectangle, its color's alpha is one, the clip has no shape or mask, and it draws
// source-over rather than adding. Such an instance with no paint record draws the same with blending off. It takes only
// instances of kFragmentOpaqueMinPixels or more.
inline bool fragmentInstanceIsOpaque(const FragmentInstance& i, const FragmentClip* PR_NULLABLE clip) {
    const PrAffine2& t = i.transform;
    if ((i.flags & FragmentInstanceFlag_Coverage) != FragmentCoverage_Solid || (i.flags & FragmentInstanceFlag_Adds) != 0 ||
            PrColor(i.color).a < 1 || t.a != 1 || t.b != 0 || t.c != 0 || t.d != 1)
        return false;
    PrRect box{i.bounds.left + t.e, i.bounds.top + t.f, i.bounds.right + t.e, i.bounds.bottom + t.f};
    if (!prRectIsOnPixels(box) || prRectWidth(box) * prRectHeight(box) < kFragmentOpaqueMinPixels)
        return false;
    return clip == nullptr || (clip->shapeCount == 0 && clip->mask == 0 && clip->rect.left <= box.left &&
        clip->rect.top <= box.top && clip->rect.right >= box.right && clip->rect.bottom >= box.bottom);
}

// Returns the class of the instance (FragmentClass), whose paint record is `paint` and whose clip record is `clip`,
// each null if the instance has none. The instance's flags hold its coverage and whether it reads or writes the
// destination.
inline FragmentClass fragmentClassOf(const FragmentInstance& i, const FragmentPaint* PR_NULLABLE paint,
        const FragmentClip* PR_NULLABLE clip) {
    if ((i.flags & (FragmentInstanceFlag_ReadsDestination | FragmentInstanceFlag_Writes)) != 0)
        return FragmentClass_General;
    uint32_t coverage = i.flags & FragmentInstanceFlag_Coverage;
    bool simple = coverage == FragmentCoverage_Solid || coverage == FragmentCoverage_Rect ||
        coverage == FragmentCoverage_Triangle || coverage == FragmentCoverage_Atlas;
    bool round = coverage == FragmentCoverage_Shape || coverage == FragmentCoverage_Ring;
    bool shadow = coverage == FragmentCoverage_Shadow;
    if (!simple && !round && !shadow)
        return FragmentClass_General;
    FragmentClass kind = simple ? FragmentClass_Basic : round ? FragmentClass_Round : FragmentClass_Shadow;
    if (paint != nullptr && shadow)
        return FragmentClass_General;
    if (paint != nullptr) {
        bool plain = paint->map == 0 && paint->groupMask == FragmentMask_None;
        bool image = plain && paint->matrix == 0 && paint->kind == FragmentPaintKind_Image &&
            paint->read == FragmentImageRead_Sampler &&
            paint->sampling != PrDrawSampling_Cubic && paint->pieceCount == 0 && paint->limit == 0;
        bool layer = plain && paint->kind == FragmentPaintKind_Layer;
        if (!image && !layer)
            return FragmentClass_General;
        if (simple)
            kind = image ? FragmentClass_Image : FragmentClass_Layer;
    }
    if (kind == FragmentClass_Basic && paint == nullptr && fragmentInstanceIsOpaque(i, clip))
        return FragmentClass_Opaque;
    if (clip == nullptr || (clip->shapeCount == 0 && clip->mask == 0))
        return kind;
    if (clip->shapeCount == 1 && clip->mask == 0)
        return kind + kFragmentClassClipped;
    return FragmentClass_General;
}

// Returns the class of the instance, as its flags hold it.
inline FragmentClass fragmentInstanceClass(const FragmentInstance& i) {
    return (i.flags & FragmentInstanceFlag_Class) >> kFragmentClassShift;
}

// Returns which pipeline draws the instance among those of the classes: its class, past FragmentClass_Count if it adds.
inline uint32_t fragmentInstanceBlend(const FragmentInstance& i) {
    return fragmentInstanceClass(i) + ((i.flags & FragmentInstanceFlag_Adds) != 0 ? FragmentClass_Count : 0);
}
static_assert(2 * FragmentClass_Count <= 32, "a mask of 32 bits holds each instance's fragmentInstanceBlend");

// What a texture request does.
enum {
    FragmentTextureOp_Create,     // creates a texture of the texels' size, holding them
    FragmentTextureOp_Update,     // replaces the texels of a region
};
typedef uint8_t FragmentTextureOp;

// A change to a texture. Textures are named by numbers, and a number is never reused. A texture lives until the
// renderer drops its resources. The texture of a kept layer (FragmentLayer::kept) is freed earlier if a frame releases
// it.
struct FragmentTextureRequest {
    FragmentTextureOp op;

    // Create: Rgba8 or RgbaF16, premultiplied and read without conversion, or R8 for coverage.
    PrPixelFormat format;

    uint32_t texture;                       // the texture's number
    PrUVec2 origin;                         // Update: the region's top left

    PrPixelView texels;                     // Create: the size and the texels; Update: the region's texels
};

// A texture of Y'CbCr of the host's that the frame reads where its paints cannot sample the planes. The driver resolves
// it into an RGB texture of its own as it prepares the frame, which entry `entry` of the frame's table reads, and frees
// that texture once the frame's work no longer reads it. An entry of kArrayMissing is one that no paint reads resolved.
struct FragmentYcbcr {
    PrTextureView texture;                  // of a planar format
    PrUVec2 extent;
    uint32_t entry;                         // the index in the frame's textures
};

// A plane of a texture of Y'CbCr of the host's that a paint samples. Entry `entry` of the frame's table names the
// texture as a host texture, and the driver reads the texture of plane `plane` there instead (prGpuTexturePlane).
struct FragmentPlane {
    PrGpuTexture texture;
    uint32_t plane;
    uint32_t entry;                         // the index in the frame's textures
};

// The data that preparing builds for the driver. The driver carries out the requests first. It then runs the passes in
// order: the passes into layers while preparing, and the passes into the target while rendering. A frame stays valid
// until the PrDrawFrame that holds it is destroyed. The requests' texels stay valid until the next prepare.
struct FragmentFrame {
    PrUVec2 extent;                         // the target's extent in pixels
    const FragmentTextureRequest* PR_NULLABLE requests;
    uint32_t requestCount;
    const FragmentTexture* PR_NULLABLE textures;
    uint32_t textureCount;
    const PrGpuTexture* PR_NULLABLE hostTextures;  // the host's textures that the frame reads
    uint32_t hostTextureCount;
    const FragmentYcbcr* PR_NULLABLE ycbcrs;       // the host's textures of Y'CbCr that the frame resolves
    uint32_t ycbcrCount;
    const FragmentPlane* PR_NULLABLE planes;       // the planes of the host's textures that the frame samples
    uint32_t planeCount;

    // The gradients' ramps. A ramp's table holds its colors at the kFragmentRampResolution + 1 even steps of the
    // parameter from 0 to 1, premultiplied, which a shader interpolates between within a step. A ramp's cells hold, for
    // each step, zero if no two of its pieces meet within the step or at its end, and otherwise the index plus one in
    // `rampPieces` of the piece that holds the step's start, then the same for its pieces before 0 and past 1. Such a
    // point takes its color from the ramp's pieces (prDrawRampPieceAt, prDrawRampColor), each ramp's in order, and the
    // colors that they name.
    const PrColor16* PR_NULLABLE rampTables;
    const uint32_t* PR_NULLABLE rampCells;
    uint32_t rampCount;
    const PrDrawRampPiece* PR_NULLABLE rampPieces;
    uint32_t rampPieceCount;
    const PrColor16* PR_NULLABLE rampColors;
    uint32_t rampColorCount;

    const FragmentInstance* PR_NULLABLE instances;
    uint32_t instanceCount;
    const float* PR_NULLABLE values;        // the records that coverage from Rect to Shadow reads
    uint32_t valueCount;
    const uint8_t* PR_NULLABLE coverage;    // the bytes that Bytes instances read
    uint32_t coverageCount;
    const float* PR_NULLABLE tileData;      // the tile records that Tiles instances read
    uint32_t tileDataCount;
    const FragmentPaint* PR_NULLABLE paints;
    uint32_t paintCount;
    const FragmentClip* PR_NULLABLE clips;
    uint32_t clipCount;
    const uint32_t* PR_NULLABLE clipShapes; // indices into `shapes`
    uint32_t clipShapeCount;
    const FragmentClipShape* PR_NULLABLE shapes;
    uint32_t shapeCount;
    const FragmentPiece* PR_NULLABLE pieces;
    uint32_t pieceCount;
    const FragmentMap* PR_NULLABLE maps;
    uint32_t mapCount;
    const float* PR_NULLABLE mapData;       // the maps' segments and profiles
    uint32_t mapDataCount;
    const uint32_t* PR_NULLABLE mapIndices; // the maps' cell starts and segment numbers
    uint32_t mapIndexCount;
    const FragmentFilter* PR_NULLABLE filters;
    uint32_t filterCount;
    const float* PR_NULLABLE filterData;
    uint32_t filterDataCount;
    const FragmentLayer* PR_NULLABLE layers;
    uint32_t layerCount;
    const FragmentAtlas* PR_NULLABLE atlases;
    uint32_t atlasCount;
    const FragmentPass* PR_NULLABLE passes;
    uint32_t passCount;

    // The layer that holds what lies beneath the target, as its index plus one, or zero. Its texture is the host's
    // texture (PrDrawBeneath), and no pass draws into it.
    uint32_t beneath;

    // The points at which a read of a layer's partial contents, by a backdrop or a snapshot, splits the list
    // (PrDrawStats::listSplits).
    uint32_t listSplits;

    // The numbers of the kept layers' textures (FragmentLayer::kept) that the frame evicted or dropped, which the
    // driver frees before it prepares the frame. The frame does not read them.
    const uint32_t* PR_NULLABLE releases;
    uint32_t releaseCount;
};

// ---------------------------------------------------------------------------------------------------------------------
// Slots

// What a draw reads through its Texture slots, by FragmentSlot: each texture an index in the frame's table, and each
// sampler an index below kFragmentSamplers, or kFragmentSlotAny where its instances read none. The snapshot's slot is
// the pass's, and is never set here.
struct FragmentSlotTextures {
    uint32_t at[FragmentSlot_Count];
    uint32_t samplers[FragmentSlot_Count];
};

// A slot that a draw's instances do not read, which any texture or sampler may hold.
constexpr uint32_t kFragmentSlotAny = 0xffffffffu;

// Returns slots that read nothing.
inline FragmentSlotTextures fragmentNoSlotTextures() {
    FragmentSlotTextures s;
    for (uint32_t k = 0; k < FragmentSlot_Count; ++k) {
        s.at[k] = kFragmentSlotAny;
        s.samplers[k] = kFragmentSlotAny;
    }
    return s;
}

// Sets the Layer slot to the entry named by its index plus one, and the Under slot after it to the entry under it, as
// draw_fragment.slang's layerAt reads them.
inline void fragmentSetSlotLayer(const FragmentFrame* frame, FragmentSlot slot, uint32_t entry, FragmentSlotTextures& s) {
    if (entry == 0 || entry > frame->textureCount)
        return;
    s.at[slot] = entry - 1;
    uint32_t under = frame->textures[entry - 1].under;
    if (under != 0 && under <= frame->textureCount)
        s.at[slot + 1] = under - 1;
}

// The textures that the instance reads, as draw_fragment.slang's shade reads them.
inline FragmentSlotTextures fragmentInstanceTextures(const FragmentFrame* frame, const FragmentInstance& i) {
    FragmentSlotTextures s = fragmentNoSlotTextures();
    if ((i.flags & FragmentInstanceFlag_Coverage) == FragmentCoverage_Atlas && i.data != 0)
        s.at[FragmentSlot_Coverage] = i.data - 1;
    if (i.clip != 0)
        fragmentSetSlotLayer(frame, FragmentSlot_Layer1, frame->clips[i.clip - 1].mask, s);
    if (i.paint == 0)
        return s;
    const FragmentPaint& r = frame->paints[i.paint - 1];
    if (r.kind == FragmentPaintKind_Image && r.texture != 0) {
        s.at[FragmentSlot_Layer0] = r.texture - 1;
        // Nearest reads one texel, with no sampler.
        if (r.read == FragmentImageRead_Sampler && r.sampling != PrDrawSampling_Nearest)
            s.samplers[FragmentSlot_Layer0] = r.sampler;
    }
    if (r.kind == FragmentPaintKind_Layer)
        fragmentSetSlotLayer(frame, FragmentSlot_Layer0, r.texture, s);
    if (r.groupMask != FragmentMask_None)
        fragmentSetSlotLayer(frame, FragmentSlot_Layer2, r.groupMaskTexture, s);
    return s;
}

// Adds what `s` reads to `into`, unless a slot that both read would hold two textures or two samplers. Returns true if
// it did.
inline bool fragmentMergeSlotTextures(FragmentSlotTextures& into, const FragmentSlotTextures& s) {
    auto conflicts = [](uint32_t a, uint32_t b) { return a != kFragmentSlotAny && b != kFragmentSlotAny && a != b; };
    for (uint32_t k = 0; k < FragmentSlot_Count; ++k) {
        if (conflicts(s.at[k], into.at[k]) || conflicts(s.samplers[k], into.samplers[k]))
            return false;
    }
    for (uint32_t k = 0; k < FragmentSlot_Count; ++k) {
        if (s.at[k] != kFragmentSlotAny)
            into.at[k] = s.at[k];
        if (s.samplers[k] != kFragmentSlotAny)
            into.samplers[k] = s.samplers[k];
    }
    return true;
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
