// The GPU executor's draw programs. Every program reads one layout of instance (draw_records.h's
// PrDrawStreamInstanceQuad): a quad of whole pixels with a premultiplied color, its paint and its covers. Generic
// computes every instance: its covers' coverage, each a kind that its data names (a rounded rectangle, a ring or a box
// shadow in closed form in its local space, or a texel of a coverage texture), times its paint, of a kind that its data
// names (a color, a texture's sample, a view's texel, a gradient's ramp or a video's planes). So one pipeline draws any
// run, and a frame draws with it while the pipeline of the run's own program compiles. Solid, Glyph and Image compute
// what their instances need alone, which the encoder (draw_gpu_segment.cpp's placeOf) gives them only where it is all
// they need, and they find what Generic would at each pixel. Read composites a color or a view's texel, times Generic's
// covers, by reading the destination.
//
// What a pixel reads is resolved before drawing: which part of which texture lands on which pixel, by the encoder and
// the vertex stage, so that a pixel reads a texture once through the sampler that the encoder chose. The vertices carry
// to the pixels only what interpolates across a quad, and where the instance lies, from which the pixels read what is
// the same across it, as the cache holds it.
//
// A draw is a run of its pass's segment, whose placement among the frame's and first instance the push data names.
//
// The source compiles for two binding models. By default it reaches resources by handle. With PR_DRAW_GPU_SLOTS, for a
// device without bindless, the frame's data is Buffer slot 0, the segment's Buffer slot 1, and each kind of texture
// that a draw reads has a Texture slot of its own (DrawGpuSlot), with a sampler beside it; a texture is then named by
// both its slot and its handle (frameTexture), so that one source serves both models.

#include "pr/gpu.slang"

#include "draw/backends/gpu/src/draw_gpu_records.h"

PR_DRAW_GPU_RECORDS(PR_GPU_RECORD)

PR_GPU_PUSH(DrawGpuPush, draw);

PR_GPU_UNIFORMS(DrawGpuUniforms, frame);

// Whether the pipeline's attachment is of one channel, which holds alpha (1): word 0 of a program's pipeline.
PR_GPU_SPECIALIZED(alphaTarget, 0)

// The facts of what a program's pipeline draws that specialize it, for Image (kPrDrawStreamImageSingle), Tiles and
// Steps: word 1.
PR_GPU_SPECIALIZED(programVariant, 1)

// Whether a Read instance's operator (`facts`, PrDrawStreamInstanceQuad::facts) changes the destination where the
// source is transparent, so that it draws past its view's box, where the view reads as transparent: those that clear
// what the source leaves out, and a knockout.
bool readsBeyond(uint facts) {
    uint op = (facts >> kPrDrawStreamReadOpShift) & 0xf;
    return (facts & kPrDrawStreamReadKnockout) != 0 || op == PrDrawComposite_Clear || op == PrDrawComposite_Copy ||
        op == PrDrawComposite_SourceIn || op == PrDrawComposite_SourceOut || op == PrDrawComposite_DestinationIn ||
        op == PrDrawComposite_DestinationAtop;
}

// ---------------------------------------------------------------------------------------------------------------------
// Resources

#if defined(PR_DRAW_GPU_SLOTS)

PR_GPU_BUFFER(ByteAddressBuffer, frameBuffer, 0);
PR_GPU_BUFFER(ByteAddressBuffer, segmentBuffer, 1);
PR_GPU_BUFFER(ByteAddressBuffer, rampBuffer, 2);

T frameLoad<T>(uint offset) {
    return frameBuffer.Load<T>(offset);
}

T segmentLoad<T>(uint segment, uint offset) {
    return segmentBuffer.Load<T>(offset);
}

T rampLoad<T>(uint offset) {
    return rampBuffer.Load<T>(offset);
}

PR_GPU_TEXTURE(Texture2D<float4>, slotCoverage, 1);
PR_GPU_TEXTURE(Texture2D<float4>, slotPaint, 2);
PR_GPU_TEXTURE(Texture2D<float4>, slotPaintUnder, 3);
PR_GPU_TEXTURE(Texture2D<float4>, slotClip, 4);
PR_GPU_TEXTURE(Texture2D<float4>, slotClipUnder, 5);
PR_GPU_TEXTURE(Texture2D<float4>, slotMask, 6);
PR_GPU_TEXTURE(Texture2D<float4>, slotMaskUnder, 7);

// The texture of a handle, which the draw binds to `slot`, and the sampler at an index below kPrDrawStreamSamplers,
// which the draw binds beside it.
#define frameTexture(slot, handle) (slot)
#define frameSampler(slot, index) (slot##Sampler)

// The handle of a texture that a draw binds to a slot, which the slot names in its place.
uint textureAt(uint2 handle) {
    return 0;
}

#else

T frameLoad<T>(uint offset) {
    return prGpuLoad<T>(frame.data, offset);
}

T segmentLoad<T>(uint segment, uint offset) {
    return prGpuLoad<T>(segment, offset);
}

T rampLoad<T>(uint offset) {
    return prGpuLoad<T>(frame.ramps, offset);
}

#define frameTexture(slot, handle) (prGpuGet<Texture2D<float4>>(handle))
#define frameSampler(slot, index) (prGpuGet<SamplerState>(frame.samplers[(index) >> 2][(index) & 3]))

// The handle of a texture that a buffer holds at a byte offset: a record of the frame's data or of a segment's buffer.
uint textureAt(uint2 handle) {
    return prGpuLoad<uint>(handle.x, handle.y);
}

#endif

uint framePart(uint part) {
    return frame.parts[part >> 2][part & 3];
}

// The frame's atlas page at `index`, the blank texture at zero.
DrawGpuPageView framePage(uint index) {
    return frameLoad<DrawGpuPageView>(framePart(DrawGpuFramePart_Pages) + index * sizeof(DrawGpuPageView));
}

// The sampler that reads a texture at its texels' centers: nearest, clamped at its edges.
static const uint kTexelSampler = kPrDrawStreamNearestSamplers + PrDrawStreamAddress_Clamp * PrDrawStreamAddress_Count +
    PrDrawStreamAddress_Clamp;

// ---------------------------------------------------------------------------------------------------------------------

// ---------------------------------------------------------------------------------------------------------------------
// Instances

// Where the vertex stage finds an instance: its segment's buffer and parts, and the pixels of the surface that its draw
// changes; its placement among the frame's; and its byte offset in the segment's buffer.
struct Placed {
    DrawGpuPlacement placement;
    uint index;
    uint at;

    // The instance, whole (instanceRead).
    PrDrawStreamInstanceQuad instance() {
        return instanceRead(uint2(placement.segment, at));
    }

    uint part(uint p) {
        return placement.parts[p >> 2][p & 3];
    }

    // The byte offset in the frame's data of the plan's view that the run binds to the segment's slot `slot`.
    uint slotViewAt(uint slot) {
        return framePart(DrawGpuFramePart_SlotViews) + (placement.slots + slot - 1) * sizeof(DrawGpuView);
    }

    DrawGpuView slotView(uint slot) {
        return frameLoad<DrawGpuView>(slotViewAt(slot));
    }

    // Where the instance lies, for its pixels (placedAt).
    uint2 place() {
        return uint2(index, at);
    }
};

// The bytes of an instance of the draw's run, in the form of the run's program (draw.form), and the byte offset in it
// of cover `i`.
uint instanceBytes() {
    switch (draw.form) {
    case PrDrawStreamProgram_Solid: return sizeof(PrDrawStreamInstanceSolid);
    case PrDrawStreamProgram_Glyph: return sizeof(PrDrawStreamInstanceGlyph);
    case PrDrawStreamProgram_Image: return sizeof(PrDrawStreamInstanceImage);
    default: return sizeof(PrDrawStreamInstanceQuad);
    }
}

uint instanceCoverAt(uint i) {
    if (draw.form == PrDrawStreamProgram_Glyph)
        return kPrDrawStreamGlyphCover;
    return kPrDrawStreamInstanceCovers + i * sizeof(PrDrawStreamCoverRef);
}

// The instance of the draw's run at `instance`, its segment's buffer and its byte offset there, whole: what its form
// leaves out is as an instance of no paint and no other cover has it (prDrawStreamInstanceRead).
PrDrawStreamInstanceQuad instanceRead(uint2 instance) {
    if (instanceBytes() == sizeof(PrDrawStreamInstanceQuad))
        return segmentLoad<PrDrawStreamInstanceQuad>(instance.x, instance.y);
    PrDrawStreamInstanceSolid head = segmentLoad<PrDrawStreamInstanceSolid>(instance.x, instance.y);
    PrDrawStreamInstanceQuad q = (PrDrawStreamInstanceQuad)0;
    q.lo = head.lo;
    q.hi = head.hi;
    q.color = head.color;
    q.cover = 1;
    if (draw.form == PrDrawStreamProgram_Glyph) {
        q.covers[0] = segmentLoad<PrDrawStreamCoverRef>(instance.x, instance.y + kPrDrawStreamGlyphCover);
    } else if (draw.form == PrDrawStreamProgram_Image) {
        PrDrawStreamInstanceImage n = segmentLoad<PrDrawStreamInstanceImage>(instance.x, instance.y);
        q.paint = n.paint;
        q.paintAt = n.paintAt;
    }
    return q;
}

// The instance `drawn` of the draw, a run of its placement's segment's instances from the byte offset `first`.
Placed instanceAt(uint drawn) {
    Placed p;
    p.placement = frameLoad<DrawGpuPlacement>(framePart(DrawGpuFramePart_Placements) +
        draw.placement * sizeof(DrawGpuPlacement));
    p.index = draw.placement;
    p.at = p.part(DrawGpuSegmentPart_Instances) + draw.first + drawn * instanceBytes();
    return p;
}

// The instance whose place (Placed::place) a pixel's vertices carry.
Placed placedAt(uint2 place) {
    Placed p;
    p.placement = frameLoad<DrawGpuPlacement>(framePart(DrawGpuFramePart_Placements) +
        place.x * sizeof(DrawGpuPlacement));
    p.index = place.x;
    p.at = place.y;
    return p;
}

// Where a texture's handle lies: in the frame's data, or in a segment's buffer.
uint2 frameHandle(uint offset) {
    return uint2(frame.data, offset);
}

uint2 segmentHandle(uint segment, uint offset) {
    return uint2(segment, offset);
}

// A corner of a strip over a quad from `lo` to `hi` in the segment's pixels, cut to the pixels that its placement
// changes: its point in the segment's pixels, and its position.
struct Corner {
    float2 at;
    float4 position;

    __init(Placed p, int2 lo, int2 hi, uint corner) {
        int4 box = p.placement.box;
        int2 a = clamp(lo, box.xy, box.zw);
        int2 b = clamp(hi, a, box.zw);
        at = float2(int2((corner & 1) != 0 ? b.x : a.x, (corner & 2) != 0 ? b.y : a.y));
        float2 q = at - draw.into.xy;
        position = float4(q.x / draw.into.z * 2 - 1, 1 - q.y / draw.into.w * 2, 0, 1);
    }
};

float4 halfColor(uint2 h) {
    return float4(f16tof32(h.x), f16tof32(h.x >> 16), f16tof32(h.y), f16tof32(h.y >> 16));
}

// A premultiplied color as the pipeline's attachment holds it: alpha alone, in red, for one of one channel.
float4 targetColor(float4 c) {
    return alphaTarget() != 0 ? c.aaaa : c;
}

// The quad cut to the box of the view of the segment's slot `slot`, outside which the view is transparent, whose pixels
// are the surface's moved by `shift`.
int4 viewQuad(Placed p, uint slot, int2 shift, int4 quad) {
    DrawGpuView w = p.slotView(slot);
    int2 from = w.origin - shift;
    return int4(max(quad.xy, from), min(quad.zw, from + int2(w.extent)));
}

// A View paint's record, at `at` in the segment's shapes.
PrDrawStreamViewRecord viewRecord(Placed p, uint at) {
    return segmentLoad<PrDrawStreamViewRecord>(p.placement.segment, p.part(DrawGpuSegmentPart_Shapes) + at);
}

// An instance's quad, cut to the box of each view that it reads that is transparent outside its box, but past a box
// that a Read instance's operator draws beyond.
int4 instanceQuad(Placed p, PrDrawStreamInstanceQuad q) {
    int4 quad = int4(q.lo, q.hi);
    bool beyond = readsBeyond(q.facts);
    for (uint i = 0; i < kPrDrawStreamCovers; ++i) {
        PrDrawStreamCoverRef c = q.covers[i];
        bool paints = (c.kind & kPrDrawStreamCoverPaint) != 0;
        if ((c.kind & kPrDrawStreamCoverKind) == PrDrawStreamCover_View && !(beyond && paints))
            quad = viewQuad(p, c.source, int2(0, 0), quad);
    }
    if (q.paint == PrDrawStreamPaintForm_View && !beyond) {
        PrDrawStreamViewRecord r = viewRecord(p, q.paintAt);
        if ((r.flags & kPrDrawStreamViewBounded) != 0)
            quad = viewQuad(p, r.slot, r.shift, quad);
    }
    return quad;
}

// ---------------------------------------------------------------------------------------------------------------------
// Solid: a color over whole pixels.

struct SolidVary {
    float4 position : SV_Position;
    nointerpolation uint2 instance : INSTANCE;
};

[shader("vertex")]
SolidVary vertexSolid(uint corner : SV_VertexID, uint drawn : SV_InstanceID) {
    Placed p = instanceAt(drawn);
    PrDrawStreamInstanceQuad q = p.instance();
    SolidVary v;
    v.position = Corner(p, q.lo, q.hi, corner).position;
    v.instance = uint2(p.placement.segment, p.at);
    return v;
}

[shader("fragment")]
float4 drawSolid(SolidVary v) : SV_Target {
    return targetColor(halfColor(instanceRead(v.instance).color));
}

// ---------------------------------------------------------------------------------------------------------------------
// Glyph: the texel of its first cover, an atlas page's or a path's cell's, whose red holds coverage, times the color. A
// device of bindless reads a Solid instance amid them by a cell of one white texel, so glyphs and the paths drawn with
// them are one draw.

struct GlyphVary {
    float4 position : SV_Position;
    float2 uv : UV;
    nointerpolation uint2 instance : INSTANCE;
    nointerpolation uint2 texture : TEXTURE;
};

// The extent of the texture of a cover of a page or a cell, and where its handle lies.
float2 coverExtent(Placed p, PrDrawStreamCoverRef c, uint i, out uint2 texture) {
    if ((c.kind & kPrDrawStreamCoverKind) == PrDrawStreamCover_Page) {
        uint at = framePart(DrawGpuFramePart_Pages) + c.source * sizeof(DrawGpuPageView);
        texture = frameHandle(at + kDrawGpuPageTexture);
        return float2(frameLoad<DrawGpuPageView>(at).extent);
    }
    texture = segmentHandle(p.placement.segment, p.at + instanceCoverAt(i) + kPrDrawStreamCoverSource);
    return float2(uint2(c.kind >> kPrDrawStreamCoverAcrossShift & 0xff, c.kind >> kPrDrawStreamCoverDownShift) *
        kPrDrawStreamTileSide);
}

[shader("vertex")]
GlyphVary vertexGlyph(uint corner : SV_VertexID, uint drawn : SV_InstanceID) {
    Placed p = instanceAt(drawn);
    PrDrawStreamInstanceQuad q = p.instance();
    Corner c = Corner(p, q.lo, q.hi, corner);
    GlyphVary v;
    v.position = c.position;
    v.instance = uint2(p.placement.segment, p.at);
    v.uv = (c.at + float2(q.covers[0].texel)) / coverExtent(p, q.covers[0], 0, v.texture);
    return v;
}

[shader("fragment")]
float4 drawGlyph(GlyphVary v) : SV_Target {
    float coverage = frameTexture(slotCoverage, textureAt(v.texture))
        .Sample(frameSampler(slotCoverage, kTexelSampler), v.uv).r;
    return targetColor(halfColor(instanceRead(v.instance).color) * coverage);
}

// ---------------------------------------------------------------------------------------------------------------------
// Image: an Image paint's texture sampled at the coordinates that the vertices carry, homogeneous, through the sampler
// that the encoder chose, or a View paint's texel at the pixel, times the color. Its variant is whether the views that
// it reads are of one channel, which holds alpha.

struct ImageVary {
    float4 position : SV_Position;
    float3 uv : UV;
    nointerpolation uint2 place : PLACE;
    nointerpolation uint2 texture : TEXTURE;
};

// An Image paint's homogeneous point of its texture at `at`, a point of the segment's pixels, from its record `s` at
// `record`, and where its texture's handle lies. A view's point is in its texture's coordinates, as the frame places
// its texels.
float3 samplePoint(Placed p, PrDrawStreamSampleRecord s, uint record, float2 at, out uint2 texture) {
    float3 uv = float3(s.uv[0], s.uv[1], s.uv[2]) + float3(s.dx[0], s.dx[1], s.dx[2]) * at.x +
        float3(s.dy[0], s.dy[1], s.dy[2]) * at.y;
    if ((s.texture & kPrDrawStreamImageView) == 0) {
        texture = segmentHandle(p.placement.segment, record + kPrDrawStreamSampleTexture);
        return uv;
    }
    uint view = p.slotViewAt(s.texture & ~kPrDrawStreamImageView);
    DrawGpuView w = frameLoad<DrawGpuView>(view);
    texture = frameHandle(view + kDrawGpuViewTexture);
    return float3((uv.xy + float2(w.at - w.origin) * uv.z) / float2(w.size), uv.z);
}

// The point that an Image paint whose copies are each filtered on their own (kPrDrawStreamCopies) reads of its texture
// at `t`, a point of its copies: the same point of the copy that holds it, reflected for every other copy where they
// reflect.
float2 copyPoint(float2 t, uint copies) {
    float2 k = floor(t);
    float2 f = t - k;
    bool2 odd = abs(k - 2 * floor(k / 2)) != 0;
    bool2 reflects = bool2((copies & kPrDrawStreamCopiesReflectX) != 0, (copies & kPrDrawStreamCopiesReflectY) != 0);
    bool2 repeats = reflects || bool2((copies & kPrDrawStreamCopiesRepeatX) != 0, (copies & kPrDrawStreamCopiesRepeatY) != 0);
    f = select(reflects && odd, 1 - f, f);
    return select(repeats, f, t);
}

// An Image paint's color at `t`, its texture's point, read through the record `s`: of its copy alone where its copies
// are each filtered on their own, with the footprint of the copies' point, so that it reads the levels that the point
// does across a copy's edge; premultiplied where the texture holds straight alpha.
float4 sampleImage(Texture2D texture, PrDrawStreamSampleRecord s, float2 t) {
    SamplerState sampler = frameSampler(slotPaint, s.sampler);
    const uint copies = s.flags & kPrDrawStreamCopies;
    float4 c = copies == 0 ? texture.Sample(sampler, t) : texture.SampleGrad(sampler, copyPoint(t, copies), ddx(t), ddy(t));
    if ((s.flags & kPrDrawStreamSampleStraight) != 0)
        c.rgb *= c.a;
    return c;
}

// A View paint's point of its view's texture at the point `at` of the segment's pixels, and where its handle lies.
float2 viewPoint(Placed p, PrDrawStreamViewRecord r, float2 at, out uint2 texture) {
    uint view = p.slotViewAt(r.slot);
    DrawGpuView w = frameLoad<DrawGpuView>(view);
    texture = frameHandle(view + kDrawGpuViewTexture);
    return (at + float2(r.shift - w.origin + w.at)) / float2(w.size);
}

[shader("vertex")]
ImageVary vertexImage(uint corner : SV_VertexID, uint drawn : SV_InstanceID) {
    Placed p = instanceAt(drawn);
    PrDrawStreamInstanceQuad q = p.instance();
    int4 quad = instanceQuad(p, q);
    Corner c = Corner(p, quad.xy, quad.zw, corner);
    ImageVary v;
    v.position = c.position;
    v.place = p.place();
    if (q.paint == PrDrawStreamPaintForm_View) {
        PrDrawStreamViewRecord r = viewRecord(p, q.paintAt);
        v.uv = float3(viewPoint(p, r, c.at, v.texture), 1);
    } else {
        uint record = p.part(DrawGpuSegmentPart_Shapes) + q.paintAt;
        PrDrawStreamSampleRecord s = segmentLoad<PrDrawStreamSampleRecord>(p.placement.segment, record);
        v.uv = samplePoint(p, s, record, c.at, v.texture);
    }
    return v;
}

[shader("fragment")]
float4 drawImage(ImageVary v) : SV_Target {
    Placed p = placedAt(v.place);
    PrDrawStreamInstanceQuad q = p.instance();
    // An Image paint reads through its record's sampler, and a View paint at its texels' centers.
    Texture2D texture = frameTexture(slotPaint, textureAt(v.texture));
    float4 texel;
    if (q.paint == PrDrawStreamPaintForm_Image) {
        PrDrawStreamSampleRecord s =
            segmentLoad<PrDrawStreamSampleRecord>(p.placement.segment, p.part(DrawGpuSegmentPart_Shapes) + q.paintAt);
        texel = sampleImage(texture, s, v.uv.xy / v.uv.z);
    } else {
        texel = texture.Sample(frameSampler(slotPaint, kTexelSampler), v.uv.xy / v.uv.z);
    }
    if ((programVariant() & kPrDrawStreamImageSingle) != 0)
        texel = float4(0, 0, 0, texel.r);
    return targetColor(texel * halfColor(q.color));
}

// ---------------------------------------------------------------------------------------------------------------------
// Shapes: a rounded rectangle's coverage in closed form, whose corners are quarters of ellipses or square, at the
// pixel's area, at the pixel's point in the shape's local space. The encoder writes each shape's record
// (draw_records.h's PrDrawStreamShapeFrame and what follows it) with what its pixels derive from the plan's alike: the
// map from the segment's pixels into local space, whose x and y are local space's change across the pixels, and each
// shape's center, half size and radii within it.

// The signed distance of the point `p` from the edge of a rounded rectangle of center and half size `box` whose corner
// nearest `p` has the radii `r`, negative inside, and the direction in which it grows: from the ellipse of the corner
// whose quarter holds it, or from the nearer side.
float3 boxDistance(float4 box, float2 r, float2 p) {
    float2 q = p - box.xy;
    float2 side = float2(q.x < 0 ? -1.0 : 1.0, q.y < 0 ? -1.0 : 1.0);
    float2 a = abs(q);
    float2 u = (a - (box.zw - r)) / max(r, 1e-6);
    if (r.x > 0 && u.x > 0 && u.y > 0) {
        float g = length(u);
        float2 gradient = u / (g * r);
        float magnitude = max(length(gradient), 1e-6);
        return float3((g - 1) / magnitude, gradient / magnitude * side);
    }
    float2 d = a - box.zw;
    if (d.x > 0 && d.y > 0)
        return float3(length(d), normalize(d) * side);
    return d.x > d.y ? float3(d.x, side.x, 0) : float3(d.y, 0, side.y);
}

// The area of a pixel on the inner side of a line at the signed distance `d` from its center, positive inside, whose
// distance changes across the pixels' x and y by `g` (prDrawHalfPlaneArea).
float halfPlaneArea(float d, float2 g) {
    float u = max(abs(g.x), abs(g.y));
    float v = min(abs(g.x), abs(g.y));
    float m = abs(d);
    float reach = (u + v) / 2;
    if (!(m < reach))
        return d > 0 ? 1.0 : 0.0;
    if (m <= (u - v) / 2)
        return 0.5 + d / u;
    float t = reach - m;
    float corner = t * t / (2 * u * v);
    return d > 0 ? 1 - corner : corner;
}

// The area of a pixel within a band of half-width `half` about a line at the signed distance `d` from its center, whose
// distance changes across the pixels' x and y by `g`: the areas within each of its edges, less the whole pixel that
// they together cover.
float bandArea(float half, float d, float2 g) {
    return max(halfPlaneArea(half - d, g) + halfPlaneArea(half + d, g) - 1, 0.0);
}

// The part of the pixel on the inner side of the tangent line of a rounded rectangle's edge nearest the point, whose
// change across the pixels is `measure`.
float boxCoverage(float4 box, float2 r, float2 p, float4 measure) {
    float3 e = boxDistance(box, r, p);
    return halfPlaneArea(-e.x, float2(dot(e.yz, measure.xy), dot(e.yz, measure.zw)));
}

// The signed distance of `p` from the edge of a rounded rectangle, negative inside, and the direction in which it
// grows: the rectangle's, or that of the ellipse of the corner whose radii's box holds it. A corner's radii may reach
// past the rectangle's middle, but no corner's box meets another's (draw_gpu_segment.cpp's disjointCorners), so that at
// most one holds the point.
float3 roundedDistance(PrDrawStreamRounded s, float2 p) {
    float2 q = p - s.box.xy;
    float2 side = float2(q.x < 0 ? -1.0 : 1.0, q.y < 0 ? -1.0 : 1.0);
    float2 d = abs(q) - s.box.zw;
    float3 e = d.x > 0 && d.y > 0 ? float3(length(d), normalize(d) * side) :
        (d.x > d.y ? float3(d.x, side.x, 0) : float3(d.y, 0, side.y));
    float2 r = (float2)0;
    float2 corner = (float2)0;
    [ForceUnroll]
    for (uint k = 0; k < 4; ++k) {
        float2 c = float2(k == 1 || k == 2 ? 1.0 : -1.0, k >= 2 ? 1.0 : -1.0);
        float2 f = q * c - (s.box.zw - s.radii[k]);
        if (s.radii[k].x > 0 && f.x > 0 && f.y > 0) {
            r = s.radii[k];
            corner = c;
        }
    }
    if (!(r.x > 0))
        return e;
    float2 u = (q * corner - (s.box.zw - r)) / r;
    float g = length(u);
    float2 grow = u / (g * r);
    float magnitude = max(length(grow), 1e-6);
    float c = (g - 1) / magnitude;
    return c > e.x ? float3(c, grow / magnitude * corner) : e;
}

// The error function, within 5e-4 (Abramowitz and Stegun, 7.1.27), which a shadow's 8 bits do not see.
float4 erf4(float4 x) {
    float4 a = abs(x);
    float4 t = 1 + a * (0.278393 + a * (0.230389 + a * (0.000972 + a * 0.078108)));
    t *= t;
    return sign(x) * (1 - 1 / (t * t));
}

float erf1(float x) {
    return erf4(float4(x, 0, 0, 0)).x;
}

// Box: a shape of one radius at every corner, symmetric about its center along each axis, so that a point's coverage is
// that of its distances from the center, and each band of the corners' rows is as wide along x on each side.

// The mass of the rows of a blurred box's band of corners from `lo` to `hi` of local y at `q`, the point's distances
// from the box's center, within the Gaussian's reach: four rows, each of the band's width at its middle, whose mass
// along x is exact, and whose masses along y share their bounds.
float boxBand(PrDrawStreamBoxShadow s, float2 q, float lo, float hi) {
    float a = max(lo, q.y - s.blur.y);
    float b = min(hi, q.y + s.blur.y);
    if (!(b > a))
        return 0;
    float k = s.blur.x;
    float part = (b - a) * 0.25;
    float4 y = a + part * float4(0, 1, 2, 3);
    float4 below = erf4((y - q.y) * k);
    float4 above = float4(below.yzw, erf1((b - q.y) * k));
    float4 t = saturate((abs(y + part * 0.5) - s.blur.z) / s.radii.y);
    float4 width = s.shape.z - s.radii.x * (1 - sqrt(1 - t * t));
    float4 across = erf4((width - q.x) * k) + erf4((width + q.x) * k);
    return 0.25 * dot(above - below, across);
}

// The box blurred by a Gaussian at `p`: its straight middle's mass in closed form, as the product of its masses along x
// and y, and each band of its corners' rows (boxBand).
float boxBlurred(PrDrawStreamBoxShadow s, float2 p) {
    float2 q = abs(p - s.shape.xy);
    float middle = s.blur.z;
    float4 e = erf4(float4(s.shape.z - q.x, s.shape.z + q.x, middle - q.y, middle + q.y) * s.blur.x);
    float sum = 0.25 * (e.x + e.y) * (e.z + e.w);
    if (s.radii.y > 0)
        sum += boxBand(s, q, middle, s.shape.w) + boxBand(s, q, -s.shape.w, -middle);
    return saturate(sum);
}

// Rounded: a shadow whose shape's corners are quarters of ellipses of any radii, or square (PrDrawStreamRoundedShadow).

// How far a side's edge lies in from the rectangle's at height `y`, by its corner above (`upper`) and below (`lower`).
float roundedInset(PrDrawStreamRounded s, uint upper, uint lower, float y) {
    float top = s.box.y - s.box.w;
    float bottom = s.box.y + s.box.w;
    float inset = 0;
    float2 ru = s.radii[upper];
    if (ru.x > 0 && y < top + ru.y) {
        float v = 1 - (y - top) / ru.y;
        inset = ru.x * (1 - sqrt(saturate(1 - v * v)));
    }
    float2 rl = s.radii[lower];
    if (rl.x > 0 && y > bottom - rl.y) {
        float v = 1 - (bottom - y) / rl.y;
        inset = max(inset, rl.x * (1 - sqrt(saturate(1 - v * v))));
    }
    return inset;
}

// The shape blurred by a Gaussian at `p`: the mass of its straight middle along y in closed form, and of each band of
// its corners along y in four rows within the Gaussian's reach, each of the band's width at its middle, whose mass
// along x is exact. The rows share their bounds' masses along y.
float roundedBlurred(PrDrawStreamRoundedShadow s, float2 p) {
    float k = s.blur.x;
    float4 rect = float4(s.shape.box.xy - s.shape.box.zw, s.shape.box.xy + s.shape.box.zw);
    float4 e = erf4(float4(rect.z - p.x, p.x - rect.x, s.blur.w - p.y, p.y - s.blur.z) * k);
    float sum = s.blur.w > s.blur.z ? 0.25 * (e.x + e.y) * (e.z + e.w) : 0;
    float2 bands[2] = { float2(rect.y, s.blur.z), float2(s.blur.w, rect.w) };
    for (uint b = 0; b < 2; ++b) {
        float lo = max(bands[b].x, p.y - s.blur.y);
        float hi = min(bands[b].y, p.y + s.blur.y);
        if (!(hi > lo))
            continue;
        float part = (hi - lo) * 0.25;
        float4 y = lo + part * float4(0, 1, 2, 3);
        float4 below = erf4((y - p.y) * k);
        float4 above = float4(below.yzw, erf1((hi - p.y) * k));
        float4 t = y + part * 0.5;
        float4 left = rect.x + float4(roundedInset(s.shape, 0, 3, t.x), roundedInset(s.shape, 0, 3, t.y),
            roundedInset(s.shape, 0, 3, t.z), roundedInset(s.shape, 0, 3, t.w));
        float4 right = rect.z - float4(roundedInset(s.shape, 1, 2, t.x), roundedInset(s.shape, 1, 2, t.y),
            roundedInset(s.shape, 1, 2, t.z), roundedInset(s.shape, 1, 2, t.w));
        float4 across = erf4((right - p.x) * k) + erf4((p.x - left) * k);
        sum += 0.25 * dot(above - below, across);
    }
    return saturate(sum);
}

// ---------------------------------------------------------------------------------------------------------------------
// Gradients: the color of a ramp at a gradient's parameter, of the kind and extend of its form
// (PrDrawStreamRampRecord::form).

// Writes the gradient's parameter at the point `b` of brush space, before it extends (prDrawGradientParameter), from
// its record's parameters `g` and its form (PrDrawStreamRampRecord), to `t`. Returns false where it paints nothing:
// outside a radial gradient's cone. The encoder draws a gradient that paints nothing anywhere as transparent.
bool gradientParameter(uint form, float2 b, float g[6], out float t) {
    float2 start = float2(g[0], g[1]);
    t = 0;
    switch (form / PrDrawStreamGradientExtend_Count) {
    case PrDrawStreamGradient_Linear: {
        float2 d = b - start;
        t = dot(lerp(d, abs(d), g[4]), float2(g[2], g[3]));
        return true;
    }
    case PrDrawStreamGradient_Radial:
    case PrDrawStreamGradient_Focal: {
        // The larger t whose circle, of center start + t cd and radius r0 + t dr, holds `b` with a radius not below
        // zero: a root of a t^2 - 2 bb t + c.
        float r0 = g[2];
        float2 cd = float2(g[3], g[4]) - start;
        float dr = g[5] - r0;
        float2 pd = b - start;
        float bb = dot(pd, cd) + r0 * dr;
        float c = dot(pd, pd) - r0 * r0;
        if (form / PrDrawStreamGradientExtend_Count == PrDrawStreamGradient_Focal) {
            t = c / (2 * bb);
            return bb != 0 && r0 + t * dr >= 0;
        }
        float a = dot(cd, cd) - dr * dr;
        float discriminant = bb * bb - a * c;
        float root = sqrt(max(discriminant, 0.0));
        float t1 = (bb + root) / a;
        float t2 = (bb - root) / a;
        float larger = max(t1, t2);
        float smaller = min(t1, t2);
        t = r0 + larger * dr >= 0 ? larger : smaller;
        return discriminant >= 0 && r0 + t * dr >= 0;
    }
    default: {
        float2 d = b - start;
        float turn = (atan2(d.y, d.x) - g[2]) / (2 * 3.14159265358979);
        t = turn - floor(turn);
        return true;
    }
    }
}

// The parameter extended into [-1, 2] by Pad, which keeps a point before the start below 0 and one past the end above
// 1, or into [0, 1] by Repeat and Reflect (prDrawGradientExtend).
float extendedParameter(uint form, float t) {
    switch (form % PrDrawStreamGradientExtend_Count) {
    case PrDrawStreamGradientExtend_Repeat:
        return isinf(t) ? (t > 0 ? 1.0 : 0.0) : t - floor(t);
    case PrDrawStreamGradientExtend_Reflect: {
        if (isinf(t))
            return t > 0 ? 1.0 : 0.0;
        float m = t - 2 * floor(t / 2);
        return m > 1 ? 2 - m : m;
    }
    default: return clamp(t, -1.0, 2.0);
    }
}

// The color of the ramp at `t`, in [-1, 2], as every executor finds it (drawStreamRampColor): that of the piece that
// holds it among those of its cell of the ramp's table, at `place` in the buffer of ramps, interpolated in the piece.
float4 rampColor(uint segment, uint place, uint pieces, uint colors, float t) {
    const uint steps = kDrawGpuRampResolution;
    float at = t * float(steps);
    uint step = at > 0 ? (at < float(steps - 1) ? uint(at) : steps - 1) : 0;
    uint2 cell = rampLoad<uint2>(place * kDrawGpuRampBytes + (t < 0 ? steps : t > 1 ? steps + 1 : step) * 8);
    // The first piece of the cell's that `t` does not lie past (prDrawRampPieceAt).
    uint low = cell.x;
    uint high = cell.y;
    while (low < high) {
        uint middle = low + (high - low) / 2;
        float end = segmentLoad<DrawGpuRampPiece>(segment, pieces + middle * sizeof(DrawGpuRampPiece)).end;
        if (t > end || (t == end && t < 1))
            low = middle + 1;
        else
            high = middle;
    }
    DrawGpuRampPiece piece = segmentLoad<DrawGpuRampPiece>(segment, pieces + low * sizeof(DrawGpuRampPiece));
    uint first = colors + piece.first * 8;
    if (piece.count == 1)
        return halfColor(segmentLoad<uint2>(segment, first));
    float x = (t - piece.start) / (piece.end - piece.start) * float(piece.count - 1);
    float i = clamp(floor(x), 0.0, float(piece.count - 2));
    float f = clamp(x - i, 0.0, 1.0);
    uint k = first + uint(i) * 8;
    return lerp(halfColor(segmentLoad<uint2>(segment, k)), halfColor(segmentLoad<uint2>(segment, k + 8)), f);
}

// ---------------------------------------------------------------------------------------------------------------------
// Generic: its paint, times the color, times each of its covers' coverage (PrDrawStreamCoverRef), each of the kind that
// its data names.

// A field of Generic's and Read's variant (kPrDrawStreamVariantPaintShift): the kind plus one, or zero for variant
// zero.
uint variantField(uint shift, uint bits) {
    return (programVariant() >> shift) & ((1u << bits) - 1);
}

// An instance's paint's form, which a variant other than zero names.
uint paintFormOf(uint paint) {
    uint v = variantField(kPrDrawStreamVariantPaintShift, kPrDrawStreamVariantPaintBits);
    return v != 0 ? v - 1 : paint;
}

// A ramp's gradient (PrDrawStreamRampRecord::form), which a variant other than zero names.
uint gradientFormOf(uint form) {
    uint v = variantField(kPrDrawStreamVariantGradientShift, kPrDrawStreamVariantGradientBits);
    return v != 0 ? v - 1 : form;
}

// Cover `i`'s kind and flags (PrDrawStreamCoverRef::kind), whose kind, and whether a shadow is a box's, a variant other
// than zero names.
uint coverKindOf(uint i, uint kind) {
    uint bits = kPrDrawStreamVariantCoverBits;
    uint v = variantField(kPrDrawStreamVariantCoverShift + i * bits, bits);
    if (v == 0)
        return kind;
    kind &= ~(kPrDrawStreamCoverKind | kPrDrawStreamCoverBox);
    return v == kPrDrawStreamVariantBoxShadow ? kind | PrDrawStreamCover_Shadow | kPrDrawStreamCoverBox : kind | (v - 1);
}

struct GenericVary {
    float4 position : SV_Position;
    float2 pixel : PIXEL;                   // the point in the segment's pixels
    float3 paint : PAINT;                   // an Image or a View paint's point of its texture, or a Ramp's brush point
    nointerpolation uint2 place : PLACE;    // where the instance lies (Placed::place)
};

[shader("vertex")]
GenericVary vertexGeneric(uint corner : SV_VertexID, uint drawn : SV_InstanceID) {
    Placed p = instanceAt(drawn);
    PrDrawStreamInstanceQuad q = p.instance();
    int4 quad = instanceQuad(p, q);
    Corner c = Corner(p, quad.xy, quad.zw, corner);
    GenericVary v;
    v.position = c.position;
    v.pixel = c.at;
    v.place = p.place();
    // The point of an Image or a View paint's texture, as the Image program's vertices find it, so that a pixel reads
    // the texel that it reads there, or of a Ramp paint's brush space.
    v.paint = float3(0, 0, 1);
    uint form = paintFormOf(q.paint);
    uint record = p.part(DrawGpuSegmentPart_Shapes) + q.paintAt;
    uint2 texture;
    if (form == PrDrawStreamPaintForm_Image) {
        v.paint = samplePoint(p, segmentLoad<PrDrawStreamSampleRecord>(p.placement.segment, record), record, c.at, texture);
    } else if (form == PrDrawStreamPaintForm_Ramp) {
        v.paint = brushPoint(segmentLoad<PrDrawStreamRampRecord>(p.placement.segment, record), c.at);
    } else if (form == PrDrawStreamPaintForm_View) {
        PrDrawStreamViewRecord r = viewRecord(p, q.paintAt);
        v.paint = float3(viewPoint(p, r, c.at, texture), 1);
    }
    return v;
}

// The radius in pixels below which a corner's pixels are measured by quarters, whose tangents part from the curve a
// quarter as much.
static const float kTightCorner = 2;

// The radius of the curved corner whose box holds the point `q` from a rounded rectangle's center, the smaller of its
// two, or zero where none does.
float curvedRadius(PrDrawStreamRounded s, float2 q) {
    float radius = 0;
    [ForceUnroll]
    for (uint k = 0; k < 4; ++k) {
        float2 c = float2(k == 1 || k == 2 ? 1.0 : -1.0, k >= 2 ? 1.0 : -1.0);
        float2 f = q * c - (s.box.zw - s.radii[k]);
        if (s.radii[k].x > 0 && f.x > 0 && f.y > 0)
            radius = min(s.radii[k].x, s.radii[k].y);
    }
    return radius;
}

// A rounded rectangle's area at the point `p` of its local space, over a pixel whose change across its x and y is
// `measure`: within a curved corner's box, the area on the inner side of the tangent of the nearest edge; elsewhere,
// along the sides and at square corners, the product of the pixel's parts within the rectangle's band along each axis,
// which is exact for an upright rectangle, and along a side for one of any angle.
float roundedArea(PrDrawStreamRounded s, float2 p, float4 measure) {
    float2 q = p - s.box.xy;
    if (curvedRadius(s, q) > 0) {
        float3 e = roundedDistance(s, p);
        return halfPlaneArea(-e.x, float2(dot(e.yz, measure.xy), dot(e.yz, measure.zw)));
    }
    return bandArea(s.box.z, q.x, measure.xz) * bandArea(s.box.w, q.y, measure.yw);
}

// A rounded rectangle's coverage at the point `p` of its local space, whose change across the pixels is `measure`: the
// pixel's area within it (roundedArea), by quarters of the pixel within a corner of a radius below kTightCorner pixels,
// or whether its center is within it, if `aliased`.
float roundedCover(PrDrawStreamRounded s, float2 p, float4 measure, bool aliased) {
    if (aliased)
        return roundedDistance(s, p).x < 0 ? 1.0 : 0.0;
    float radius = curvedRadius(s, p - s.box.xy);
    float pixel = max(length(measure.xy), length(measure.zw));
    if (!(radius > 0 && radius < kTightCorner * pixel))
        return roundedArea(s, p, measure);
    float4 quarter = measure * 0.5;
    float sum = 0;
    [ForceUnroll]
    for (uint k = 0; k < 4; ++k) {
        float2 f = float2((k & 1u) != 0 ? 0.25 : -0.25, (k & 2u) != 0 ? 0.25 : -0.25);
        sum += roundedArea(s, p + measure.xy * f.x + measure.zw * f.y, quarter);
    }
    return sum * 0.25;
}

// A box shadow's coverage at the point `p` of its local space (prDrawPlanShadowCoverage), from its record at `at`: its
// shape, sharp or blurred, outside its caster, or for an inset shadow within its caster and outside the shape. Its
// caster's edge is left out where it crosses none of the instance's pixels.
float shadowCover(uint segment, uint at, uint kind, float2 p, float4 measure) {
    bool inset = (kind & kPrDrawStreamCoverInvert) != 0;
    float value;
    float cut = inset ? 1.0 : 0.0;
    if ((kind & kPrDrawStreamCoverBox) != 0) {
        PrDrawStreamBoxShadow s = segmentLoad<PrDrawStreamBoxShadow>(segment, at);
        value = s.blur.x > 0 ? boxBlurred(s, p) : boxCoverage(s.shape, s.radii, p, measure);
        if ((kind & kPrDrawStreamCoverUncut) == 0)
            cut = boxCoverage(s.caster, s.casterRadii, p, measure);
    } else {
        PrDrawStreamRoundedShadow s = segmentLoad<PrDrawStreamRoundedShadow>(segment, at);
        value = s.blur.x > 0 ? roundedBlurred(s, p) : roundedCover(s.shape, p, measure, false);
        if ((kind & kPrDrawStreamCoverUncut) == 0)
            cut = roundedCover(s.caster, p, measure, false);
    }
    return inset ? (1 - value) * cut : value * (1 - cut);
}

// A clip's wedge's coverage at the point `p` of its space, whose change across the pixels is `measure`
// (PrDrawPlanWedge): the part of the pixel on the positive side of the line of the quarter that holds its center, or
// all of it if the quarter reaches and keeps any of it.
float wedgeCover(PrDrawStreamWedge w, float2 p, float4 measure) {
    uint quarter = p.y < w.split.y ? (p.x < w.split.x ? 0u : 1u) : (p.x < w.split.x ? 3u : 2u);
    float3 line = float3(w.lines[quarter][0], w.lines[quarter][1], w.lines[quarter][2]);
    float kept = halfPlaneArea(dot(line.xy, p) + line.z, float2(dot(line.xy, measure.xy), dot(line.xy, measure.zw)));
    return ((w.reaching >> quarter) & 1u) != 0 && kept > 0 ? 1.0 : kept;
}

// A shape's coverage at the point `pixel` of the segment, by its record in the segment's shapes.
float shapeCover(Placed p, PrDrawStreamCoverRef c, float2 pixel) {
    uint segment = p.placement.segment;
    uint record = p.part(DrawGpuSegmentPart_Shapes) + c.source;
    PrDrawStreamShapeFrame frame = segmentLoad<PrDrawStreamShapeFrame>(segment, record);
    float2 local = frame.fromSurface[0] * pixel.x + frame.fromSurface[1] * pixel.y + frame.fromSurface[2];
    float4 measure = float4(frame.fromSurface[0], frame.fromSurface[1]);
    uint kind = c.kind & kPrDrawStreamCoverKind;
    uint at = record + sizeof(PrDrawStreamShapeFrame);
    if (kind == PrDrawStreamCover_Shadow)
        return shadowCover(segment, at, c.kind, local, measure);
    if (kind == PrDrawStreamCover_Wedge)
        return wedgeCover(segmentLoad<PrDrawStreamWedge>(segment, at), local, measure);
    bool aliased = (c.kind & kPrDrawStreamCoverAliased) != 0;
    float coverage = roundedCover(segmentLoad<PrDrawStreamRounded>(segment, at), local, measure, aliased);
    if (kind == PrDrawStreamCover_Ring) {
        PrDrawStreamRounded inner = segmentLoad<PrDrawStreamRounded>(segment, at + sizeof(PrDrawStreamRounded));
        coverage = saturate(coverage - roundedCover(inner, local, measure, aliased));
    }
    return (c.kind & kPrDrawStreamCoverInvert) != 0 ? 1 - coverage : coverage;
}

// The texel at `uv` of the texture of cover `i`, which a device of slots binds to the cover's slot.
float4 coverTexel(uint i, uint2 texture, float2 uv) {
    if (i == 0)
        return frameTexture(slotCoverage, textureAt(texture)).Sample(frameSampler(slotCoverage, kTexelSampler), uv);
    if (i == 1)
        return frameTexture(slotClip, textureAt(texture)).Sample(frameSampler(slotClip, kTexelSampler), uv);
    return frameTexture(slotMask, textureAt(texture)).Sample(frameSampler(slotMask, kTexelSampler), uv);
}

// Cover `i`'s coverage at the point `pixel` of the segment: none for none, a shape's, or a texel's, whose red holds it
// but for a view of color, whose alpha does. A view is transparent outside its box if `bounded`.
float coverAt(Placed p, PrDrawStreamCoverRef c, uint i, float2 pixel, bool bounded) {
    uint kind = c.kind & kPrDrawStreamCoverKind;
    if (kind == PrDrawStreamCover_None)
        return 1;
    if (kind < PrDrawStreamCover_Page)
        return shapeCover(p, c, pixel);
    uint2 texture;
    if (kind != PrDrawStreamCover_View) {
        float2 extent = coverExtent(p, c, i, texture);
        float t = coverTexel(i, texture, (pixel + float2(c.texel)) / extent).r;
        // An aliased path's cell covers the pixels that it covers at least half of.
        return (c.kind & kPrDrawStreamCoverAliased) != 0 ? (t >= 0.5 ? 1.0 : 0.0) : t;
    }
    uint view = p.slotViewAt(c.source);
    DrawGpuView w = frameLoad<DrawGpuView>(view);
    float2 at = pixel - float2(w.origin);
    float4 t = coverTexel(i, frameHandle(view + kDrawGpuViewTexture), (at + float2(w.at)) / float2(w.size));
    if (bounded && (any(at < 0) || any(at >= float2(w.extent))))
        return 0;
    return w.single != 0 ? t.r : t.a;
}

// A View paint's color at the point `pixel` of the segment, whose point of its view's texture is `uv` (GenericVary):
// its view's texel. A view of a surface alone is transparent outside its box if `beyond`, where a Read instance draws
// past it.
float4 viewColor(Placed p, PrDrawStreamInstanceQuad q, float2 pixel, float2 uv, bool beyond) {
    PrDrawStreamViewRecord r = viewRecord(p, q.paintAt);
    uint2 texture;
    viewPoint(p, r, pixel, texture);
    float4 t = frameTexture(slotPaint, textureAt(texture)).Sample(frameSampler(slotPaint, kTexelSampler), uv);
    DrawGpuView w = frameLoad<DrawGpuView>(texture.y - kDrawGpuViewTexture);
    if (beyond && (r.flags & kPrDrawStreamViewBounded) != 0) {
        float2 at = pixel + float2(r.shift - w.origin);
        if (any(at < 0) || any(at >= float2(w.extent)))
            t = (float4)0;
    }
    if (w.single != 0)
        t = float4(0, 0, 0, t.r);
    return t;
}

// A Ramp paint's homogeneous point of brush space at the point `at` of the segment's pixels.
float3 brushPoint(PrDrawStreamRampRecord g, float2 at) {
    float m[3][3] = g.toBrush.m;
    float3 h = float3(at, 1);
    return float3(dot(float3(m[0][0], m[0][1], m[0][2]), h), dot(float3(m[1][0], m[1][1], m[1][2]), h),
        dot(float3(m[2][0], m[2][1], m[2][2]), h));
}

// The paint's color at the point `pixel` of the segment, whose point of an Image or a View paint's texture, or of a
// Ramp paint's brush space, is `point` (GenericVary), by its kind (PrDrawStreamPaintForm).
float4 paintColor(Placed p, PrDrawStreamInstanceQuad q, float2 pixel, float3 point) {
    uint segment = p.placement.segment;
    switch (paintFormOf(q.paint)) {
    case PrDrawStreamPaintForm_Image: {
        uint record = p.part(DrawGpuSegmentPart_Shapes) + q.paintAt;
        PrDrawStreamSampleRecord s = segmentLoad<PrDrawStreamSampleRecord>(segment, record);
        uint2 texture;
        samplePoint(p, s, record, pixel, texture);
        return sampleImage(frameTexture(slotPaint, textureAt(texture)), s, point.xy / point.z);
    }
    case PrDrawStreamPaintForm_View: return viewColor(p, q, pixel, point.xy, false);
    case PrDrawStreamPaintForm_Ramp: {
        PrDrawStreamRampRecord g =
            segmentLoad<PrDrawStreamRampRecord>(segment, p.part(DrawGpuSegmentPart_Shapes) + q.paintAt);
        float t;
        uint gradient = gradientFormOf(g.form);
        if (!gradientParameter(gradient, point.xy / point.z, g.gradient, t))
            return (float4)0;
        return rampColor(segment, g.ramp, p.part(DrawGpuSegmentPart_RampPieces) + g.pieces * sizeof(DrawGpuRampPiece),
            p.part(DrawGpuSegmentPart_RampColors), extendedParameter(gradient, t));
    }
    default: return (float4)1;
    }
}

[shader("fragment")]
float4 drawGeneric(GenericVary v) : SV_Target {
    Placed p = placedAt(v.place);
    PrDrawStreamInstanceQuad q = p.instance();
    float4 color = halfColor(q.color) * paintColor(p, q, v.pixel, v.paint);
    [ForceUnroll]
    for (uint i = 0; i < kPrDrawStreamCovers; ++i) {
        PrDrawStreamCoverRef c = q.covers[i];
        c.kind = coverKindOf(i, c.kind);
        color *= coverAt(p, c, i, v.pixel, false);
    }
    return targetColor(color);
}

// ---------------------------------------------------------------------------------------------------------------------
// Tiles: the coverage at each pixel of a cell of a segment's coverage texture, which the executor renders once, before
// any draw reads it: of a tile of a path's segments under either rule, or the coverage that the encoder computed
// (PrDrawStreamCellFactor). Every coverage that no program computes arrives as a path's tiles or as such coverage:
// paths, and the shapes and clips that the encoder lowers to them.

struct TileVary {
    float4 position : SV_Position;
    float2 local : LOCAL;                   // the point in the tile, from its top left
    nointerpolation uint cell : CELL;       // the cell's byte offset in the segment's buffer
};

// The byte offset of the segment's part `p` in its buffer: the Tiles program draws one segment's cells.
uint tilesPart(uint p) {
    return draw.parts[p >> 2][p & 3];
}

// The part of the pixel from `px` to px + 1 that lies right of a segment that crosses its row from x = `xa` to `xb`,
// averaged along the row. The parts of the span left of the pixel and within it are measured apart, so that a nearly
// vertical segment keeps its precision.
float rightOf(float xa, float xb, float px) {
    float lo = min(xa, xb);
    float hi = max(xa, xb);
    float width = hi - lo;
    if (!(width > 1e-6))
        return clamp(px + 1 - (lo + hi) * 0.5, 0.0, 1.0);
    float left = max(min(hi, px) - lo, 0.0);
    float a = clamp(lo, px, px + 1);
    float b = clamp(hi, px, px + 1);
    return (left + (b - a) * (px + 1 - (a + b) * 0.5)) / width;
}

// A tile's coverage at the pixel `pixel` from its top left, by its record at `at` floats in the segment's tiles: its
// segments' count, the winding at the left of each row, then each segment's x0, y0, x1, y1 from the tile's top left. A
// pixel's winding is its row's, plus what each segment that crosses the row adds by the part of the pixel right of it.
float tileCoverage(uint at, uint height, int2 pixel, bool evenOdd) {
    uint tile = tilesPart(DrawGpuSegmentPart_Tiles) + at * 4;
    // The encoder writes the coverage of denser tiles itself.
    uint count = min(uint(segmentLoad<float>(draw.segment, tile)), kPrDrawStreamTileMaxSegments);
    float winding = segmentLoad<float>(draw.segment, tile + 4 + uint(pixel.y) * 4);
    float px = float(pixel.x);
    float row = float(pixel.y);
    uint s = tile + 4 + height * 4;
    for (uint i = 0; i < count; ++i, s += 16) {
        float4 g = segmentLoad<float4>(draw.segment, s);
        float y0 = max(min(g.y, g.w), row);
        float y1 = min(max(g.y, g.w), row + 1);
        if (y1 <= y0)
            continue;
        float slope = (g.z - g.x) / (g.w - g.y);
        winding += sign(g.w - g.y) * (y1 - y0) * rightOf(g.x + (y0 - g.y) * slope, g.x + (y1 - g.y) * slope, px);
    }
    float magnitude = abs(winding);
    if (evenOdd) {
        magnitude -= 2 * floor(magnitude / 2);
        return magnitude > 1 ? 2 - magnitude : magnitude;
    }
    return min(magnitude, 1.0);
}

[shader("vertex")]
TileVary vertexTiles(uint corner : SV_VertexID, uint drawn : SV_InstanceID) {
    uint at = tilesPart(DrawGpuSegmentPart_Cells) + draw.first + drawn * sizeof(PrDrawStreamTileCell);
    PrDrawStreamTileCell cell = segmentLoad<PrDrawStreamTileCell>(draw.segment, at);
    float2 local = float2(int2((corner & 1) != 0 ? kPrDrawStreamTileSide : 0,
        (corner & 2) != 0 ? cell.shape & kPrDrawStreamTileHeight : 0));
    float2 q = float2(cell.at) + local;
    TileVary v;
    v.position = float4(q.x / draw.into.z * 2 - 1, 1 - q.y / draw.into.w * 2, 0, 1);
    v.local = local;
    v.cell = at;
    return v;
}

[shader("fragment")]
float4 drawTiles(TileVary v) : SV_Target {
    PrDrawStreamTileCell cell = segmentLoad<PrDrawStreamTileCell>(draw.segment, v.cell);
    int2 pixel = int2(floor(v.local));
    uint kind = cell.shape >> kPrDrawStreamTileKindShift;
    if (kind == PrDrawStreamCellFactor_Dense) {
        return (float4)segmentLoad<float>(draw.segment,
            tilesPart(DrawGpuSegmentPart_Tiles) + (cell.first + uint(pixel.y) * kPrDrawStreamTileSide + uint(pixel.x)) * 4);
    }
    bool evenOdd = kind == PrDrawStreamCellFactor_EvenOdd;
    return (float4)tileCoverage(cell.first, cell.shape & kPrDrawStreamTileHeight, pixel, evenOdd);
}

// ---------------------------------------------------------------------------------------------------------------------
// Steps: a pass of filter steps (pr/draw_plan.h), at most one head, which reads its input at other pixels than its own,
// then steps that read their inputs at the pixel alone, each the result of the step before among them. Its pipeline is
// specialized by the kind of its head (DrawGpuStepHead), so that a pass computes only its head's work; the tail's steps
// are data that the pass's records hold, which each pixel applies in order.

static const float3 kLuminance = float3(kDrawGpuLuminanceRed, kDrawGpuLuminanceGreen, kDrawGpuLuminanceBlue);

DrawGpuView frameView(uint index) {
    return frameLoad<DrawGpuView>(framePart(DrawGpuFramePart_Views) + index * sizeof(DrawGpuView));
}

DrawGpuStep frameStep(uint index) {
    return frameLoad<DrawGpuStep>(framePart(DrawGpuFramePart_Steps) + index * sizeof(DrawGpuStep));
}

float stepData(uint index) {
    return frameLoad<float>(framePart(DrawGpuFramePart_StepData) + index * 4);
}

float copysignOf(float m, float s) {
    return asfloat((asuint(m) & 0x7fffffffu) | (asuint(s) & 0x80000000u));
}

float linearOf(float c) {
    float m = abs(c);
    return copysignOf(m <= 0.04045 ? m / 12.92 : pow((m + 0.055) / 1.055, 2.4), c);
}

float encodedOf(float c) {
    float m = abs(c);
    return copysignOf(m <= 0.0031308 ? m * 12.92 : 1.055 * pow(m, 1 / 2.4) - 0.055, c);
}

float4 toLinear(float4 c) {
    if (!(c.a > 0))
        return c;
    float3 s = c.rgb / c.a;
    return float4(float3(linearOf(s.r), linearOf(s.g), linearOf(s.b)) * c.a, c.a);
}

float4 toEncoded(float4 c) {
    if (!(c.a > 0))
        return c;
    float3 s = c.rgb / c.a;
    return float4(float3(encodedOf(s.r), encodedOf(s.g), encodedOf(s.b)) * c.a, c.a);
}

float4 straightOf(float4 c) {
    float a = saturate(c.a);
    return float4(a > 0 ? saturate(c.rgb / a) : (float3)0, a);
}

float4 premultipliedOf(float4 s) {
    float a = saturate(s.a);
    return float4(saturate(s.rgb) * a, a);
}

float blendChannel(uint mode, float b, float s) {
    switch (mode) {
    case PrDrawBlendMode_Multiply: return b * s;
    case PrDrawBlendMode_Screen: return b + s - b * s;
    case PrDrawBlendMode_Overlay: return b <= 0.5 ? s * 2 * b : s + (2 * b - 1) - s * (2 * b - 1);
    case PrDrawBlendMode_Darken: return min(b, s);
    case PrDrawBlendMode_Lighten: return max(b, s);
    case PrDrawBlendMode_ColorDodge: return b <= 0 ? 0 : (s >= 1 ? 1 : min(1.0, b / (1 - s)));
    case PrDrawBlendMode_ColorBurn: return b >= 1 ? 1 : (s <= 0 ? 0 : 1 - min(1.0, (1 - b) / s));
    case PrDrawBlendMode_HardLight: return s <= 0.5 ? b * 2 * s : b + (2 * s - 1) - b * (2 * s - 1);
    case PrDrawBlendMode_SoftLight: {
        if (s <= 0.5)
            return b - (1 - 2 * s) * b * (1 - b);
        float d = b <= 0.25 ? ((16 * b - 12) * b + 4) * b : sqrt(b);
        return b + (2 * s - 1) * (d - b);
    }
    case PrDrawBlendMode_Difference: return abs(b - s);
    case PrDrawBlendMode_Exclusion: return b + s - 2 * b * s;
    case PrDrawBlendMode_HardMix: return b + s >= 1 ? 1 : 0;
    default: return s;
    }
}

float lum(float3 c) {
    return 0.3 * c.r + 0.59 * c.g + 0.11 * c.b;
}

float3 clipColor(float3 c) {
    float l = lum(c);
    float n = min(c.r, min(c.g, c.b));
    float x = max(c.r, max(c.g, c.b));
    if (n < 0 && l - n > 0)
        c = l + (c - l) * l / (l - n);
    if (x > 1 && x - l > 0)
        c = l + (c - l) * (1 - l) / (x - l);
    return c;
}

float3 setLum(float3 c, float l) {
    return clipColor(c + (l - lum(c)));
}

float sat(float3 c) {
    return max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));
}

float3 setSat(float3 c, float s) {
    float low = min(c.r, min(c.g, c.b));
    float high = max(c.r, max(c.g, c.b));
    return high > low ? (c - low) * s / (high - low) : (float3)0;
}

float3 blendColor(uint mode, float3 b, float3 s) {
    switch (mode) {
    case PrDrawBlendMode_Hue: return setLum(setSat(s, sat(b)), lum(b));
    case PrDrawBlendMode_Saturation: return setLum(setSat(b, sat(s)), lum(b));
    case PrDrawBlendMode_Color: return setLum(s, lum(b));
    case PrDrawBlendMode_Luminosity: return setLum(b, lum(s));
    default: return float3(blendChannel(mode, b.r, s.r), blendChannel(mode, b.g, s.g), blendChannel(mode, b.b, s.b));
    }
}

// The source `s` composited onto the destination `d` by the operator `op` after the blend mode `mode`.
float4 composite(float4 s, float4 d, uint op, uint mode) {
    if (mode != PrDrawBlendMode_Normal && s.a > 0) {
        float3 cs = s.rgb / s.a;
        float3 cb = d.a > 0 ? d.rgb / d.a : (float3)0;
        float3 mixed = saturate(blendColor(mode, cb, cs));
        s.rgb = ((1 - d.a) * cs + d.a * mixed) * s.a;
    }
    if (op == PrDrawComposite_PlusLighter)
        return min((float4)1, s + d);
    if (op == PrDrawComposite_PlusDarker) {
        float alpha = min(1.0, s.a + d.a);
        return float4(max((float3)0, alpha - (s.a - s.rgb) - (d.a - d.rgb)), alpha);
    }
    float fa = 1;
    float fb = 1 - s.a;
    switch (op) {
    case PrDrawComposite_Clear: fa = 0; fb = 0; break;
    case PrDrawComposite_Copy: fa = 1; fb = 0; break;
    case PrDrawComposite_SourceIn: fa = d.a; fb = 0; break;
    case PrDrawComposite_SourceOut: fa = 1 - d.a; fb = 0; break;
    case PrDrawComposite_SourceAtop: fa = d.a; fb = 1 - s.a; break;
    case PrDrawComposite_DestinationOver: fa = 1 - d.a; fb = 1; break;
    case PrDrawComposite_DestinationIn: fa = 0; fb = s.a; break;
    case PrDrawComposite_DestinationOut: fa = 0; fb = 1 - s.a; break;
    case PrDrawComposite_DestinationAtop: fa = 1 - d.a; fb = s.a; break;
    case PrDrawComposite_Xor: fa = 1 - d.a; fb = 1 - s.a; break;
    case PrDrawComposite_Lighter: fa = 1; fb = 1; break;
    default: break;
    }
    return s * fa + d * fb;
}

// A view's own pixel at a pixel of its space, transparent outside its box; a surface of one channel holds alpha.
float4 viewTexel(DrawGpuView v, Texture2D<float4> t, int2 pixel) {
    int2 at = pixel - v.origin;
    if (any(at < 0) || any(at >= int2(v.extent)))
        return (float4)0;
    float4 c = t.Load(int3(at + v.at, 0));
    return v.single != 0 ? float4(0, 0, 0, c.r) : c;
}

// A view's pixel, over the view under it, whose own under is its color, or over its color.
float4 viewAt(DrawGpuView v, Texture2D<float4> own, Texture2D<float4> under, int2 pixel) {
    float4 c = viewTexel(v, own, pixel);
    if (v.under == 0)
        return c + (1 - c.a) * halfColor(v.color);
    DrawGpuView u = frameView(v.under - 1);
    float4 below = viewTexel(u, under, pixel);
    below += (1 - below.a) * halfColor(u.color);
    return c + (1 - c.a) * below;
}

uint underTexture(DrawGpuView v) {
    return v.under != 0 ? frameView(v.under - 1).texture : v.texture;
}

#define frameViewAt(slot, v, pixel) \
    viewAt((v), frameTexture(slot, (v).texture), frameTexture(slot##Under, underTexture(v)), (pixel))

// A step's input `which` at a pixel: its view there, or transparency for none. A device of slots binds the view of each
// input to the pair of slots of its place (DrawGpuStep::slots).
float4 stepInput(DrawGpuStep s, uint which, int2 p) {
    uint view = s.inputs[which];
    if (view == 0)
        return (float4)0;
    DrawGpuView v = frameView(view - 1);
#if defined(PR_DRAW_GPU_SLOTS)
    uint slot = (s.slots >> (2 * which)) & 3;
    if (slot == 1)
        return frameViewAt(slotClip, v, p);
    if (slot == 2)
        return frameViewAt(slotMask, v, p);
#endif
    return frameViewAt(slotPaint, v, p);
}

// The input that a head reads at other pixels than its own: a view of one surface over transparency, whose texture
// holds at least one transparent texel around the view's box (the executor's gutter), which a read clamps to, so that
// past the box it reads transparency.
struct HeadInput {
    Texture2D<float4> texture;
    SamplerState sampler;
    int2 lo;                        // the gutter's first and last texels, in the pixels of the surface's space
    int2 hi;
    int2 shift;                     // from a pixel to its texel
    float2 scale;                   // from a texel to the texture's coordinates
    bool single;
};

// Input `Which`, 0 or 1, of a head, which a device of slots binds to the pair of slots of its place.
HeadInput headInput<let Which : uint>(DrawGpuStep s) {
    DrawGpuView v = frameView(s.inputs[Which] - 1);
    HeadInput input;
    if (Which == 0) {
        input.texture = frameTexture(slotPaint, v.texture);
        input.sampler = frameSampler(slotPaint, kDrawGpuStepSampler);
    } else {
        input.texture = frameTexture(slotClip, v.texture);
        input.sampler = frameSampler(slotClip, kDrawGpuStepSampler);
    }
    input.lo = v.origin - 1;
    input.hi = v.origin + int2(v.extent);
    input.shift = v.at - v.origin;
    input.scale = 1 / float2(v.size);
    input.single = v.single != 0;
    return input;
}

float4 headOf(HeadInput input, float4 c) {
    return input.single ? float4(0, 0, 0, c.r) : c;
}

// The input's pixel, transparent outside its box.
float4 headTexel(HeadInput input, int2 p) {
    return headOf(input, input.texture.Load(int3(clamp(p, input.lo, input.hi) + input.shift, 0)));
}

// The input read bilinearly between its pixel centers at `at`, transparent outside its box.
float4 headSample(HeadInput input, float2 at) {
    float2 c = clamp(at, float2(input.lo) + 0.5, float2(input.hi) + 0.5);
    return headOf(input, input.texture.SampleLevel(input.sampler, (c + float2(input.shift)) * input.scale, 0));
}

int wrapped(int x, int n) {
    return x >= 0 ? x % n : n - 1 - (-1 - x) % n;
}

// The index that a step reads for `i` along an axis whose rectangle spans [lo, hi), by the PrImageEdgeMode, or false
// for none.
bool edgeIndex(int i, int lo, int hi, uint edge, inout int result) {
    if (i >= lo && i < hi) {
        result = i;
    } else if (edge == PrImageEdgeMode_Duplicate) {
        result = i < lo ? lo : hi - 1;
    } else if (edge == PrImageEdgeMode_Wrap) {
        result = lo + wrapped(i - lo, hi - lo);
    } else if (edge == PrImageEdgeMode_Mirror) {
        int period = (hi - lo) * 2;
        int at = wrapped(i - lo, period);
        result = lo + (at < hi - lo ? at : period - 1 - at);
    } else {
        return false;
    }
    return true;
}

// A blur along an axis: its kernel in the step's data is its radius, then the weights of its taps from the center out.
// Each pair of taps is one bilinear read at the point between them that weighs them as the kernel does.
float4 blurHead(DrawGpuStep f, int2 p) {
    HeadInput input = headInput<0>(f);
    float2 axis = f.op == PrDrawStepOp_BlurX ? float2(1, 0) : float2(0, 1);
    float2 center = float2(p) + 0.5;
    if (f.dataCount == 0 || !(stepData(f.data) > 0))
        return headSample(input, center);
    int radius = int(stepData(f.data));
    uint weights = f.data + 1;
    float4 sum = headSample(input, center) * stepData(weights);
    for (int k = 0; k < (radius + 1) / 2; ++k) {
        float near = stepData(weights + uint(2 * k + 1));
        float far = 2 * k + 2 <= radius ? stepData(weights + uint(2 * k + 2)) : 0;
        float weight = near + far;
        float offset = float(2 * k + 1) + (weight > 0 ? far / weight : 0);
        sum += (headSample(input, center - axis * offset) + headSample(input, center + axis * offset)) * weight;
    }
    return sum;
}

// A halving along the axes that halve: the four taps 1, 3, 3, 1 of each are two bilinear reads, but where a tap lies
// beyond the rectangle values[2..5] past which the input extends by the edge mode values[6], each tap reads the texel
// that the mode maps it to.
float4 reduceHead(DrawGpuStep f, int2 p) {
    HeadInput input = headInput<0>(f);
    bool2 halves = bool2(f.values[0] != 0, f.values[1] != 0);
    uint edge = uint(f.values[6]);
    int2 first = int2(halves.x ? p.x * 2 - 1 : p.x, halves.y ? p.y * 2 - 1 : p.y);
    int2 last = int2(halves.x ? p.x * 2 + 2 : p.x, halves.y ? p.y * 2 + 2 : p.y);
    int2 lo = int2(int(f.values[2]), int(f.values[3]));
    int2 hi = int2(int(f.values[4]), int(f.values[5]));
    if (edge != PrImageEdgeMode_None && any(first < lo || last >= hi)) {
        const float weights[4] = {0.125, 0.375, 0.375, 0.125};
        float4 sum = (float4)0;
        for (int j = 0; j < (halves.y ? 4 : 1); ++j) {
            int y = 0;
            if (!edgeIndex(first.y + j, lo.y, hi.y, edge, y))
                continue;
            for (int i = 0; i < (halves.x ? 4 : 1); ++i) {
                int x = 0;
                if (edgeIndex(first.x + i, lo.x, hi.x, edge, x))
                    sum += headTexel(input, int2(x, y)) * (halves.x ? weights[i] : 1.0) * (halves.y ? weights[j] : 1.0);
            }
        }
        return sum;
    }
    float2 a = float2(halves.x ? float(p.x * 2) + 0.25 : float(p.x) + 0.5,
        halves.y ? float(p.y * 2) + 0.25 : float(p.y) + 0.5);
    float2 b = float2(halves.x ? a.x + 1.5 : a.x, halves.y ? a.y + 1.5 : a.y);
    float4 near = headSample(input, a) + (halves.x ? headSample(input, float2(b.x, a.y)) : (float4)0);
    float4 far = halves.y ? headSample(input, float2(a.x, b.y)) + (halves.x ? headSample(input, b) : (float4)0) :
        (float4)0;
    return (near + far) / ((halves.x ? 2.0 : 1.0) * (halves.y ? 2.0 : 1.0));
}

// An offset: the input read at the pixel moved back by values[0..1]. A shadow: input 1's alpha, read at the pixel moved
// back by values[0..1] and scaled down by values[7..8], times the straight color values[2..5]: beneath input 0, atop it
// if values[6] is nonzero, or without it if values[9] is.
float4 offsetHead(DrawGpuStep f, int2 p) {
    if (f.op != PrDrawStepOp_Shadow)
        return headSample(headInput<0>(f), float2(p) + 0.5 - float2(f.values[0], f.values[1]));
    float2 at = (float2(p) + 0.5 - float2(f.values[0], f.values[1])) / float2(f.values[7], f.values[8]);
    float shade = saturate(headSample(headInput<1>(f), at).a) * f.values[5];
    float4 shadow = float4(float3(f.values[2], f.values[3], f.values[4]) * shade, shade);
    bool alone = f.values[9] != 0;
    float4 source = stepInput(f, 0, p);
    if (f.values[6] != 0)
        return shadow * source.a + (alone ? (float4)0 : source * (1 - shadow.a));
    return alone ? shadow : source + shadow * (1 - source.a);
}

// Dilates or erodes along an axis: the extreme of the taps within values[0] taps of the pixel, each values[2] pixels
// apart. The executor runs a wide radius as taps three at a time, ever further apart.
float4 morphologyHead(DrawGpuStep f, int2 p) {
    int2 axis = f.op == PrDrawStepOp_MorphologyX ? int2(1, 0) : int2(0, 1);
    int radius = int(f.values[0]);
    int stride = max(int(f.values[2]), 1);
    bool dilate = f.values[1] != 0;
    float4 best = (dilate ? 0.0 : 1.0).xxxx;
    HeadInput input = headInput<0>(f);
    for (int k = -radius; k <= radius; ++k) {
        float4 v = headTexel(input, p + axis * (k * stride));
        best = dilate ? max(best, v) : min(best, v);
    }
    return best;
}

float4 convolutionHead(DrawGpuStep f, int2 p) {
    uint d = f.data;
    uint columns = uint(f.values[0]);
    uint rows = uint(f.values[1]);
    float divisor = f.values[2];
    if (divisor == 0) {
        for (uint i = 0; i < columns * rows; ++i)
            divisor += stepData(d + i);
        if (divisor == 0)
            divisor = 1;
    }
    bool preserve = f.values[6] != 0;
    HeadInput input = headInput<0>(f);
    float4 sum = (float4)0;
    for (uint j = 0; j < rows; ++j) {
        for (uint i = 0; i < columns; ++i) {
            int2 q = p - int2(int(f.values[4]), int(f.values[5])) + int2(int(i), int(j));
            float weight = stepData(d + (rows - 1 - j) * columns + (columns - 1 - i));
            float4 v = headTexel(input, q);
            sum += (preserve ? straightOf(v) : v) * weight;
        }
    }
    float bias = f.values[3];
    if (preserve)
        return premultipliedOf(float4(sum.rgb / divisor + bias, headTexel(input, p).a));
    float alpha = saturate(sum.a / divisor + bias);
    return float4(clamp(sum.rgb / divisor + bias, 0.0, alpha), alpha);
}

float4 displacementHead(DrawGpuStep f, int2 p) {
    float4 m = straightOf(stepInput(f, 1, p));
    float x = float(p.x) + f.values[0] * (m[uint(f.values[2])] - 0.5);
    float y = float(p.y) + f.values[1] * (m[uint(f.values[3])] - 0.5);
    return headTexel(headInput<0>(f), int2(floor(float2(x, y) + 0.5)));
}

// Input 0 extended beyond the rectangle values[0..3] by the edge mode values[4].
float4 padHead(DrawGpuStep f, int2 p) {
    int2 lo = int2(int(f.values[0]), int(f.values[1]));
    int2 hi = int2(int(f.values[2]), int(f.values[3]));
    uint edge = uint(f.values[4]);
    int2 q = p;
    if (any(hi <= lo) || !edgeIndex(p.x, lo.x, hi.x, edge, q.x) || !edgeIndex(p.y, lo.y, hi.y, edge, q.y))
        return (float4)0;
    return headTexel(headInput<0>(f), q);
}

float noise2(uint d, uint channel, float vx, float vy, bool stitch, int4 s) {
    uint lattice = d + 15;
    uint gradients = d + 15 + 514;
    float t = vx + 4096;
    int bx0 = int(t);
    int bx1 = bx0 + 1;
    float rx0 = t - float(int(t));
    float rx1 = rx0 - 1;
    t = vy + 4096;
    int by0 = int(t);
    int by1 = by0 + 1;
    float ry0 = t - float(int(t));
    float ry1 = ry0 - 1;
    if (stitch) {
        if (bx0 >= s.z) bx0 -= s.x;
        if (bx1 >= s.z) bx1 -= s.x;
        if (by0 >= s.w) by0 -= s.y;
        if (by1 >= s.w) by1 -= s.y;
    }
    bx0 &= 255;
    bx1 &= 255;
    by0 &= 255;
    by1 &= 255;
    int i = int(stepData(lattice + bx0));
    int j = int(stepData(lattice + bx1));
    int b00 = int(stepData(lattice + i + by0));
    int b10 = int(stepData(lattice + j + by0));
    int b01 = int(stepData(lattice + i + by1));
    int b11 = int(stepData(lattice + j + by1));
    float sx = rx0 * rx0 * (3 - 2 * rx0);
    float sy = ry0 * ry0 * (3 - 2 * ry0);
    uint g = gradients + channel * 514 * 2;
    float u = rx0 * stepData(g + b00 * 2) + ry0 * stepData(g + b00 * 2 + 1);
    float v = rx1 * stepData(g + b10 * 2) + ry0 * stepData(g + b10 * 2 + 1);
    float a = u + sx * (v - u);
    u = rx0 * stepData(g + b01 * 2) + ry1 * stepData(g + b01 * 2 + 1);
    v = rx1 * stepData(g + b11 * 2) + ry1 * stepData(g + b11 * 2 + 1);
    float b = u + sx * (v - u);
    return a + sy * (b - a);
}

float4 turbulenceHead(DrawGpuStep f, int2 pixel) {
    uint d = f.data;
    float2 at = float2(pixel);
    float2 p = float2(stepData(d) * at.x + stepData(d + 2) * at.y + stepData(d + 4),
        stepData(d + 1) * at.x + stepData(d + 3) * at.y + stepData(d + 5));
    float2 frequency = float2(stepData(d + 6), stepData(d + 7));
    uint octaves = uint(stepData(d + 8));
    bool fractal = stepData(d + 9) != 0;
    bool stitching = stepData(d + 10) != 0;
    int4 s = (int4)0;
    if (stitching) {
        float tileWidth = stepData(d + 13) - stepData(d + 11);
        float tileHeight = stepData(d + 14) - stepData(d + 12);
        if (frequency.x != 0 && tileWidth > 0) {
            float low = floor(tileWidth * frequency.x) / tileWidth;
            float high = ceil(tileWidth * frequency.x) / tileWidth;
            frequency.x = low > 0 && frequency.x / low < high / frequency.x ? low : high;
        }
        if (frequency.y != 0 && tileHeight > 0) {
            float low = floor(tileHeight * frequency.y) / tileHeight;
            float high = ceil(tileHeight * frequency.y) / tileHeight;
            frequency.y = low > 0 && frequency.y / low < high / frequency.y ? low : high;
        }
        s.x = int(tileWidth * frequency.x + 0.5);
        s.z = int(stepData(d + 11) * frequency.x + 4096 + float(s.x));
        s.y = int(tileHeight * frequency.y + 0.5);
        s.w = int(stepData(d + 12) * frequency.y + 4096 + float(s.y));
    }
    float4 result;
    for (uint channel = 0; channel < 4; ++channel) {
        float sum = 0;
        float vx = p.x * frequency.x;
        float vy = p.y * frequency.y;
        float ratio = 1;
        int4 st = s;
        for (uint octave = 0; octave < octaves; ++octave) {
            float value = noise2(d, channel, vx, vy, stitching, st);
            sum += (fractal ? value : abs(value)) / ratio;
            vx *= 2;
            vy *= 2;
            ratio *= 2;
            st.x *= 2;
            st.z = 2 * st.z - 4096;
            st.y *= 2;
            st.w = 2 * st.w - 4096;
        }
        result[channel] = fractal ? (sum + 1) / 2 : sum;
    }
    return premultipliedOf(result);
}

// The input's alpha at a pixel, or at the nearest pixel of its box outside it.
float edgeAlpha(HeadInput input, int x, int y) {
    return headTexel(input, clamp(int2(x, y), input.lo + 1, input.hi - 1)).a;
}

float4 lightingHead(DrawGpuStep step, int2 p) {
    uint d = step.data;
    bool specular = stepData(d) != 0;
    float surface = stepData(d + 1);
    float strength = stepData(d + 2);
    float exponent = stepData(d + 3);
    float3 color = float3(stepData(d + 4), stepData(d + 5), stepData(d + 6));
    uint kind = uint(stepData(d + 7));
    int x = p.x;
    int y = p.y;
    HeadInput f = headInput<0>(step);
    float2 scale = float2(stepData(d + 18), stepData(d + 19));
    float nx = -surface * scale.x / 4 *
        ((edgeAlpha(f, x + 1, y - 1) + 2 * edgeAlpha(f, x + 1, y) + edgeAlpha(f, x + 1, y + 1)) -
            (edgeAlpha(f, x - 1, y - 1) + 2 * edgeAlpha(f, x - 1, y) + edgeAlpha(f, x - 1, y + 1)));
    float ny = -surface * scale.y / 4 *
        ((edgeAlpha(f, x - 1, y + 1) + 2 * edgeAlpha(f, x, y + 1) + edgeAlpha(f, x + 1, y + 1)) -
            (edgeAlpha(f, x - 1, y - 1) + 2 * edgeAlpha(f, x, y - 1) + edgeAlpha(f, x + 1, y - 1)));
    float3 n = normalize(float3(nx, ny, 1));
    float3 light = float3(stepData(d + 10), stepData(d + 11), stepData(d + 12));
    float3 aim = float3(stepData(d + 13), stepData(d + 14), stepData(d + 15));
    float z = surface * edgeAlpha(f, x, y);
    float3 l;
    if (kind == PrDrawLightKind_Distant) {
        float azimuth = stepData(d + 8);
        float elevation = stepData(d + 9);
        l = float3(cos(azimuth) * cos(elevation), sin(azimuth) * cos(elevation), sin(elevation));
    } else {
        l = float3((light.xy - float2(float(x), float(y))) / scale, light.z - z);
        float span = sqrt(dot(l, l));
        l = span > 0 ? l / span : (float3)0;
        if (kind == PrDrawLightKind_Spot) {
            float3 spot = float3((aim.xy - light.xy) / scale, aim.z - light.z);
            spot /= sqrt(dot(spot, spot));
            float along = -dot(l, spot);
            color *= along < stepData(d + 17) ? 0 : pow(max(along, 0.0), stepData(d + 16));
        }
    }
    if (specular) {
        float3 h = l + float3(0, 0, 1);
        float hLength = sqrt(dot(h, h));
        float factor = strength * pow(max(hLength > 0 ? dot(n, h) / hLength : 0.0, 0.0), exponent);
        float3 c = saturate(color * factor);
        return float4(c, max(c.r, max(c.g, c.b)));
    }
    return premultipliedOf(float4(saturate(color * strength * max(dot(n, l), 0.0)), 1));
}

// The result at the pixel of a pass's head, of the kind that specializes the pipeline.
float4 headAt(DrawGpuStep s, int2 p) {
    switch (programVariant()) {
    case DrawGpuStepHead_Blur: return blurHead(s, p);
    case DrawGpuStepHead_Reduce: return reduceHead(s, p);
    case DrawGpuStepHead_Expand:
        return headSample(headInput<0>(s), (float2(p) + 0.5) / float2(s.values[0], s.values[1]));
    case DrawGpuStepHead_Offset: return offsetHead(s, p);
    case DrawGpuStepHead_Morphology: return morphologyHead(s, p);
    case DrawGpuStepHead_Convolution: return convolutionHead(s, p);
    case DrawGpuStepHead_Turbulence: return turbulenceHead(s, p);
    case DrawGpuStepHead_Pad: return padHead(s, p);
    case DrawGpuStepHead_Displacement: return displacementHead(s, p);
    default: return lightingHead(s, p);
    }
}

float transferChannel(uint d, inout uint at, float c) {
    uint kind = uint(stepData(d + at));
    float slope = stepData(d + at + 1);
    float intercept = stepData(d + at + 2);
    float amplitude = stepData(d + at + 3);
    float exponent = stepData(d + at + 4);
    float offset = stepData(d + at + 5);
    uint count = uint(stepData(d + at + 6));
    uint table = d + at + 7;
    at += 7 + count;
    switch (kind) {
    case PrDrawTransferKind_Table: {
        if (count == 1)
            return stepData(table);
        float x = c * float(count - 1);
        uint k = uint(clamp(min(x, float(count - 2)), 0.0, float(count - 2)));
        return stepData(table + k) + (x - float(k)) * (stepData(table + k + 1) - stepData(table + k));
    }
    case PrDrawTransferKind_Discrete: {
        uint k = uint(c * float(count));
        return stepData(table + (k >= count ? count - 1 : k));
    }
    case PrDrawTransferKind_Linear: return slope * c + intercept;
    case PrDrawTransferKind_Gamma: return amplitude * pow(c, exponent) + offset;
    default: return c;
    }
}

float4 limited(float4 c, float limit) {
    if (!(c.a > 0))
        return c;
    float3 s = c.rgb / c.a;
    float3 light = float3(linearOf(s.r), linearOf(s.g), linearOf(s.b));
    float largest = max(light.r, max(light.g, light.b));
    if (!(largest > limit))
        return c;
    light *= limit / largest;
    return float4(float3(encodedOf(light.r), encodedOf(light.g), encodedOf(light.b)) * c.a, c.a);
}

// A tail step: reads each of its inputs once at the pixel, a view or the result of the step before it, `previous`, then
// applies its operation to them.
float4 tailStep(DrawGpuStep s, int2 p, float4 previous) {
    float4 inputs[3];
    for (uint k = 0; k < 3; ++k)
        inputs[k] = s.inputs[k] >= kPrDrawStepInputEarlier ? previous : stepInput(s, k, p);
    uint d = s.data;
    switch (s.op) {
    case PrDrawStepOp_Flood: return float4(s.values[0], s.values[1], s.values[2], s.values[3]);
    case PrDrawStepOp_ColorMatrix: {
        float4 c = straightOf(inputs[0]);
        float4 m;
        for (uint r = 0; r < 4; ++r) {
            m[r] = stepData(d + r * 5) * c.r + stepData(d + r * 5 + 1) * c.g + stepData(d + r * 5 + 2) * c.b +
                stepData(d + r * 5 + 3) * c.a + stepData(d + r * 5 + 4);
        }
        return premultipliedOf(m);
    }
    case PrDrawStepOp_Transfer: {
        float4 c = straightOf(inputs[0]);
        uint at = 0;
        for (uint channel = 0; channel < 4; ++channel)
            c[channel] = transferChannel(d, at, c[channel]);
        return premultipliedOf(c);
    }
    case PrDrawStepOp_Composite: return composite(inputs[0], inputs[1], uint(s.values[0]), PrDrawBlendMode_Normal);
    case PrDrawStepOp_Blend: return composite(inputs[0], inputs[1], PrDrawComposite_SourceOver, uint(s.values[0]));
    case PrDrawStepOp_Arithmetic: {
        float4 k = float4(s.values[0], s.values[1], s.values[2], s.values[3]);
        float4 a = inputs[0];
        float4 b = inputs[1];
        float alpha = saturate(k.x * a.a * b.a + k.y * a.a + k.z * b.a + k.w);
        return float4(clamp(k.x * a.rgb * b.rgb + k.y * a.rgb + k.z * b.rgb + k.w, 0.0, alpha), alpha);
    }
    case PrDrawStepOp_Mix: {
        float t = (saturate(inputs[2].a) - s.values[0]) / (s.values[1] - s.values[0]);
        return lerp(inputs[0], inputs[1], saturate(t));
    }
    case PrDrawStepOp_Convert: return s.values[0] != 0 ? toLinear(inputs[0]) : toEncoded(inputs[0]);
    case PrDrawStepOp_Limit: return limited(inputs[0], s.values[0]);
    default: return (float4)0;
    }
}

// The vertices of a pass of steps: the box of its last step.
[shader("vertex")]
float4 vertexSteps(uint corner : SV_VertexID) : SV_Position {
    int4 box = frameStep(draw.step + draw.steps - 1).box;
    float2 q = float2(int2((corner & 1) != 0 ? box.z : box.x, (corner & 2) != 0 ? box.w : box.y)) - draw.into.xy;
    return float4(q.x / draw.into.z * 2 - 1, 1 - q.y / draw.into.w * 2, 0, 1);
}

// A pass's steps at the pixel in order, its head first, each transparent outside its box, each reading the result of
// the one before it: the last's result.
[shader("fragment")]
float4 drawSteps(float4 position : SV_Position) : SV_Target {
    int2 p = int2(floor(position.xy + draw.origin));
    float4 result = (float4)0;
    uint start = 0;
    if (programVariant() != DrawGpuStepHead_None) {
        DrawGpuStep first = frameStep(draw.step);
        result = all(p >= first.box.xy) && all(p < first.box.zw) ? headAt(first, p) : (float4)0;
        if ((first.flags & DrawGpuStepFlag_Alpha) != 0)
            result = float4(0, 0, 0, result.a);
        start = 1;
    }
    for (uint i = start; i < draw.steps; ++i) {
        DrawGpuStep s = frameStep(draw.step + i);
        result = all(p >= s.box.xy) && all(p < s.box.zw) ? tailStep(s, p, result) : (float4)0;
    }
    return targetColor(result);
}

// ---------------------------------------------------------------------------------------------------------------------

// ---------------------------------------------------------------------------------------------------------------------
// Read: the color, or a View paint's texel times the color, composited onto the destination by reading it: by its
// operator after its blend mode, in linear light or over transparency as its instance says
// (PrDrawStreamInstanceQuad::facts), then mixed with the destination by its covers' coverage and its quad's, so that
// every operator is bounded to what it covers; but for a cover of the paint's mask (kPrDrawStreamCoverPaint), which
// multiplies the paint, transparent past its view's box where the quad reaches past it. The planner draws any other
// paint of a draw that reads the destination into a surface first, which this reads as a view, so that Read computes no
// other paint. Its pixels read the destination from the target, or from the pass's snapshot on a device that does not
// read its target. Its vertices are Generic's.

PR_GPU_TEXTURE(Texture2D<float4>, slotSnapshot, 0);

// The instance composited onto the destination `under`, then mixed with it by its coverage.
float4 readOnto(GenericVary v, float4 under) {
    if (alphaTarget() != 0)
        under = float4(0, 0, 0, under.r);
    Placed p = placedAt(v.place);
    PrDrawStreamInstanceQuad q = p.instance();
    uint facts = q.facts;
    bool beyond = readsBeyond(facts);
    // Its paint is a color or a view's: the planner draws any other paint into a view first.
    float4 paint = halfColor(q.color);
    if (paintFormOf(q.paint) == PrDrawStreamPaintForm_View)
        paint *= viewColor(p, q, v.pixel, v.paint.xy, beyond);
    float cover = q.cover;
    [ForceUnroll]
    for (uint i = 0; i < kPrDrawStreamCovers; ++i) {
        PrDrawStreamCoverRef c = q.covers[i];
        c.kind = coverKindOf(i, c.kind);
        bool paints = (c.kind & kPrDrawStreamCoverPaint) != 0;
        float m = coverAt(p, c, i, v.pixel, paints && beyond);
        if (paints)
            paint *= m;
        else
            cover *= m;
    }
    uint op = (facts >> kPrDrawStreamReadOpShift) & 0xf;
    uint mode = (facts >> kPrDrawStreamReadModeShift) & 0x1f;
    bool knockout = (facts & kPrDrawStreamReadKnockout) != 0;
    float4 onto = knockout ? (float4)0 : under;
    // The operators that add add the paint times the coverage, as blending one and one does.
    bool adds = !knockout && (op == PrDrawComposite_Lighter || op == PrDrawComposite_PlusLighter);
    float4 s = adds ? paint * cover : paint;
    float4 result = (facts & kPrDrawStreamReadLinear) != 0 ? toEncoded(composite(toLinear(s), toLinear(onto), op, mode)) :
        composite(s, onto, op, mode);
    return targetColor(adds ? result : lerp(under, result, cover));
}

[shader("fragment")]
float4 drawRead(GenericVary v PR_GPU_TARGET_PARAM) : SV_Target {
    return readOnto(v, prGpuTarget(v.position));
}

#if !defined(PR_DRAW_GPU_READS_TARGET)
// The destination read from the pass's snapshot view, over its color.
[shader("fragment")]
float4 drawReadSnapshot(GenericVary v) : SV_Target {
    int2 pixel = int2(floor(v.position.xy + draw.origin));
    DrawGpuView view = frameView(draw.snapshot - 1);
    int2 at = pixel - view.origin;
    float4 under = (float4)0;
    if (all(at >= 0) && all(at < int2(view.extent)))
        under = slotSnapshot.Load(int3(at + view.at, 0));
    if (view.single != 0)
        under = float4(0, 0, 0, under.r);
    under += (1 - under.a) * halfColor(view.color);
    if (alphaTarget() != 0)
        under = under.aaaa;
    return readOnto(v, under);
}
#endif
