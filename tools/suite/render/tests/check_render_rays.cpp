// The tests of ray scenes (pr/render_rays.h) on each device: rays through a scene of instances of meshes, with
// transforms that scale unevenly and mirror, masks of visibility, an instance that deforms, and candidates of a masked
// material decided by the shader's filter. Every hit, its draw, its distance, its primitive and its barycentrics, is
// compared with a reference on the CPU that tests every triangle (harness_ray.h), on the device's ray queries where it
// has them and on the scene in buffers by handle and through slots.

#include "pr/array.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/mem.h"
#include "pr/random.h"
#include "pr/render.h"
#include "pr/render_mesh_content.h"
#include "pr/render_rays.h"
#include "pr/render_resource.h"
#include "pr/render_scene.h"
#include "pr/sort.h"

#include "tools/harness/harness_ray.h"
#include "tools/suite/render/tests/kTestRenderRayHandleShaders.h"
#include "tools/suite/render/tests/kTestRenderRayShaders.h"
#include "tools/suite/render/tests/kTestRenderRaySlotShaders.h"
#include "tools/suite/render/tests/render_check.h"
#include "tools/suite/render/tests/test_render_rays_slots.h"

#include "tools/harness/test.h"

using namespace harness;
using namespace pr;

namespace {

// The uniforms of test_render_rays.slang.
struct TestRaysUniforms {
    PrRenderRayRecord rays;
    uint32_t input;
    uint32_t output;
    uint32_t count;
    uint32_t mask;
    uint32_t flags;
    uint32_t filter;
    uint32_t _pad0;
    uint32_t _pad1;
};

// A hit as test_render_rays.slang writes it.
struct TestHit {
    float t;
    uint32_t draw;
    uint32_t geometry;
    uint32_t primitive;
    float b1;
    float b2;
    uint32_t front;
    uint32_t instance;
};

// A mesh: its positions and indices on the CPU, and its parts, each a geometry.
struct TestMesh {
    Array<float> positions;
    Array<uint32_t> indices;
    Array<uint32_t> firstTriangles;
    Array<bool> opaque;
    PrRenderMesh mesh{};

    RayMesh view() const {
        return RayMesh{positions.data(), indices.data(), opaque.count(), firstTriangles.data(), opaque.data()};
    }
};

// A sphere of `rows` by `columns` quads, whose radius varies, in two parts: its upper half and its lower half.
TestMesh sphere(uint32_t rows, uint32_t columns) {
    TestMesh m;
    for (uint32_t r = 0; r <= rows; ++r) {
        double theta = 3.141592653589793 * r / rows;
        for (uint32_t c = 0; c <= columns; ++c) {
            double phi = 2 * 3.141592653589793 * c / columns;
            double radius = 1 + 0.1 * prF64Sin(5 * theta) * prF64Sin(3 * phi);
            m.positions.push(float(radius * prF64Sin(theta) * prF64Cos(phi)));
            m.positions.push(float(radius * prF64Cos(theta)));
            m.positions.push(float(-radius * prF64Sin(theta) * prF64Sin(phi)));
        }
    }
    m.firstTriangles.push(0);
    for (uint32_t r = 0; r < rows; ++r) {
        if (r == rows / 2)
            m.firstTriangles.push(m.indices.count() / 3);
        for (uint32_t c = 0; c < columns; ++c) {
            uint32_t a = r * (columns + 1) + c;
            uint32_t b = a + columns + 1;
            const uint32_t quad[6] = {a, b, a + 1, a + 1, b, b + 1};
            for (uint32_t index : quad)
                m.indices.push(index);
        }
    }
    m.firstTriangles.push(m.indices.count() / 3);
    // A ray scene's geometries are candidates, and an instance of materials that are all opaque makes them opaque.
    m.opaque.push(false);
    m.opaque.push(false);
    return m;
}

// Gives a mesh its data, with a skin that binds every vertex to joint 0 if `skinned`.
void setData(PrRender* render, TestMesh* m, bool skinned) {
    uint32_t vertexCount = m->positions.count() / 3;
    Array<PrRenderGeometryVertex> geometry;
    Array<PrRenderSkinVertex> skin;
    for (uint32_t v = 0; v < vertexCount; ++v) {
        PrVec3 p{m->positions[v * 3], m->positions[v * 3 + 1], m->positions[v * 3 + 2]};
        geometry.push(prRenderGeometryVertexPack(p, PrVec3{0, 1, 0}, PrVec3{1, 0, 0}, 1));
        const uint16_t joints[4] = {0, 0, 0, 0};
        const float weights[4] = {1, 0, 0, 0};
        skin.push(prRenderSkinVertexPack(joints, weights));
    }
    Array<PrRenderMeshPart> parts;
    for (uint32_t g = 0; g + 1 < m->firstTriangles.count(); ++g) {
        parts.push(PrRenderMeshPart{
            .firstIndex = m->firstTriangles[g] * 3,
            .indexCount = (m->firstTriangles[g + 1] - m->firstTriangles[g]) * 3,
        });
    }
    m->mesh = prRenderMeshCreate(render);
    PrRenderMeshData data{
        .geometry = geometry.data(),
        .vertexCount = vertexCount,
        .indices = m->indices.data(),
        .indexCount = m->indices.count(),
        .parts = parts.data(),
        .partCount = parts.count(),
        .skin = skinned ? skin.data() : nullptr,
        .jointCount = skinned ? 1u : 0u,
    };
    REQUIRE(prRenderMeshSetData(render, m->mesh, &data) == PrStatus_Ok);
}

// Returns the transform that scales by `s`, turns about y by `angle` radians, then moves by `t`.
PrAffine3 placement(PrVec3 s, float angle, PrVec3 t) {
    float c = float(prF64Cos(double(angle)));
    float n = float(prF64Sin(double(angle)));
    return PrAffine3{{{c * s.x, 0, n * s.z, t.x}, {0, s.y, 0, t.y}, {-n * s.x, 0, c * s.z, t.z}}};
}

// Returns `count` rays from points on a sphere of `radius` toward points of the box from -`reach` to `reach`.
Array<RayDesc> randomRays(uint32_t count, float radius, float reach, uint64_t seed) {
    PrRandom random{.state = seed};
    Array<RayDesc> rays;
    for (uint32_t i = 0; i < count; ++i) {
        float o[3];
        float length = 0;
        do {
            for (float& c : o)
                c = prRandomF32Between(&random, -1, 1);
            length = prF32Sqrt(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
        } while (length < 0.1f || length > 1);
        RayDesc ray{.tMin = 0, .tMax = 1000};
        for (int c = 0; c < 3; ++c) {
            ray.origin[c] = o[c] / length * radius;
            ray.direction[c] = prRandomF32Between(&random, -reach, reach) - ray.origin[c];
        }
        rays.push(ray);
    }
    return rays;
}

// The shader of the tests for the ray scene's form on a device.
struct TestTracer {
    PrGpuDevice* device = nullptr;
    PrGpuShaderLibrary* library = nullptr;
    PrGpuPipeline pipeline{};

    TestTracer(PrGpuDevice* d, bool bindless, bool hardware) : device(d) {
        PrByteView bytes{kTestRenderRaySlotShaders, sizeof(kTestRenderRaySlotShaders)};
        if (bindless)
            bytes = PrByteView{kTestRenderRayHandleShaders, sizeof(kTestRenderRayHandleShaders)};
        if (hardware)
            bytes = PrByteView{kTestRenderRayShaders, sizeof(kTestRenderRayShaders)};
        REQUIRE(prGpuShaderLibraryCreate(device, bytes.data, bytes.size, &library) == PrStatus_Ok);
        REQUIRE(prGpuPipelineCreateCompute(device, library, "traceRays", "test rays", &pipeline) == PrStatus_Ok);
    }

    ~TestTracer() {
        prGpuPipelineRelease(device, pipeline);
        prGpuShaderLibraryDestroy(library);
    }
};

// What the tests' frame reads while the graph records it.
struct TraceContext {
    TestTracer* tracer;
    PrGpuGraph* graph;
    const PrRenderRayFrame* rays;
    TestRaysUniforms uniforms;
    PrGpuGraphBuffer input;
    PrGpuGraphBuffer output;
    bool bindless;
};

void recordTrace(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const TraceContext& c = *static_cast<const TraceContext*>(context);
    TestRaysUniforms u = c.uniforms;
    PrGpuBuffer input = prGpuGraphBuffer(c.graph, c.input);
    PrGpuBuffer output = prGpuGraphBuffer(c.graph, c.output);
    u.input = input.id;
    u.output = prGpuBufferStorageHandle(c.tracer->device, output);
    prGpuCommandsSetPipeline(commands, c.tracer->pipeline);
    prGpuCommandsSetUniforms(commands, &u, sizeof(u));
    if (!c.bindless) {
        prRenderRayFrameBindSlots(c.rays, c.graph, commands, PR_RENDER_SLOT_RAYS);
        prGpuCommandsSetBuffer(commands, TEST_RAYS_SLOT_INPUT, input, 0);
        prGpuCommandsSetRwBuffer(commands, TEST_RAYS_SLOT_OUTPUT, output, 0);
    }
    prGpuCommandsDispatch(commands, PrGpuExtent{(u.count + 63) / 64, 1, 1});
}

// A scene of the tests: its meshes, its instances as the reference holds them, and each instance's id in the scene.
struct TestScene {
    PrRenderScene scene{};
    TestMesh ball;
    TestMesh square;
    TestMesh bent;              // the mesh of the deforming instance
    RayMesh ballView{};
    RayMesh squareView{};
    RayMesh bentView{};
    Array<float> bentPose;      // the deforming instance's vertices in its pose
    Array<RayInstance> reference;
    Array<PrRenderInstance> instances;
};

// The joint's matrix of the deforming instance.
const PrAffine3 kJoint{{{0.8f, -0.6f, 0, 0.3f}, {0.6f, 0.8f, 0, -0.2f}, {0, 0, 1.5f, 0.1f}}};

// Builds a scene of a ball's instances, of a square's, and of a ball that deforms, with masks and a masked material.
void buildScene(PrRender* render, TestScene* s) {
    s->ball = sphere(16, 32);
    s->square = TestMesh{};
    const float positions[] = {-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0};
    const uint32_t indices[] = {0, 1, 2, 0, 2, 3};
    const uint32_t first[] = {0, 2};
    const bool opaque[] = {false};
    s->square.positions = Array<float>(positions);
    s->square.indices = Array<uint32_t>(indices);
    s->square.firstTriangles = Array<uint32_t>(first);
    s->square.opaque = Array<bool>(opaque);
    s->bent = sphere(12, 24);
    setData(render, &s->ball, false);
    setData(render, &s->square, false);
    setData(render, &s->bent, true);
    s->ballView = s->ball.view();
    s->squareView = s->square.view();
    // The deforming instance's vertices, moved by its joint.
    for (uint32_t v = 0; v < s->bent.positions.count() / 3; ++v) {
        const float* p = &s->bent.positions[v * 3];
        for (int r = 0; r < 3; ++r)
            s->bentPose.push(kJoint.m[r][0] * p[0] + kJoint.m[r][1] * p[1] + kJoint.m[r][2] * p[2] + kJoint.m[r][3]);
    }
    s->bentView = s->bent.view();
    s->bentView.positions = s->bentPose.data();

    // A masked material, whose candidates the filter decides.
    PrRenderMaterial masked = prRenderMaterialCreate(render);
    PrRenderKhronosPbrMaterial gltf = prRenderKhronosPbrMaterialDefault();
    gltf.alphaMode = PrRenderAlphaMode_Mask;
    prRenderMaterialSetKhronosPbr(render, masked, &gltf);

    s->scene = prRenderSceneCreate(render);
    PrRenderUpdate* update = prRenderUpdateBegin(render, s->scene);
    struct Placed {
        const TestMesh* mesh;
        const RayMesh* view;
        PrAffine3 world;
        uint32_t visibility;
        bool masked;
        bool deforms;
    };
    const Placed placed[] = {
        {
            &s->ball, &s->ballView, placement(PrVec3{1, 1, 1}, 0, PrVec3{-2.2f, 0, 0}), 0x1 | kPrRenderVisibilityShadow,
            false, false,
        },
        {&s->ball, &s->ballView, placement(PrVec3{0.5f, 1.5f, 1}, 0.7f, PrVec3{2, 0, 0}), 0x2, false, false},
        {&s->ball, &s->ballView, placement(PrVec3{-1, 0.8f, 1.2f}, -0.4f, PrVec3{0, 1.8f, 0.5f}), 0x4, true, false},
        {&s->square, &s->squareView, PrAffine3{{{3, 0, 0, 0}, {0, 0, -1, -1.6f}, {0, -3, 0, 0}}}, 0x1, false, false},
        {&s->bent, &s->bentView, placement(PrVec3{1, 1, 1}, 0.3f, PrVec3{0, -0.2f, -1.5f}), 0x1, false, true},
    };
    for (const Placed& p : placed) {
        PrRenderInstanceDesc desc = prRenderInstanceDescDefault(p.mesh->mesh);
        desc.world = p.world;
        desc.visibility = p.visibility;
        desc.mobility = p.deforms ? PrRenderMobilityFlag_Dynamic : PrRenderMobilityFlag_Static;
        const PrRenderMaterial materials[2] = {masked, masked};
        if (p.masked) {
            desc.materials = materials;
            desc.materialCount = 2;
        }
        PrRenderInstance instance = prRenderInstanceAdd(update, &desc);
        if (p.deforms)
            prRenderInstanceSetJoints(update, instance, &kJoint, 1);
        s->instances.push(instance);
        // The reference's mask is the ray scene's: the first seven bits of visibility, and the shadow's as the eighth.
        uint8_t mask = uint8_t((p.visibility & 0x7f) | ((p.visibility & kPrRenderVisibilityShadow) != 0 ? 0x80 : 0));
        s->reference.push(RayInstance{
            p.world, s->instances.count() - 1, mask,
            p.masked ? PrGpuInstanceFlags(0) : PrGpuInstanceFlags(PrGpuInstanceFlag_ForceOpaque), p.view,
        });
    }
    prRenderUpdateCommit(update);
}

// Returns the draw of each instance's parts, by the reference's instance and its geometry, from the scene's draws.
Array<uint32_t> drawsOf(PrRender* render, const TestScene& s, Array<uint32_t>* firstOf) {
    PrRenderSceneDraws draws = prRenderSceneDraws(render, s.scene);
    Array<uint32_t> table;
    firstOf->clear();
    for (uint32_t i = 0; i < s.instances.count(); ++i) {
        firstOf->push(table.count());
        // An instance's draws, by part: the part of the smallest index is the mesh's first.
        Array<uint32_t> found;
        for (uint32_t d = 0; d < draws.count; ++d) {
            if (draws.draws[d].instance == s.instances[i].id)
                found.push(d);
        }
        sortItems(found.span(), [&](uint32_t a, uint32_t b) { return draws.draws[a].part < draws.draws[b].part; });
        for (uint32_t d : found)
            table.push(d);
    }
    return table;
}

} // namespace

TEST_SUITE_BEGIN("render rays" * doctest::skip(!gpuTests()));

TEST_CASE("rays through a ray scene meet what the reference meets, by its draws, in each form on each device") {
    for (const TestDevice& device : testDevices()) {
        PrStringView backend = prBackendName(prGpuSelectInterface(), device.backend);
        CAPTURE(backend);
        CAPTURE(device.slotsOnly);
        bool rayQuery = (prGpuDeviceInfo(device.device).features & PrGpuFeatureFlag_RayQuery) != 0;
        const PrRenderRayTracing modes[] = {PrRenderRayTracing_Auto, PrRenderRayTracing_Software};
        for (PrRenderRayTracing mode : modes) {
            if (mode == PrRenderRayTracing_Software && !rayQuery)
                continue;
            CAPTURE(mode);
            GpuFixture f(device, {}, {}, mode);
            TestScene s;
            buildScene(f.render, &s);
            // A device without bindless finds no material's alpha at a hit, so every instance is opaque there.
            if (!f.bindless) {
                for (RayInstance& instance : s.reference)
                    instance.flags = PrGpuInstanceFlag_ForceOpaque;
            }
            PrRenderRayScene* rays = nullptr;
            REQUIRE(prRenderRaySceneCreate(f.render, s.scene, &rays) == PrStatus_Ok);
            PrRenderContent* meshes = prRenderMeshContentCreate(f.render, s.scene);
            bool hardware = mode == PrRenderRayTracing_Auto && rayQuery;
            TestTracer tracer(f.device, f.bindless, hardware);
            Array<RayDesc> rayList = randomRays(8192, 7, 3, 21);
            struct Trace {
                uint32_t mask;
                uint32_t flags;
                bool even;
            };
            const Trace traces[] = {{0xff, 0, false}, {0x5, 0, false}, {0x82, kRayCullBack, false}, {0xff, 0, true}};
            for (uint32_t frame = 0; frame < 2; ++frame) {
                for (const Trace& trace : traces) {
                    CAPTURE(frame);
                    CAPTURE(trace.mask);
                    CAPTURE(trace.flags);
                    CAPTURE(trace.even);
                    f.frame();
                    PrRenderContentFrame* meshFrame = prRenderContentPrepare(meshes, f.graph, nullptr, 0);
                    const PrRenderRayFrame* rayFrame = prRenderRaySceneFrame(rays, f.graph, meshFrame);
                    CHECK(rayFrame->hardware == hardware);
                    PrGpuBufferDesc inputDesc{
                        .size = sizeof(RayDesc) * rayList.count(),
                        .usage = PrGpuBufferUsageFlag_Storage,
                    };
                    PrGpuBuffer input{};
                    REQUIRE(prGpuBufferCreate(f.device, &inputDesc, &input) == PrStatus_Ok);
                    prGpuBufferUpload(f.device, input, 0, rayList.data(), inputDesc.size);
                    PrGpuBufferDesc outputDesc{
                        .size = sizeof(TestHit) * rayList.count(),
                        .usage = PrGpuBufferUsageFlag_Storage,
                    };
                    PrGpuBuffer output{};
                    REQUIRE(prGpuBufferCreate(f.device, &outputDesc, &output) == PrStatus_Ok);
                    TraceContext* context = static_cast<TraceContext*>(prGpuGraphAlloc(f.graph, sizeof(TraceContext)));
                    *context = TraceContext{
                        .tracer = &tracer,
                        .graph = f.graph,
                        .rays = rayFrame,
                        .uniforms = {
                            .rays = rayFrame->record,
                            .count = rayList.count(),
                            .mask = trace.mask,
                            .flags = trace.flags,
                            .filter = trace.even ? 1u : 0u,
                        },
                        .input = prGpuGraphImportBuffer(f.graph, input, PrGpuAccessFlag_ShaderRead),
                        .output = prGpuGraphImportBuffer(f.graph, output, PrGpuAccessFlag_ShaderRead),
                        .bindless = f.bindless,
                    };
                    PrGpuGraphPass pass = prGpuGraphAddWork(f.graph, "test trace", recordTrace, context);
                    prRenderRayFrameUse(rayFrame, f.graph, pass, PrGpuAccessFlag_ComputeRead);
                    prGpuGraphUseBuffer(f.graph, pass, context->input, PrGpuAccessFlag_ComputeRead);
                    prGpuGraphUseBuffer(f.graph, pass, context->output, PrGpuAccessFlag_ComputeWrite);
                    prGpuGraphLeaveBuffer(f.graph, context->output, PrGpuAccessFlag_CopyRead);
                    f.record();
                    // The hits, read back.
                    PrGpuBufferDesc readDesc{.size = outputDesc.size, .memory = PrGpuMemory_Readback};
                    PrGpuBuffer readback{};
                    REQUIRE(prGpuBufferCreate(f.device, &readDesc, &readback) == PrStatus_Ok);
                    PrGpuCommands* commands = nullptr;
                    REQUIRE(prGpuCommandsBegin(f.device, nullptr, &commands));
                    prGpuCommandsCopyBuffer(commands, output, 0, readback, 0, outputDesc.size);
                    gpuSubmitAndWait(commands);
                    Array<TestHit> hits(rayList.count());
                    prMemCopy(hits.data(), prGpuBufferMap(f.device, readback), size_t(outputDesc.size));
                    prGpuBufferRelease(f.device, readback);
                    prGpuBufferRelease(f.device, input);
                    prGpuBufferRelease(f.device, output);

                    Array<uint32_t> firstOf;
                    Array<uint32_t> table = drawsOf(f.render, s, &firstOf);
                    uint32_t ambiguous = 0;
                    uint32_t wrong = 0;
                    uint32_t hitCount = 0;
                    for (uint32_t i = 0; i < rayList.count(); ++i) {
                        RayResult r = rayTrace(s.reference.data(), s.reference.count(), rayList[i], trace.mask,
                            trace.flags, trace.even);
                        if (r.ambiguous) {
                            ++ambiguous;
                            continue;
                        }
                        const TestHit& h = hits[i];
                        bool same = (h.draw != UINT32_MAX) == r.hit;
                        if (same && r.hit) {
                            uint32_t draw = table[firstOf[r.instance] + r.geometry];
                            double tolerance = 1e-4 * (r.t > 1 ? r.t : 1);
                            same = h.draw == draw && h.geometry == r.geometry && h.primitive == r.primitive &&
                                prF64Abs(double(h.t) - r.t) <= tolerance &&
                                rayPointError(r, double(h.b1), double(h.b2)) <= 1e-4 && (h.front != 0) == r.front;
                            ++hitCount;
                        }
                        if (!same && wrong++ < 4) {
                            CAPTURE(i);
                            CAPTURE(r.hit);
                            CAPTURE(r.instance);
                            CAPTURE(r.geometry);
                            CAPTURE(r.primitive);
                            CAPTURE(r.t);
                            CAPTURE(h.draw);
                            CAPTURE(h.geometry);
                            CAPTURE(h.primitive);
                            CAPTURE(h.t);
                            CHECK(same);
                        }
                    }
                    CHECK(wrong == 0);
                    CHECK(hitCount > rayList.count() / 8);
                    CHECK(ambiguous * 100 <= rayList.count());
                }
            }
            PrRenderRaySceneInfo info = prRenderRaySceneInfo(rays);
            CHECK(info.instances == 5);
            // A level for each mesh that an instance draws as it is, and one for the instance that deforms.
            CHECK(info.bottoms == 3);
            CHECK(info.hardware == hardware);
            prRenderContentDestroy(meshes);
            prRenderRaySceneDestroy(rays);
            prRenderSceneDestroy(f.render, s.scene);
        }
    }
}

TEST_SUITE_END();
