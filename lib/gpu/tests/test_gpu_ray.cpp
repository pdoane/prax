// The tests of acceleration structures and ray queries (pr/gpu_ray.h, pr/gpu_ray.slang) on each device that has them:
// hits on analytic triangles, nearest hits that match lib/mesh's BVH on a mesh, instances with transforms that scale
// unevenly and mirror, masks, updates of moved vertices and transforms, candidates decided by the shader's filter, and
// rays traced from a fragment shader. Every hit is compared with a reference on the CPU (harness_ray.h) or with a
// closed form.

#include "pr/array.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/gpu_ray.h"
#include "pr/gpu_select.h"
#include "pr/mem.h"
#include "pr/mesh_bvh.h"
#include "pr/random.h"

#include "gpu/tests/kTestGpuRayShaders.h"
#include "tools/harness/harness_gpu.h"
#include "tools/harness/harness_ray.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

using namespace pr;

namespace {

// The push data of test_gpu_ray.slang.
struct RayPush {
    uint32_t scene;
    uint32_t rays;
    uint32_t hits;
    uint32_t count;
    uint32_t mask;
    uint32_t flags;
    uint32_t any;
    uint32_t filter;
    uint32_t width;
    uint32_t _pad0;
    uint32_t _pad1;
    uint32_t _pad2;
};

// A hit as test_gpu_ray.slang writes it.
struct GpuHit {
    float t;
    uint32_t instance;
    uint32_t geometry;
    uint32_t primitive;
    float b1;
    float b2;
    uint32_t front;
    uint32_t _pad;
};

constexpr uint32_t kMiss = 0xffffffffu;

// A device with ray queries, and the tests' shaders on it.
struct RayDevice {
    PrGpuDevice* device = nullptr;
    PrGpuShaderLibrary* library = nullptr;
    PrGpuPipeline compute{};
    PrGpuPipeline fragment{};

    ~RayDevice() {
        prGpuPipelineRelease(device, compute);
        prGpuPipelineRelease(device, fragment);
        prGpuShaderLibraryDestroy(library);
        prGpuDeviceDestroy(device);
    }
};

// Runs `test` on a device of each backend that has ray queries, and reports which ran.
template <typename Test>
void onEachRayDevice(Test test) {
    for (PrGpuBackend backend = PrGpuBackend_Default + 1; backend < PrGpuBackend_Count; ++backend) {
        if (!gpuTests())
            break;
        RayDevice d;
        PrGpuDeviceOptions options{.validation = true};
        if (gpuDeviceCreate(backend, &options, &d.device) != PrStatus_Ok)
            continue;
        PrStringView name = prBackendName(prGpuSelectInterface(), backend);
        if ((prGpuDeviceInfo(d.device).features & PrGpuFeatureFlag_RayQuery) == 0) {
            MESSAGE("no ray queries on ", name);
            continue;
        }
        REQUIRE(prGpuShaderLibraryCreate(d.device, kTestGpuRayShaders, sizeof(kTestGpuRayShaders), &d.library) ==
            PrStatus_Ok);
        REQUIRE(prGpuPipelineCreateCompute(d.device, d.library, "traceCompute", "trace", &d.compute) == PrStatus_Ok);
        PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(d.library);
        desc.vertex = "coverVertex";
        desc.fragment = "traceFragment";
        desc.topology = PrGpuTopology_TriangleList;
        desc.formats.colorCount = 1;
        desc.formats.color[0] = PrGpuFormat_Rgba8;
        REQUIRE(prGpuPipelineCreateGraphics(d.device, &desc, &d.fragment) == PrStatus_Ok);
        CAPTURE(name);
        MESSAGE("ray queries on ", name);
        test(d);
    }
}

// A mesh on the CPU, its buffers on the device, and its bottom-level structure.
struct TestMesh {
    Array<float> positions;
    Array<uint32_t> indices;
    Array<uint32_t> firstTriangles;
    Array<bool> opaque;
    PrGpuDevice* device = nullptr;
    PrGpuBuffer vertexBuffer{};
    PrGpuBuffer indexBuffer{};
    PrGpuStructure structure{};

    ~TestMesh() {
        if (device == nullptr)
            return;
        prGpuStructureRelease(device, structure);
        prGpuBufferRelease(device, vertexBuffer);
        prGpuBufferRelease(device, indexBuffer);
    }

    uint32_t vertexCount() const {
        return uint32_t(positions.count() / 3);
    }

    RayMesh view() const {
        return RayMesh{
            positions.data(), indices.data(), uint32_t(opaque.count()), firstTriangles.data(),
            opaque.data(),
        };
    }

    // The geometries of the device's buffers.
    Array<PrGpuTriangles> triangles() const {
        Array<PrGpuTriangles> out;
        for (uint32_t g = 0; g < opaque.count(); ++g) {
            out.push(PrGpuTriangles{
                .vertices = vertexBuffer,
                .vertexStride = 12,
                .vertexCount = vertexCount(),
                .indices = indexBuffer,
                .indexOffset = uint64_t(firstTriangles[g]) * 12,
                .triangleCount = firstTriangles[g + 1] - firstTriangles[g],
                .opaque = opaque[g],
            });
        }
        return out;
    }
};

// A unit square in the z = 0 plane from (-1, -1) to (1, 1), of two triangles that run counterclockwise seen from +z.
void makeSquare(TestMesh* mesh) {
    const float positions[] = {-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0};
    const uint32_t indices[] = {0, 1, 2, 0, 2, 3};
    const uint32_t firstTriangles[] = {0, 2};
    const bool opaque[] = {true};
    mesh->positions = Array<float>(positions);
    mesh->indices = Array<uint32_t>(indices);
    mesh->firstTriangles = Array<uint32_t>(firstTriangles);
    mesh->opaque = Array<bool>(opaque);
}

// A sphere of `rows` by `columns` quads, with a radius that varies by up to a tenth and points that are moved at
// random, so that its triangles differ in size and shape. Its upper half is the first geometry and its lower half the
// second. Its triangles run counterclockwise seen from outside.
void makeSphere(TestMesh* mesh, uint32_t rows, uint32_t columns, uint64_t seed) {
    PrRandom random{.state = seed};
    for (uint32_t r = 0; r <= rows; ++r) {
        double theta = 3.141592653589793 * r / rows;
        for (uint32_t c = 0; c <= columns; ++c) {
            double phi = 2 * 3.141592653589793 * c / columns;
            double radius = 1 + 0.1 * prF64Sin(5 * theta) * prF64Sin(3 * phi) + 0.01 * (prRandomF64(&random) - 0.5);
            mesh->positions.push(float(radius * prF64Sin(theta) * prF64Cos(phi)));
            mesh->positions.push(float(radius * prF64Cos(theta)));
            mesh->positions.push(float(-radius * prF64Sin(theta) * prF64Sin(phi)));
        }
    }
    mesh->firstTriangles.push(0);
    for (uint32_t r = 0; r < rows; ++r) {
        if (r == rows / 2)
            mesh->firstTriangles.push(uint32_t(mesh->indices.count() / 3));
        for (uint32_t c = 0; c < columns; ++c) {
            uint32_t a = r * (columns + 1) + c;
            uint32_t b = a + columns + 1;
            mesh->indices.push(a);
            mesh->indices.push(b);
            mesh->indices.push(a + 1);
            mesh->indices.push(a + 1);
            mesh->indices.push(b);
            mesh->indices.push(b + 1);
        }
    }
    mesh->firstTriangles.push(uint32_t(mesh->indices.count() / 3));
    const bool opaque[] = {true, true};
    mesh->opaque = Array<bool>(opaque);
}

// Returns a buffer of the device that holds `bytes`.
PrGpuBuffer upload(PrGpuDevice* device, const void* bytes, uint64_t size, PrGpuBufferUsageFlags usage) {
    PrGpuBufferDesc desc{.size = size, .usage = usage};
    PrGpuBuffer buffer{};
    REQUIRE(prGpuBufferCreate(device, &desc, &buffer) == PrStatus_Ok);
    prGpuBufferUpload(device, buffer, 0, bytes, size);
    return buffer;
}

// Puts the mesh's buffers on the device and makes its bottom level, built with `flags`.
void place(PrGpuDevice* device, TestMesh* mesh, PrGpuStructureFlags flags = 0) {
    mesh->device = device;
    mesh->vertexBuffer =
        upload(device, mesh->positions.data(), mesh->positions.count() * 4, PrGpuBufferUsageFlag_Vertex);
    mesh->indexBuffer = upload(device, mesh->indices.data(), mesh->indices.count() * 4, PrGpuBufferUsageFlag_Index);
    Array<PrGpuTriangles> triangles = mesh->triangles();
    PrGpuStructureDesc desc{
        .kind = PrGpuStructureKind_Bottom,
        .flags = flags,
        .triangles = triangles.data(),
        .geometryCount = uint32_t(triangles.count()),
        .name = "test bottom",
    };
    REQUIRE(prGpuStructureCreate(device, &desc, &mesh->structure) == PrStatus_Ok);
    CHECK(prGpuStructureInfo(device, mesh->structure).bytes > 0);
}

// Records the builds of the meshes' bottom levels, then of the top level of `instances`, and a barrier to the reads of
// rays.
void build(PrGpuCommands* commands, TestMesh* const* meshes, uint32_t meshCount, PrGpuStructure top,
        const Array<PrGpuInstance>& instances, bool update) {
    for (uint32_t i = 0; i < meshCount; ++i) {
        Array<PrGpuTriangles> triangles = meshes[i]->triangles();
        PrGpuStructureBuild b{
            .structure = meshes[i]->structure,
            .update = update,
            .triangles = triangles.data(),
            .geometryCount = uint32_t(triangles.count()),
        };
        prGpuCommandsBuildStructure(commands, &b);
    }
    prGpuCommandsGlobalBarrier(commands, PrGpuAccessFlag_StructureWrite, PrGpuAccessFlag_StructureRead);
    PrGpuStructureBuild b{
        .structure = top,
        .update = update,
        .instances = instances.data(),
        .instanceCount = uint32_t(instances.count()),
    };
    prGpuCommandsBuildStructure(commands, &b);
    prGpuCommandsGlobalBarrier(commands, PrGpuAccessFlag_StructureWrite, PrGpuAccessFlag_ShaderRead);
}

// Returns a top level for `count` instances.
PrGpuStructure makeTop(PrGpuDevice* device, uint32_t count, PrGpuStructureFlags flags = 0) {
    PrGpuStructureDesc desc{.kind = PrGpuStructureKind_Top, .flags = flags, .instanceCount = count, .name = "top"};
    PrGpuStructure top{};
    REQUIRE(prGpuStructureCreate(device, &desc, &top) == PrStatus_Ok);
    return top;
}

// What a trace asks of the shaders.
struct TraceDesc {
    uint32_t mask = 0xff;
    uint32_t flags = 0;
    bool any = false;
    bool even = false;
    bool fragment = false;
};

// Traces rays through a top level, after the work that `before` records, and returns their hits.
template <typename Before>
Array<GpuHit> trace(RayDevice& d, PrGpuStructure top, const Array<RayDesc>& rays, const TraceDesc& t, Before before) {
    uint32_t count = uint32_t(rays.count());
    PrGpuBuffer rayBuffer = upload(d.device, rays.data(), sizeof(RayDesc) * count, 0);
    PrGpuBufferDesc hitDesc{.size = sizeof(GpuHit) * count, .usage = PrGpuBufferUsageFlag_Storage};
    PrGpuBuffer hits{};
    REQUIRE(prGpuBufferCreate(d.device, &hitDesc, &hits) == PrStatus_Ok);
    constexpr uint32_t kWidth = 64;
    RayPush push{
        .scene = top.id,
        .rays = rayBuffer.id,
        .hits = prGpuBufferStorageHandle(d.device, hits),
        .count = count,
        .mask = t.mask,
        .flags = t.flags,
        .any = t.any ? 1u : 0u,
        .filter = t.even ? 1u : 0u,
        .width = kWidth,
    };
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(d.device, nullptr, &commands));
    before(commands);
    PrGpuTexture target{};
    if (t.fragment) {
        PrUVec2 extent{kWidth, (count + kWidth - 1) / kWidth};
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, extent, PrGpuTextureUsageFlag_RenderTarget);
        REQUIRE(prGpuTextureCreate(d.device, &desc, &target) == PrStatus_Ok);
        prGpuCommandsTextureBarrier(commands, target, PrGpuSubresources{}, PrGpuAccessFlag_ShaderRead,
            PrGpuAccessFlag_ColorAttachment);
        PrGpuPassDesc pass = prGpuPassDescColor(target, PrGpuLoad_Clear, PrColor{});
        PrGpuPass* p = prGpuPassBegin(commands, &pass);
        prGpuCommandsSetPipeline(commands, d.fragment);
        prGpuCommandsSetPush(commands, &push, sizeof(push));
        prGpuPassDraw(p, 3, 1, 0, 0);
        prGpuPassEnd(p);
        prGpuCommandsBufferBarrier(commands, hits, PrGpuAccessFlag_FragmentWrite, PrGpuAccessFlag_CopyRead);
    } else {
        prGpuCommandsSetPipeline(commands, d.compute);
        prGpuCommandsSetPush(commands, &push, sizeof(push));
        prGpuCommandsDispatch(commands, PrGpuExtent{(count + 63) / 64, 1, 1});
        prGpuCommandsBufferBarrier(commands, hits, PrGpuAccessFlag_ComputeWrite, PrGpuAccessFlag_CopyRead);
    }
    PrGpuBufferDesc readDesc{.size = hitDesc.size, .memory = PrGpuMemory_Readback};
    PrGpuBuffer readback{};
    REQUIRE(prGpuBufferCreate(d.device, &readDesc, &readback) == PrStatus_Ok);
    prGpuCommandsCopyBuffer(commands, hits, 0, readback, 0, hitDesc.size);
    gpuSubmitAndWait(commands);
    Array<GpuHit> out(count);
    prMemCopy(out.data(), prGpuBufferMap(d.device, readback), sizeof(GpuHit) * count);
    prGpuBufferRelease(d.device, readback);
    prGpuBufferRelease(d.device, hits);
    prGpuBufferRelease(d.device, rayBuffer);
    prGpuTextureRelease(d.device, target);
    return out;
}

// Returns `count` rays from points on a sphere of `radius` toward points of the box from -`reach` to `reach`, with
// directions of lengths from 0.5 to 2, so that a hit's distance is measured in the direction's lengths.
Array<RayDesc> randomRays(uint32_t count, float radius, float reach, uint64_t seed) {
    PrRandom random{.state = seed};
    Array<RayDesc> rays;
    for (uint32_t i = 0; i < count; ++i) {
        float o[3];
        float length = 0;
        do {
            for (float& c : o)
                c = prRandomF32Between(&random, -1, 1);
            length = float(prF64Sqrt(double(o[0] * o[0] + o[1] * o[1] + o[2] * o[2])));
        } while (length < 0.1f || length > 1);
        float scale = prRandomF32Between(&random, 0.5f, 2);
        RayDesc ray{.tMin = 0, .tMax = 1000};
        float d[3];
        float dl = 0;
        for (int c = 0; c < 3; ++c) {
            ray.origin[c] = o[c] / length * radius;
            d[c] = prRandomF32Between(&random, -reach, reach) - ray.origin[c];
            dl += d[c] * d[c];
        }
        dl = float(prF64Sqrt(double(dl)));
        for (int c = 0; c < 3; ++c)
            ray.direction[c] = d[c] / dl * scale;
        rays.push(ray);
    }
    return rays;
}

// Checks the GPU's hits against the reference, skipping the rays that the reference calls ambiguous, of which there are
// few. A hit matches if it is on the same triangle at the same distance, and its barycentrics place it within 1e-4 of
// the reference's point, which tolerates the larger error of a sliver's barycentrics. Returns the number of rays that
// hit.
uint32_t compare(const Array<GpuHit>& hits, const Array<RayDesc>& rays, const RayInstance* instances,
        uint32_t instanceCount, const TraceDesc& t) {
    uint32_t ambiguous = 0;
    uint32_t hitCount = 0;
    uint32_t wrong = 0;
    for (uint32_t i = 0; i < rays.count(); ++i) {
        RayResult r = rayTrace(instances, instanceCount, rays[i], t.mask, t.flags, t.even, t.any);
        if (r.ambiguous) {
            ++ambiguous;
            continue;
        }
        const GpuHit& h = hits[i];
        bool hit = h.instance != kMiss;
        bool same = hit == r.hit;
        if (same && hit && !t.any) {
            double tolerance = 1e-4 * (r.t > 1 ? r.t : 1);
            same = h.instance == r.instance && h.geometry == r.geometry && h.primitive == r.primitive &&
                prF64Abs(double(h.t) - r.t) <= tolerance && rayPointError(r, double(h.b1), double(h.b2)) <= 1e-4 &&
                (h.front != 0) == r.front;
        }
        if (!same && wrong++ < 8) {
            CAPTURE(i);
            CAPTURE(r.hit);
            CAPTURE(r.t);
            CAPTURE(r.instance);
            CAPTURE(r.primitive);
            CAPTURE(r.b1);
            CAPTURE(r.b2);
            CAPTURE(r.front);
            CAPTURE(h.t);
            CAPTURE(h.instance);
            CAPTURE(h.primitive);
            CAPTURE(h.b1);
            CAPTURE(h.b2);
            CAPTURE(h.front);
            CHECK(same);
        }
        hitCount += r.hit ? 1 : 0;
    }
    CHECK(wrong == 0);
    // Few rays pass within the tolerance of an edge.
    CHECK(ambiguous * 100 <= rays.count());
    return hitCount;
}

// Returns the transform that scales by `s`, turns about y by `angle` radians, then moves by `t`.
PrAffine3 placement(PrVec3 s, float angle, PrVec3 t) {
    float c = float(prF64Cos(double(angle)));
    float n = float(prF64Sin(double(angle)));
    return PrAffine3{{{c * s.x, 0, n * s.z, t.x}, {0, s.y, 0, t.y}, {-n * s.x, 0, c * s.z, t.z},}};
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("gpu ray" * doctest::skip(!gpuTests()));

TEST_CASE("a ray query hits a square at the distance, the barycentrics and the face that its plane gives") {
    onEachRayDevice([](RayDevice& d) {
        TestMesh square;
        makeSquare(&square);
        place(d.device, &square);
        PrGpuStructure top = makeTop(d.device, 1);
        const PrGpuInstance placed[] = {
            PrGpuInstance{.transform = prAffine3Identity(), .id = 42, .mask = 1, .structure = square.structure},
        };
        Array<PrGpuInstance> instances(placed);
        // Rays down from z = 3 and up from z = -3 through a grid of points, with directions of length 2.
        Array<RayDesc> rays;
        for (int side = 0; side < 2; ++side) {
            for (int y = 0; y < 9; ++y) {
                for (int x = 0; x < 9; ++x) {
                    float z = side == 0 ? 3.0f : -3.0f;
                    // The rows are offset from the columns, so that no ray meets the diagonal.
                    RayDesc ray{
                        .origin = {-1.1f + 0.27f * float(x), -1.07f + 0.27f * float(y), z},
                        .tMin = 0,
                        .direction = {0, 0, side == 0 ? -2.0f : 2.0f},
                        .tMax = 100,
                    };
                    rays.push(ray);
                }
            }
        }
        TestMesh* meshes[] = {&square};
        Array<GpuHit> hits = trace(d, top, rays, TraceDesc{}, [&](PrGpuCommands* c) {
            build(c, meshes, 1, top, instances, false);
        });
        for (uint32_t i = 0; i < rays.count(); ++i) {
            CAPTURE(i);
            double x = double(rays[i].origin[0]);
            double y = double(rays[i].origin[1]);
            bool inside = prF64Abs(x) < 1 && prF64Abs(y) < 1;
            REQUIRE((hits[i].instance != kMiss) == inside);
            if (!inside)
                continue;
            // The first triangle has corners (-1, -1), (1, -1) and (1, 1), and the second (-1, -1), (1, 1), (-1, 1).
            bool first = y < x;
            double b1 = (x + 1) / 2;
            double b2 = (y - x) / 2;
            if (first) {
                b1 = (x - y) / 2;
                b2 = (y + 1) / 2;
            }
            CHECK(hits[i].instance == 42);
            CHECK(hits[i].geometry == 0);
            CHECK(hits[i].primitive == (first ? 0u : 1u));
            CHECK(prF64Abs(double(hits[i].t) - 1.5) < 1e-5);
            CHECK(prF64Abs(double(hits[i].b1) - b1) < 1e-5);
            CHECK(prF64Abs(double(hits[i].b2) - b2) < 1e-5);
            CHECK((hits[i].front != 0) == (rays[i].origin[2] > 0));
        }
        // Culling, the range and the mask each remove the hits that they should.
        struct Case {
            TraceDesc trace;
            float tMin;
            float tMax;
            bool hitsAbove;
            bool hitsBelow;
        };
        const Case cases[] = {
            {TraceDesc{.flags = kRayCullBack}, 0, 100, true, false},
            {TraceDesc{.flags = kRayCullFront}, 0, 100, false, true},
            {TraceDesc{}, 0, 1.4f, false, false},
            {TraceDesc{}, 1.6f, 100, false, false},
            {TraceDesc{.mask = 2}, 0, 100, false, false},
            {TraceDesc{.any = true}, 0, 100, true, true},
        };
        for (const Case& k : cases) {
            Array<RayDesc> ranged = rays;
            for (RayDesc& ray : ranged) {
                ray.tMin = k.tMin;
                ray.tMax = k.tMax;
            }
            Array<GpuHit> h = trace(d, top, ranged, k.trace, [](PrGpuCommands*) {});
            for (uint32_t i = 0; i < ranged.count(); ++i) {
                bool inside = prF64Abs(double(ranged[i].origin[0])) < 1 && prF64Abs(double(ranged[i].origin[1])) < 1;
                bool expected = inside && (ranged[i].origin[2] > 0 ? k.hitsAbove : k.hitsBelow);
                CHECK((h[i].instance != kMiss) == expected);
            }
        }
        prGpuStructureRelease(d.device, top);
    });
}

TEST_CASE("nearest hits on a mesh match lib/mesh's BVH and the reference") {
    onEachRayDevice([](RayDevice& d) {
        TestMesh sphere;
        makeSphere(&sphere, 48, 96, 1);
        place(d.device, &sphere);
        PrGpuStructure top = makeTop(d.device, 1);
        const PrGpuInstance placed[] = {
            PrGpuInstance{.transform = prAffine3Identity(), .id = 7, .mask = 1, .structure = sphere.structure},
        };
        Array<PrGpuInstance> instances(placed);
        Array<RayDesc> rays = randomRays(8192, 4, 1.2f, 2);
        // Some rays start inside the sphere, and meet its back faces.
        Array<RayDesc> inner = randomRays(2048, 0.3f, 1.5f, 3);
        for (const RayDesc& ray : inner)
            rays.push(ray);
        TestMesh* meshes[] = {&sphere};
        Array<GpuHit> hits = trace(d, top, rays, TraceDesc{}, [&](PrGpuCommands* c) {
            build(c, meshes, 1, top, instances, false);
        });
        RayMesh view = sphere.view();
        RayInstance reference{.transform = prAffine3Identity(), .id = 7, .mask = 1, .mesh = &view};
        CHECK(compare(hits, rays, &reference, 1, TraceDesc{}) > rays.count() / 2);

        // lib/mesh's BVH is the reference for the triangles that it hits. The sphere's triangles are numbered across
        // its two geometries there.
        uint32_t triangleCount = uint32_t(sphere.indices.count() / 3);
        Array<PrMeshBvhNode> nodes(prMeshBvhMaxNodes(triangleCount));
        Array<uint32_t> order(triangleCount);
        PrMeshAttributeView positions{sphere.positions.data(), sphere.vertexCount(), 12, prMeshFormatFloat32(3)};
        PrMeshIndexView indices{sphere.indices.data(), uint32_t(sphere.indices.count()), PrMeshIndexType_U32};
        PrMeshBvhView bvh{};
        REQUIRE(prMeshBvhBuild(positions, indices, nodes.data(), order.data(), &bvh) == PrStatus_Ok);
        uint32_t checked = 0;
        for (uint32_t i = 0; i < rays.count(); ++i) {
            RayResult r = rayTrace(&reference, 1, rays[i], 0xff, 0, false);
            if (r.ambiguous)
                continue;
            const RayDesc& ray = rays[i];
            PrMeshRay meshRay{
                {ray.origin[0], ray.origin[1], ray.origin[2]}, ray.tMin,
                {ray.direction[0], ray.direction[1], ray.direction[2]}, ray.tMax,
            };
            PrMeshRayHit meshHit{};
            bool hit = prMeshBvhIntersect(bvh, positions, indices, meshRay, &meshHit);
            REQUIRE(hit == (hits[i].instance != kMiss));
            if (!hit)
                continue;
            uint32_t geometry = hits[i].geometry;
            CHECK(meshHit.triangle == sphere.firstTriangles[geometry] + hits[i].primitive);
            CHECK(prF64Abs(double(meshHit.t - hits[i].t)) <= 1e-4 * double(meshHit.t > 1 ? meshHit.t : 1));
            CHECK(prF64Abs(double(meshHit.barycentrics.x - hits[i].b1)) <= 1e-3);
            CHECK(prF64Abs(double(meshHit.barycentrics.y - hits[i].b2)) <= 1e-3);
            ++checked;
        }
        CHECK(checked > rays.count() / 2);

        // The rays per second of a larger trace, for the report.
        Array<RayDesc> many = randomRays(1u << 20, 4, 1.2f, 4);
        PrGpuBuffer rayBuffer = upload(d.device, many.data(), sizeof(RayDesc) * many.count(), 0);
        PrGpuBufferDesc hitDesc{.size = sizeof(GpuHit) * many.count(), .usage = PrGpuBufferUsageFlag_Storage};
        PrGpuBuffer hitBuffer{};
        REQUIRE(prGpuBufferCreate(d.device, &hitDesc, &hitBuffer) == PrStatus_Ok);
        RayPush push{
            .scene = top.id,
            .rays = rayBuffer.id,
            .hits = prGpuBufferStorageHandle(d.device, hitBuffer),
            .count = uint32_t(many.count()),
            .mask = 0xff,
        };
        double best = 0;
        for (int run = 0; run < 3; ++run) {
            PrGpuCommands* commands = nullptr;
            REQUIRE(prGpuCommandsBegin(d.device, nullptr, &commands));
            prGpuCommandsSetPipeline(commands, d.compute);
            prGpuCommandsSetPush(commands, &push, sizeof(push));
            prGpuCommandsDispatch(commands, PrGpuExtent{push.count / 64, 1, 1});
            double seconds = gpuSubmitAndWait(commands);
            if (seconds > 0 && (best == 0 || seconds < best))
                best = seconds;
        }
        if (best > 0)
            MESSAGE("nearest hits of ", many.count(), " rays on ", triangleCount, " triangles: ",
                double(many.count()) / best / 1e6, " million rays per second");
        prGpuBufferRelease(d.device, rayBuffer);
        prGpuBufferRelease(d.device, hitBuffer);
        prGpuStructureRelease(d.device, top);
    });
}

TEST_CASE("instances place their structures by transforms that scale unevenly and mirror, and masks select them") {
    onEachRayDevice([](RayDevice& d) {
        TestMesh sphere;
        makeSphere(&sphere, 16, 32, 5);
        place(d.device, &sphere);
        TestMesh square;
        makeSquare(&square);
        place(d.device, &square);
        // A floor of the square, which turns from z to y.
        PrAffine3 floor{{{3, 0, 0, 0}, {0, 0, -1, -1.5f}, {0, -3, 0, 0}}};
        const PrGpuInstance placed[] = {
            {
                .transform = placement(PrVec3{1, 1, 1}, 0, PrVec3{-2, 0, 0}),
                .id = 1,
                .mask = 1,
                .structure = sphere.structure,
            },
            {
                .transform = placement(PrVec3{0.5f, 1.5f, 1}, 0.7f, PrVec3{2, 0, 0}),
                .id = 2,
                .mask = 2,
                .structure = sphere.structure,
            },
            {
                .transform = placement(PrVec3{-1, 0.8f, 1.2f}, -0.4f, PrVec3{0, 1.5f, 0.5f}),
                .id = 3,
                .mask = 4,
                .structure = sphere.structure,
            },
            {.transform = floor, .id = 4, .mask = 8, .structure = square.structure},
        };
        Array<PrGpuInstance> instances(placed);
        PrGpuStructure top = makeTop(d.device, uint32_t(instances.count()));
        RayMesh sphereView = sphere.view();
        RayMesh squareView = square.view();
        RayInstance reference[4];
        for (uint32_t i = 0; i < 4; ++i) {
            reference[i] = RayInstance{
                instances[i].transform, instances[i].id, instances[i].mask, instances[i].flags,
                i == 3 ? &squareView : &sphereView,
            };
        }
        Array<RayDesc> rays = randomRays(8192, 8, 3, 6);
        TestMesh* meshes[] = {&sphere, &square};
        bool built = false;
        const TraceDesc traces[] = {
            TraceDesc{},
            TraceDesc{.mask = 0x5},
            TraceDesc{.mask = 0x2},
            TraceDesc{.flags = kRayCullBack},
            TraceDesc{.mask = 0xa, .any = true},
        };
        for (const TraceDesc& t : traces) {
            CAPTURE(t.mask);
            CAPTURE(t.flags);
            Array<GpuHit> hits = trace(d, top, rays, t, [&](PrGpuCommands* c) {
                if (!built)
                    build(c, meshes, 2, top, instances, false);
                built = true;
            });
            CHECK(compare(hits, rays, reference, 4, t) > 0);
        }
        prGpuStructureRelease(d.device, top);
    });
}

TEST_CASE("an update refits a bottom level to moved vertices and a top level to new transforms, through a graph") {
    onEachRayDevice([](RayDevice& d) {
        TestMesh sphere;
        makeSphere(&sphere, 24, 48, 7);
        place(d.device, &sphere, PrGpuStructureFlag_Update);
        const PrGpuInstance placed[] = {
            {
                .transform = placement(PrVec3{1, 1, 1}, 0, PrVec3{-1.2f, 0, 0}),
                .id = 1,
                .mask = 1,
                .structure = sphere.structure,
            },
            {
                .transform = placement(PrVec3{1, 1, 1}, 0, PrVec3{1.2f, 0, 0}),
                .id = 2,
                .mask = 1,
                .structure = sphere.structure,
            },
        };
        Array<PrGpuInstance> instances(placed);
        PrGpuStructure top = makeTop(d.device, 2, PrGpuStructureFlag_Update);
        Array<RayDesc> rays = randomRays(8192, 6, 2.5f, 8);
        PrGpuGraph* graph = prGpuGraphCreate(d.device, nullptr);
        for (int frame = 0; frame < 3; ++frame) {
            CAPTURE(frame);
            if (frame > 0) {
                // The sphere swells along a wave, and the instances turn and move apart.
                for (uint32_t v = 0; v < sphere.vertexCount(); ++v) {
                    float* p = &sphere.positions[v * 3];
                    float s = 1 + 0.15f * float(prF64Sin(double(4 * p[1] + float(frame))));
                    p[0] *= s;
                    p[2] *= s;
                }
                prGpuBufferUpload(d.device, sphere.vertexBuffer, 0, sphere.positions.data(), sphere.positions.count() * 4);
                instances[0].transform = placement(PrVec3{1, 1, 1}, 0.3f * float(frame), PrVec3{-1.5f, 0.2f, 0});
                instances[1].transform = placement(PrVec3{1.2f, 0.8f, 1}, -0.2f * float(frame), PrVec3{1.5f, 0, 0});
            }
            bool update = frame > 0;
            Array<GpuHit> hits = trace(d, top, rays, TraceDesc{}, [&](PrGpuCommands* commands) {
                prGpuGraphBegin(graph);
                PrGpuGraphBuffer vertices = prGpuGraphImportBuffer(graph, sphere.vertexBuffer,
                    PrGpuAccessFlag_ShaderRead);
                PrGpuGraphStructure bottom = prGpuGraphImportStructure(graph, sphere.structure,
                    PrGpuAccessFlag_ShaderRead);
                PrGpuGraphStructure topLevel = prGpuGraphImportStructure(graph, top, PrGpuAccessFlag_ShaderRead);
                struct Context {
                    TestMesh* sphere;
                    PrGpuStructure top;
                    Array<PrGpuInstance>* instances;
                    bool update;
                };
                Context context{&sphere, top, &instances, update};
                PrGpuGraphPass buildBottom = prGpuGraphAddWork(graph, "build bottom", [](void* c, PrGpuCommands* cb) {
                    Context& x = *static_cast<Context*>(c);
                    Array<PrGpuTriangles> triangles = x.sphere->triangles();
                    PrGpuStructureBuild b{
                        .structure = x.sphere->structure,
                        .update = x.update,
                        .triangles = triangles.data(),
                        .geometryCount = uint32_t(triangles.count()),
                    };
                    prGpuCommandsBuildStructure(cb, &b);
                }, &context);
                prGpuGraphUseBuffer(graph, buildBottom, vertices, PrGpuAccessFlag_StructureInput);
                prGpuGraphUseStructure(graph, buildBottom, bottom, PrGpuAccessFlag_StructureWrite);
                PrGpuGraphPass buildTop = prGpuGraphAddWork(graph, "build top", [](void* c, PrGpuCommands* cb) {
                    Context& x = *static_cast<Context*>(c);
                    PrGpuStructureBuild b{
                        .structure = x.top,
                        .update = x.update,
                        .instances = x.instances->data(),
                        .instanceCount = x.instances->count(),
                    };
                    prGpuCommandsBuildStructure(cb, &b);
                }, &context);
                prGpuGraphUseStructure(graph, buildTop, bottom, PrGpuAccessFlag_StructureRead);
                prGpuGraphUseStructure(graph, buildTop, topLevel, PrGpuAccessFlag_StructureWrite);
                prGpuGraphLeaveStructure(graph, topLevel, PrGpuAccessFlag_ShaderRead);
                prGpuGraphLeaveStructure(graph, bottom, PrGpuAccessFlag_ShaderRead);
                PrGpuGraphStats stats = prGpuGraphRecord(graph, commands);
                CHECK(stats.passes == 2);
                CHECK(prGpuGraphErrorCount(graph) == 0);
            });
            RayMesh view = sphere.view();
            RayInstance reference[2] = {
                {instances[0].transform, 1, 1, 0, &view},
                {instances[1].transform, 2, 1, 0, &view},
            };
            CHECK(compare(hits, rays, reference, 2, TraceDesc{}) > 0);
        }
        prGpuGraphDestroy(graph);
        prGpuStructureRelease(d.device, top);
    });
}

TEST_CASE("candidates of geometries that are not opaque reach the shader's filter, unless a flag makes them opaque") {
    onEachRayDevice([](RayDevice& d) {
        // The sphere's upper half is opaque and its lower half is not, as an alpha-masked material's would be.
        TestMesh sphere;
        makeSphere(&sphere, 16, 32, 9);
        const bool halves[] = {true, false};
        sphere.opaque = Array<bool>(halves);
        place(d.device, &sphere);
        TestMesh square;
        makeSquare(&square);
        place(d.device, &square);
        const PrGpuInstance placed[] = {
            {
                .transform = placement(PrVec3{1, 1, 1}, 0, PrVec3{-1.5f, 0, 0}),
                .id = 1,
                .mask = 1,
                .structure = sphere.structure,
            },
            {
                .transform = placement(PrVec3{1, 1, 1}, 0.5f, PrVec3{1.5f, 0, 0}),
                .id = 2,
                .mask = 1,
                .flags = PrGpuInstanceFlag_ForceOpaque,
                .structure = sphere.structure,
            },
            {
                .transform = placement(PrVec3{2, 2, 1}, 0, PrVec3{0, 0, -2}),
                .id = 3,
                .mask = 1,
                .flags = PrGpuInstanceFlag_ForceCandidate,
                .structure = square.structure,
            },
        };
        Array<PrGpuInstance> instances(placed);
        PrGpuStructure top = makeTop(d.device, uint32_t(instances.count()));
        RayMesh sphereView = sphere.view();
        RayMesh squareView = square.view();
        RayInstance reference[3];
        for (uint32_t i = 0; i < 3; ++i) {
            reference[i] = RayInstance{
                instances[i].transform, instances[i].id, instances[i].mask, instances[i].flags,
                i == 2 ? &squareView : &sphereView,
            };
        }
        Array<RayDesc> rays = randomRays(8192, 6, 2.5f, 10);
        TestMesh* meshes[] = {&sphere, &square};
        bool built = false;
        const TraceDesc traces[] = {
            TraceDesc{.even = true},
            TraceDesc{.any = true, .even = true},
            TraceDesc{.flags = kRayOpaque, .even = true},
            TraceDesc{},
        };
        for (const TraceDesc& t : traces) {
            CAPTURE(t.any);
            CAPTURE(t.flags);
            Array<GpuHit> hits = trace(d, top, rays, t, [&](PrGpuCommands* c) {
                if (!built)
                    build(c, meshes, 2, top, instances, false);
                built = true;
            });
            CHECK(compare(hits, rays, reference, 3, t) > 0);
        }
        prGpuStructureRelease(d.device, top);
    });
}

TEST_CASE("a fragment shader traces rays as a compute shader does") {
    onEachRayDevice([](RayDevice& d) {
        TestMesh sphere;
        makeSphere(&sphere, 16, 32, 11);
        const bool halves[] = {true, false};
        sphere.opaque = Array<bool>(halves);
        place(d.device, &sphere);
        const PrGpuInstance placed[] = {
            {
                .transform = placement(PrVec3{1, 2, 1}, 0.3f, PrVec3{0, 0, 0}),
                .id = 5,
                .mask = 1,
                .structure = sphere.structure,
            },
        };
        Array<PrGpuInstance> instances(placed);
        PrGpuStructure top = makeTop(d.device, 1);
        RayMesh view = sphere.view();
        RayInstance reference{instances[0].transform, 5, 1, 0, &view};
        Array<RayDesc> rays = randomRays(4096, 5, 2, 12);
        TestMesh* meshes[] = {&sphere};
        TraceDesc t{.even = true, .fragment = true};
        Array<GpuHit> hits = trace(d, top, rays, t, [&](PrGpuCommands* c) {
            build(c, meshes, 1, top, instances, false);
        });
        CHECK(compare(hits, rays, &reference, 1, t) > 0);
        prGpuStructureRelease(d.device, top);
    });
}

TEST_SUITE_END();
