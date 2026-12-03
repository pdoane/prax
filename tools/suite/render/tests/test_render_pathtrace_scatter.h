// The uniforms of the tests' shader of the models' scattering (test_render_pathtrace_scatter.slang), which C++ fills.
// C++ and Slang compile this file and read the structure as it is written here.

#pragma once

#include "pr/render_records.h"

#if defined(__cplusplus)
PR_ASSUME_NONNULL_BEGIN

namespace harness {
#endif

// The surfaces whose scattering the tests sample, by index.
PR_RENDER_CONSTANT(kTestScatterCases, 15)

// The bins of the sphere of directions that the tests count samples in: by the cosine of the angle to the normal, and
// by the angle about it. A density is summed over a finer grid of each bin's own.
PR_RENDER_CONSTANT(kTestScatterCosineBins, 32)
PR_RENDER_CONSTANT(kTestScatterAngleBins, 64)
PR_RENDER_CONSTANT(kTestScatterSubdivisions, 8)

// What a dispatch of the shader reads.
struct TestScatterUniforms {
    uint32_t tables;        // the texture of the shader set's tables
    uint32_t output;        // the storage handle of the buffer that the dispatch writes
    uint32_t surface;       // the case: one of kTestScatterCases
    uint32_t count;         // the samples, or the points of the grid of densities
    float eyeCosine;        // the cosine of the eye's angle to the normal
    uint32_t seed;
    uint32_t _pad0;
    uint32_t _pad1;
};

#if defined(__cplusplus)
} // namespace harness

PR_ASSUME_NONNULL_END
#endif
