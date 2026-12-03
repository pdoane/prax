// The ranges of a shadow map's depths (prRenderShadowRangesAdd, pr/render_shadow_ranges.slang), against the least and
// greatest depth of each block of a map's texels.

#include "pr/array.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/random.h"
#include "pr/render.h"
#include "pr/render_shadow.h"

#include "tools/suite/render/tests/render_check.h"

#include "tools/harness/test.h"

using namespace harness;
using namespace pr;

namespace {

// What a read of a buffer of the frame needs while the graph records.
struct BufferRead {
    PrGpuGraph* graph;
    PrGpuGraphBuffer source;
    PrGpuBuffer target;
    uint64_t size;
};

} // namespace

TEST_SUITE_BEGIN("render shadow" * doctest::skip(!gpuTests()));

TEST_CASE("a shadow map's ranges hold the least and the greatest depth of each block, with the far plane past its edge") {
    onEachDevice([](Fixture& f) {
        // A map whose side is no power of two, so that the last block of each level is partly past its edge.
        constexpr uint32_t kSize = 37;
        Array<float> depths;
        PrRandom random{.state = 7};
        for (uint32_t i = 0; i < kSize * kSize; ++i)
            depths.push(0.05f + 0.9f * prRandomF32(&random));
        PrGpuTextureDesc desc =
            prGpuTextureDesc2d(PrGpuFormat_R32F, PrUVec2{kSize, kSize}, PrGpuTextureUsageFlag_Sampled);
        PrGpuTexture map{};
        REQUIRE(prGpuTextureCreate(f.device, &desc, &map) == PrStatus_Ok);
        PrGpuTextureRegion region{.extent = {kSize, kSize, 1}};
        prGpuTextureUpload(f.device, map, &region, depths.begin(), kSize * sizeof(float), 0);

        f.frame();
        PrGpuGraphTexture imported = prGpuGraphImportTexture(f.graph, map, PrGpuAccessFlag_ShaderRead);
        PrGpuGraphBuffer ranges = prRenderShadowRangesAdd(f.render, f.graph, imported, kSize);
        if (!f.bindless) {
            CHECK(ranges.id == 0);
            f.record();
            prGpuTextureRelease(f.device, map);
            return;
        }
        REQUIRE(ranges.id != 0);

        // The levels' blocks, by the layout of pr/render_shadow_ranges.slang.
        uint32_t levels = kPrRenderShadowRangeFirstLevel;
        uint64_t blocks = 0;
        for (;; ++levels) {
            uint64_t width = (kSize + (1u << levels) - 1) >> levels;
            blocks += width * width;
            if (width == 1)
                break;
        }
        uint64_t size = blocks * 2 * sizeof(float);
        PrGpuBufferDesc readbackDesc{.size = size, .memory = PrGpuMemory_Readback};
        PrGpuBuffer readback{};
        REQUIRE(prGpuBufferCreate(f.device, &readbackDesc, &readback) == PrStatus_Ok);
        BufferRead* read = static_cast<BufferRead*>(prGpuGraphAlloc(f.graph, sizeof(BufferRead)));
        *read = BufferRead{f.graph, ranges, readback, size};
        PrGpuGraphPass pass = prGpuGraphAddWork(f.graph, "read", [](void* PR_NULLABLE context, PrGpuCommands* commands) {
            const BufferRead& r = *static_cast<const BufferRead*>(context);
            prGpuCommandsCopyBuffer(commands, prGpuGraphBuffer(r.graph, r.source), 0, r.target, 0, r.size);
        }, read);
        prGpuGraphUseBuffer(f.graph, pass, ranges, PrGpuAccessFlag_CopyRead);
        f.record();
        const float* held = static_cast<const float*>(prGpuBufferMap(f.device, readback));

        uint32_t wrong = 0;
        uint64_t index = 0;
        for (uint32_t level = kPrRenderShadowRangeFirstLevel; level <= levels; ++level) {
            uint32_t side = 1u << level;
            uint32_t width = (kSize + side - 1) / side;
            for (uint32_t by = 0; by < width; ++by) {
                for (uint32_t bx = 0; bx < width; ++bx, ++index) {
                    float low = 1;
                    float high = 0;
                    for (uint32_t y = by * side; y < (by + 1) * side; ++y) {
                        for (uint32_t x = bx * side; x < (bx + 1) * side; ++x) {
                            float depth = x < kSize && y < kSize ? depths[y * kSize + x] : 1.0f;
                            low = prF32Min(low, depth);
                            high = prF32Max(high, depth);
                        }
                    }
                    if (held[index * 2] != low || held[index * 2 + 1] != high)
                        ++wrong;
                }
            }
        }
        CHECK(index == blocks);
        CHECK(wrong == 0);
        prGpuBufferRelease(f.device, readback);
        prGpuTextureRelease(f.device, map);
    });
}

TEST_SUITE_END();
