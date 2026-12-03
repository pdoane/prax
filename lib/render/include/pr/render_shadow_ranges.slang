// The ranges of a shadow map's depths (prRenderShadowRangesAdd, pr/render_shadow.h): for each block of the map's texels
// at each level, the least and the greatest depth that its texels hold, which lets a filter of the map learn what a
// disc of the map holds from a few blocks.
//
// Level l, from 1, has blocks of 2^l texels a side, from the map's first texel, and there are as many levels as it
// takes for one block to cover the map. A texel past the map's edge holds the far plane's depth, 1, as one that a
// filter reads there does (renderShadowStored, pr/render_shading.slang). The buffer holds each block's range as two
// floats, the least first, by rows of the level and the levels in turn.

#pragma once

// Returns the width in blocks of level `level` of the ranges of a map of `size` texels a side.
uint renderShadowRangeWidth(uint size, uint level) {
    return (size + (1u << level) - 1) >> level;
}

// Returns the levels of the ranges of a map of `size` texels a side, at least 2 texels.
uint renderShadowRangeLevels(uint size) {
    return firstbithigh(size - 1) + 1;
}

// Returns the index of the first block of level `level` in the buffer, which follows the blocks of the levels before.
uint renderShadowRangeFirst(uint size, uint level) {
    uint first = 0;
    for (uint l = 1; l < level; ++l) {
        uint width = renderShadowRangeWidth(size, l);
        first += width * width;
    }
    return first;
}
