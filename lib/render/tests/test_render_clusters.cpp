#include "pr/array.h"
#include "pr/camera.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/random.h"
#include "pr/render.h"
#include "pr/render_clusters.h"
#include "pr/render_frame.h"
#include "pr/render_resource.h"
#include "pr/render_scene.h"

#include "tools/harness/harness_gpu.h"
#include "tools/harness/render_fixture.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// Returns a number in [low, high) of a generator whose numbers repeat from one run to the next.
float between(PrRandom* random, float low, float high) {
    return low + (high - low) * prRandomF32(random);
}

// Returns true if a light reaches a point: a directional light and a light without a range reach every point, and a
// point or spot light reaches a point nearer than its range, a spot one inside its outer cone, as the shaders' falloff
// gives them light.
bool reaches(const PrRenderLightRecord& light, PrVec3 point) {
    uint32_t kind = uint32_t(light.direction.w);
    if (kind == kPrRenderLightDirectional || light.position.w <= 0)
        return true;
    PrVec3 offset = point - PrVec3{light.position.x, light.position.y, light.position.z};
    float distance = prVec3Length(offset);
    if (distance >= light.position.w)
        return false;
    if (kind != kPrRenderLightSpot || distance == 0)
        return true;
    float cosine = prVec3Dot(PrVec3{light.direction.x, light.direction.y, light.direction.z}, offset / distance);
    return cosine * light.cone.x + light.cone.y > 0;
}

// What a read of a buffer of the frame needs while the graph records.
struct BufferRead {
    PrGpuGraph* graph;
    PrGpuGraphBuffer source;
    PrGpuBuffer target;
    uint64_t size;
};

// A ground of side 12 under 24 small point lights of ranges, and a camera that sees it from above at a slant.
struct LitGround {
    PrRenderScene scene;
    ViewDesc view;
};

LitGround createLitGround(Fixture& f) {
    LitGround ground{.scene = prRenderSceneCreate(f.render)};
    PrRenderKhronosPbrMaterial matte = prRenderKhronosPbrMaterialDefault();
    matte.metallic = 0;
    matte.roughness = 0.5f;
    PrRenderMaterial material = createMaterial(f, matte);
    PrRenderUpdate* update = prRenderUpdateBegin(f.render, ground.scene);
    addInstance(update, createQuad(f), material, facingUp({0, 0, 0}, 6));
    PrRandom random{.state = 1};
    for (uint32_t i = 0; i < 24; ++i) {
        PrRenderLightDesc light = prRenderLightDescDefault();
        light.kind = i % 4 == 3 ? PrRenderLightKind_Spot : PrRenderLightKind_Point;
        light.position = {between(&random, -5, 5), between(&random, 0.2f, 1.2f), between(&random, -5, 5)};
        light.direction = {0, -1, 0};
        light.outerConeAngle = 0.6f;
        light.innerConeAngle = 0.3f;
        light.color = {between(&random, 0.2f, 1), between(&random, 0.2f, 1), between(&random, 0.2f, 1)};
        light.intensity = 4;
        light.range = between(&random, 1, 3);
        prRenderLightAdd(update, &light);
    }
    prRenderUpdateCommit(update);
    ground.view = viewDescDefault(ground.scene);
    ground.view.camera = prCameraLookAt({0, 9, 9}, {0, 0, 0}, prCameraPerspective(0.9f, 1, 0.1f));
    ground.view.extent = {96, 96};
    ground.view.samples = 1;
    ground.view.shadows = false;
    return ground;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("render lights" * doctest::skip(!gpuTests()));

TEST_CASE("a view's clusters list every light that reaches each point that they hold") {
    onEachDevice([](Fixture& f) {
        // Point lights and spots of ranges in and about the view, a few lights without a range and a directional light,
        // which reach everywhere.
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
        PrRandom random{.state = 1};
        for (uint32_t i = 0; i < 1000; ++i) {
            PrRenderLightDesc light = prRenderLightDescDefault();
            light.kind = i % 3 == 2 ? PrRenderLightKind_Spot : PrRenderLightKind_Point;
            if (i % 100 == 99)
                light.kind = PrRenderLightKind_Directional;
            light.position = {between(&random, -12, 12), between(&random, -4, 6), between(&random, -30, 8)};
            light.direction = prVec3Normalize({between(&random, -1, 1), between(&random, -1, 1), between(&random, -1, 1)});
            light.outerConeAngle = between(&random, 0.1f, 1.5f);
            light.innerConeAngle = light.outerConeAngle * 0.5f;
            light.range = i % 50 == 7 ? 0 : between(&random, 0.3f, 3);
            prRenderLightAdd(update, &light);
        }
        prRenderUpdateCommit(update);
        f.frame();
        PrRenderFrameLights lights = prRenderSceneFrameLights(f.render, scene);
        REQUIRE(lights.count == 1000);
        PrCamera camera = prCameraLookAt({0, 2, 8}, {0, 0, 0}, prCameraPerspective(0.9f, 16.0f / 9, 0.1f));
        PrRenderClusterOptions options = prRenderClusterOptionsDefault();
        options.capacity = 256;
        PrRenderClusters clusters = prRenderClustersAdd(f.render, f.graph, &lights, &camera, &options);
        REQUIRE(clusters.cells.id != 0);
        const PrRenderClusterRecord& record = clusters.record;
        uint32_t total = record.tilesX * record.tilesY * record.slices;
        uint64_t size = uint64_t(total) * (1 + record.capacity) * 4;
        PrGpuBufferDesc readbackDesc{.size = size, .memory = PrGpuMemory_Readback};
        PrGpuBuffer readback{};
        REQUIRE(prGpuBufferCreate(f.device, &readbackDesc, &readback) == PrStatus_Ok);
        BufferRead* read = static_cast<BufferRead*>(prGpuGraphAlloc(f.graph, sizeof(BufferRead)));
        *read = BufferRead{f.graph, clusters.cells, readback, size};
        PrGpuGraphPass pass = prGpuGraphAddWork(f.graph, "read", [](void* PR_NULLABLE context, PrGpuCommands* commands) {
            const BufferRead& r = *static_cast<const BufferRead*>(context);
            prGpuCommandsCopyBuffer(commands, prGpuGraphBuffer(r.graph, r.source), 0, r.target, 0, r.size);
        }, read);
        prGpuGraphUseBuffer(f.graph, pass, clusters.cells, PrGpuAccessFlag_CopyRead);
        f.record();
        const uint32_t* cells = static_cast<const uint32_t*>(prGpuBufferMap(f.device, readback));

        // Points throughout the view's frustum, from near the eye to past the last slice's start.
        PrMatrix4 viewToWorld{};
        REQUIRE(prMatrix4Invert(&camera.view, &viewToWorld));
        float up = prF32Tan(0.45f);
        float across = up * 16.0f / 9;
        uint32_t missed = 0;
        uint32_t full = 0;
        uint64_t listed = 0;
        uint64_t reaching = 0;
        for (uint32_t i = 0; i < 20000; ++i) {
            float depth = prF32Exp2(between(&random, -3, 11));
            PrVec3 local{
                between(&random, -0.999f, 0.999f) * across * depth,
                between(&random, -0.999f, 0.999f) * up * depth, -depth,
            };
            const float (*m)[4] = viewToWorld.m;
            PrVec3 point{
                m[0][0] * local.x + m[0][1] * local.y + m[0][2] * local.z + m[0][3],
                m[1][0] * local.x + m[1][1] * local.y + m[1][2] * local.z + m[1][3],
                m[2][0] * local.x + m[2][1] * local.y + m[2][2] * local.z + m[2][3],
            };
            uint32_t cluster = prRenderClusterIndex(&record, point);
            REQUIRE(cluster < total);
            uint32_t count = cells[cluster];
            full += count >= record.capacity ? 1 : 0;
            const uint32_t* list = cells + total + uint64_t(cluster) * record.capacity;
            for (uint32_t light = 0; light < lights.count; ++light) {
                const PrRenderLightRecord& shown = lights.records[light];
                bool reached = reaches(shown, point);
                bool found = false;
                for (uint32_t k = 0; k < count && !found; ++k)
                    found = list[k] == light;
                missed += reached && !found ? 1 : 0;
                // The lights that reach everywhere are in every cluster, and count for neither.
                bool bounded = uint32_t(shown.direction.w) != kPrRenderLightDirectional && shown.position.w > 0;
                listed += found && bounded ? 1 : 0;
                reaching += found && bounded && reached ? 1 : 0;
            }
        }
        // No light that reaches a point is missing from its cluster, and no cluster is full.
        CHECK(missed == 0);
        CHECK(full == 0);
        double falsePositives = double(listed - reaching) / double(listed);
        MESSAGE("of the lights of a range that the points' clusters list, " << falsePositives * 100 <<
            "% do not reach the point, of " << double(listed) / 20000 << " for a point on average");
        prGpuBufferRelease(f.device, readback);
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_CASE("a frame lit by clusters equals the frame lit by one cluster of every light, on each tier") {
    const Array<TestDevice>& devices = testDevices();
    for (uint32_t i = 0; i + 1 < devices.count(); ++i) {
        if (devices[i].backend != devices[i + 1].backend || devices[i].slotsOnly || !devices[i + 1].slotsOnly)
            continue;
        PrStringView backend = prBackendName(prGpuSelectInterface(), devices[i].backend);
        CAPTURE(backend);
        Array<Image> clustered;
        Image slots;
        Image whole;
        {
            Fixture f(devices[i]);
            REQUIRE(f.bindless);
            LitGround ground = createLitGround(f);
            for (Technique technique : techniques(f)) {
                ground.view.technique = technique;
                clustered.push(f.view(ground.view));
            }
        }
        {
            Fixture f(devices[i + 1]);
            REQUIRE_FALSE(f.bindless);
            LitGround ground = createLitGround(f);
            slots = f.view(ground.view);
            // One cluster that lists every light lights each point by the whole set, as a plain list does.
            f.clusters.tiles = {1, 1};
            f.clusters.slices = 1;
            whole = f.view(ground.view);
        }
        // The forward renderer draws alike by its clusters on either tier, and as by the whole set. The other renderers
        // shade each pixel once, as a single-sampled forward render does, by the same functions.
        Difference difference = compare(slots, whole, 0);
        CAPTURE(difference.largest);
        CHECK(difference.over == 0);
        for (uint32_t t = 0; t < clustered.count(); ++t) {
            CAPTURE(t);
            difference = compare(clustered[t], slots, t == 0 ? kTierTolerance : 0.01f);
            CAPTURE(difference.largest);
            CHECK(difference.over <= (t == 0 ? 0u : 96u * 96u / 100));
        }
        // The lights reach the ground, so the comparison is of lit pixels.
        CHECK(slots.at(48, 60)[0] > 0);
    }
}

TEST_SUITE_END();
