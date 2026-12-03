// The ranges of a shadow map's depths (pr/render_shadow_ranges.slang): a dispatch for each level, with one thread for
// each of the level's blocks, which joins the ranges of the four blocks of the level before that it covers, or the
// depths of four of the map's texels for level 1.

#include "render/src/render_shadow_ranges.h"

#include "pr/gpu.slang"
#include "pr/render_shadow_ranges.slang"

PR_GPU_UNIFORMS(RenderShadowRangesUniforms, reduce);

// Returns the range of block `block` of level `level`, or of the map's texel for level 0. A block or a texel past the
// edge holds the far plane's depth.
float2 rangeOf(uint level, int2 block) {
    uint width = level == 0 ? reduce.size : renderShadowRangeWidth(reduce.size, level);
    if (any(block >= int(width)))
        return float2(1, 1);
    if (level == 0) {
        float depth = prGpuGet<Texture2D<float>>(reduce.map).Load(int3(block, 0));
        return float2(depth, depth);
    }
    uint index = renderShadowRangeFirst(reduce.size, level) + uint(block.y) * width + uint(block.x);
    return prGpuLoad<float2>(reduce.ranges, index * 8);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void shadowRanges(uint3 id : SV_DispatchThreadID) {
    uint width = renderShadowRangeWidth(reduce.size, reduce.level);
    if (any(id.xy >= width))
        return;
    int2 corner = int2(id.xy) * 2;
    float2 range = rangeOf(reduce.level - 1, corner);
    for (uint i = 1; i < 4; ++i) {
        float2 other = rangeOf(reduce.level - 1, corner + int2(i & 1, i >> 1));
        range = float2(min(range.x, other.x), max(range.y, other.y));
    }
    uint index = renderShadowRangeFirst(reduce.size, reduce.level) + id.y * width + id.x;
    prGpuGet<RWByteAddressBuffer>(reduce.rangesWrite).Store2(index * 8, asuint(range));
}
