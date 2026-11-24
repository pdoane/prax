// The shape of the render features' terrain (features_terrain.h): a height field over a square of patches, which C++
// and Slang both compile, so the patches that C++ selects are the ones that the geometry's shader draws.

#pragma once

#include "pr/render_records.h"

#if !defined(__SLANG__)
PR_ASSUME_NONNULL_BEGIN
#endif

// The terrain's square, centered on the world's origin in x and z, its patches along each side, and the finest level of
// a patch, which has 2^level quads along each side. A level and the levels of a patch's four neighbors are packed in 3
// bits each (featuresTerrainPack).
PR_RENDER_CONSTANT(kFeaturesTerrainPatches, 8)
PR_RENDER_CONSTANT(kFeaturesTerrainLevels, 6)

// The width of the square, in meters.
PR_RENDER_CONSTANT(kFeaturesTerrainSize, 16)

#if !defined(__SLANG__)
PR_ASSUME_NONNULL_END
#endif
