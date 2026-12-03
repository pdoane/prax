// The ranges of a shadow map's depths (pr/render_shadow_ranges.slang): a dispatch for each level, with one thread for
// each of the level's blocks, which joins the ranges of the four blocks of the level before that it covers, or the
// depths of the map's texels that it covers for the first level.

#include "render/src/render_shadow_ranges.h"

#include "pr/gpu.slang"
#include "pr/render_shadow_ranges.slang"

PR_GPU_UNIFORMS(RenderShadowRangesUniforms, reduce);

// The side of a block of the first level, in texels.
static const uint kRangesFirstSide = 1u << kPrRenderShadowRangeFirstLevel;

// Returns the depth that the map holds at a texel, the far plane's past its edge.
float depthOf(int2 texel) {
    if (any(texel >= int(reduce.size)))
        return 1;
    return prGpuGet<Texture2D<float>>(reduce.map).Load(int3(texel, 0));
}

// Returns the range of block `block` of level `level`, the far plane's past the level's edge.
float2 rangeOf(uint level, int2 block) {
    uint width = renderShadowRangeWidth(reduce.size, level);
    if (any(block >= int(width)))
        return float2(1, 1);
    uint index = renderShadowRangeFirst(reduce.size, level) + uint(block.y) * width + uint(block.x);
    return prGpuLoad<float2>(reduce.ranges, index * 8);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void shadowRanges(uint3 id : SV_DispatchThreadID) {
    uint width = renderShadowRangeWidth(reduce.size, reduce.level);
    if (any(id.xy >= width))
        return;
    float2 range = float2(1, 0);
    if (reduce.level == kPrRenderShadowRangeFirstLevel) {
        int2 corner = int2(id.xy) * int(kRangesFirstSide);
        for (uint i = 0; i < kRangesFirstSide * kRangesFirstSide; ++i) {
            float depth = depthOf(corner + int2(i % kRangesFirstSide, i / kRangesFirstSide));
            range = float2(min(range.x, depth), max(range.y, depth));
        }
    } else {
        int2 corner = int2(id.xy) * 2;
        for (uint i = 0; i < 4; ++i) {
            float2 other = rangeOf(reduce.level - 1, corner + int2(i & 1, i >> 1));
            range = float2(min(range.x, other.x), max(range.y, other.y));
        }
    }
    uint index = renderShadowRangeFirst(reduce.size, reduce.level) + id.y * width + id.x;
    prGpuGet<RWByteAddressBuffer>(reduce.rangesWrite).Store2(index * 8, asuint(range));
}
