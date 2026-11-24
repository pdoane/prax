// Ray scenes (pr/render_rays.h): the bottom levels of a scene's meshes and of its deforming instances, the top level
// over its instances, and the frame's work that keeps them up to date, as the device's acceleration structures or as a
// scene in one buffer (pr/render_ray_records.h).
//
// Both forms keep a table of draws in a buffer, by ray instance: the scene's draw of each of the instance's parts. A
// ray instance's id is its first entry, so a hit's instance id and geometry give its draw.
//
// The scene in buffers lays out its bottom levels first, then the draws, the top level and the instances. The bottom
// levels move only when a level is added or removed, so a frame whose instances move uploads the part after them alone.
// An upload of the bottom levels resets the triangles of a deforming instance to its mesh's, so that frame refits every
// such instance.

#include "pr/render_rays.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/float.h"
#include "pr/gpu_ray.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/render_frame.h"
#include "pr/render_mesh_content.h"

#include "render/src/kRenderRayRefitShaders.h"
#include "render/src/kRenderRayRefitSlotShaders.h"
#include "render/src/render.h"
#include "render/src/render_ray_bvh.h"
#include "render/src/render_ray_refit_slots.h"

namespace pr_impl {

namespace {

// The bytes of a vertex of a mesh's geometry, which a level reads its positions from.
constexpr uint32_t kGeometryStride = uint32_t(sizeof(PrRenderGeometryRecord));

// A bottom level: of a mesh, or of an instance that deforms, by its deformation, and what the level was made from.
struct RayBottom {
    uint32_t mesh;
    uint32_t meshSerial;
    uint32_t deformation;       // zero for a mesh's own level
    uint32_t firstPart;         // the parts that the level's geometries are, among the renderer's
    uint32_t partCount;
    bool used;                  // an instance of the frame uses the level

    // The device's structure, and whether it holds the level yet.
    PrGpuStructure structure;
    bool built;

    // In the scene in buffers: where the level's nodes, triangles, ranges and geometries lie, in bytes, and how many
    // there are.
    uint32_t nodes;
    uint32_t nodeCount;
    uint32_t triangles;
    uint32_t triangleCount;
    uint32_t ranges;
    uint32_t geometries;
};

// An instance of the top level, as the frame found it.
struct RayInstance {
    PrGpuInstance instance;
    uint32_t record;            // the instance's id in its scene
    uint32_t bottom;            // by index among the scene's bottom levels
    RenderRayBox box;
};

// The refit of one deforming instance's level in buffers, as the graph records it.
struct RefitPush {
    uint32_t data;
    uint32_t vertices;
    uint32_t indices;
    uint32_t triangles;
    uint32_t triangleCount;
    uint32_t nodes;
    uint32_t nodeCount;
    uint32_t ranges;
    uint32_t geometries;
    uint32_t _pad0;
    uint32_t _pad1;
    uint32_t _pad2;
};

struct RayScene {
    PrRender* render;
    PrRenderScene scene;
    bool hardware;

    PrGpuShaderLibrary* PR_NULLABLE refitLibrary;
    PrGpuPipeline refitTriangles;
    PrGpuPipeline refitNodes;

    RawArray<RayBottom> bottoms;
    bool bottomsMoved;          // a level was added or removed since the bottom levels were laid out

    // The previous frame's instances, which tell whether the top level is built again.
    RawArray<PrGpuInstance> instances;

    // The buffer of the draws, and of the scene in buffers, its bytes on the CPU, and where the part after the bottom
    // levels starts.
    RenderRecordBuffer data;
    RawArray<uint8_t> bytes;
    uint32_t tail;

    PrGpuStructure top;
    uint32_t topCapacity;       // the instances that `top` was made for
    PrRenderRayRecord record;
    PrRenderRaySceneInfo info;
};

// Returns the index among a scene's bottom levels of the one that `mesh` and `deformation` name, which the call adds if
// the scene has none, or one made for an older serial of the mesh.
uint32_t bottomOf(RayScene* s, uint32_t mesh, uint32_t serial, uint32_t deformation, uint32_t firstPart,
        uint32_t partCount) {
    for (uint32_t i = 0; i < s->bottoms.count; ++i) {
        RayBottom& b = s->bottoms.data[i];
        if (b.mesh == mesh && b.deformation == deformation) {
            if (b.meshSerial == serial && b.firstPart == firstPart && b.partCount == partCount)
                return i;
            prGpuStructureRelease(prRenderDevice(s->render), b.structure);
            b = RayBottom{
                .mesh = mesh,
                .meshSerial = serial,
                .deformation = deformation,
                .firstPart = firstPart,
                .partCount = partCount,
            };
            s->bottomsMoved = true;
            return i;
        }
    }
    s->bottoms.push(RayBottom{
        .mesh = mesh,
        .meshSerial = serial,
        .deformation = deformation,
        .firstPart = firstPart,
        .partCount = partCount,
    });
    s->bottomsMoved = true;
    return s->bottoms.count - 1;
}

// Returns the geometries of a level: its parts' triangles, in the buffers that the parts name.
void geometriesOf(const Render* r, const RayBottom& b, uint32_t vertexCount, RawArray<PrGpuTriangles>* out) {
    out->clear();
    for (uint32_t p = 0; p < b.partCount; ++p) {
        const PrRenderPartRecord& part = r->parts.data[b.firstPart + p];
        out->push(PrGpuTriangles{
            .vertices = PrGpuBuffer{part.geometry},
            .vertexOffset = uint64_t(part.firstVertex) * kGeometryStride,
            .vertexStride = kGeometryStride,
            .vertexCount = vertexCount,
            .indices = PrGpuBuffer{part.indices},
            .indexOffset = uint64_t(part.firstIndex) * kPrRenderIndexBytes,
            .triangleCount = part.indexCount / 3,
            .opaque = false,
        });
    }
}

// Returns the box of the world that holds a sphere of an instance's mesh.
RenderRayBox sphereBox(const PrRenderInstanceRecord& instance, const PrRenderVec4& sphere) {
    const PrRenderVec4* w = instance.world;
    float scale = 0;
    for (int c = 0; c < 3; ++c) {
        const float column[3] = {(&w[0].x)[c], (&w[1].x)[c], (&w[2].x)[c]};
        scale = prF32Max(scale, column[0] * column[0] + column[1] * column[1] + column[2] * column[2]);
    }
    float radius = sphere.w * prF32Sqrt(scale);
    RenderRayBox box{};
    for (int row = 0; row < 3; ++row) {
        float center = w[row].x * sphere.x + w[row].y * sphere.y + w[row].z * sphere.z + w[row].w;
        box.min[row] = center - radius;
        box.max[row] = center + radius;
    }
    return box;
}

// Returns the box of the world that holds a level in buffers' root box, moved by an instance.
RenderRayBox rootBox(const PrRenderInstanceRecord& instance, const PrRenderRayNode& root) {
    const PrRenderVec4* w = instance.world;
    RenderRayBox box{};
    for (int row = 0; row < 3; ++row) {
        const float m[4] = {w[row].x, w[row].y, w[row].z, w[row].w};
        box.min[row] = m[3];
        box.max[row] = m[3];
        for (int c = 0; c < 3; ++c) {
            float a = m[c] * root.min[c];
            float b = m[c] * root.max[c];
            box.min[row] += prF32Min(a, b);
            box.max[row] += prF32Max(a, b);
        }
    }
    return box;
}

// Returns the mask of a ray instance: the instance's first seven bits of visibility, and its shadow's bit as the
// eighth.
uint8_t maskOf(uint32_t visibility) {
    uint32_t mask = visibility & 0x7fu;
    if ((visibility & kPrRenderVisibilityShadow) != 0)
        mask |= 0x80u;
    return uint8_t(mask);
}

// Appends `size` bytes of `data` to the scene's bytes, at a multiple of 16, or zeros for null data, and returns where
// they start.
uint32_t appendBytes(RayScene* s, const void* PR_NULLABLE data, size_t size) {
    uint32_t at = uint32_t(alignUp(uint64_t(s->bytes.count), uint64_t(16)));
    renderArrayGrow(&s->bytes, at + uint32_t(size));
    if (size != 0 && data != nullptr)
        prMemCopy(s->bytes.data + at, data, size);
    return at;
}

// Lays out the bottom levels of the scene in buffers again, at the start of its bytes.
void layoutBottoms(RayScene* s) {
    const Render* r = s->render;
    s->bytes.clear();
    for (uint32_t i = 0; i < s->bottoms.count; ++i) {
        RayBottom& b = s->bottoms.data[i];
        const RenderRayMesh* mesh = r->meshes.data[b.mesh].rays;
        if (mesh == nullptr || mesh->nodes.count == 0) {
            b.nodeCount = 0;
            b.triangleCount = 0;
            continue;
        }
        b.nodeCount = mesh->nodes.count;
        b.triangleCount = mesh->triangles.count;
        b.nodes = appendBytes(s, mesh->nodes.data, sizeof(PrRenderRayNode) * mesh->nodes.count);
        b.triangles = appendBytes(s, mesh->triangles.data, sizeof(PrRenderRayTriangle) * mesh->triangles.count);
        if (b.deformation == 0)
            continue;
        // A deforming level's ranges, and where each of its parts' indices and vertices start.
        b.ranges = appendBytes(s, mesh->ranges.data, sizeof(uint32_t) * mesh->ranges.count);
        RawArray<uint32_t> geometries{};
        for (uint32_t p = 0; p < b.partCount; ++p) {
            const PrRenderPartRecord& part = r->parts.data[b.firstPart + p];
            geometries.push(part.firstIndex);
            geometries.push(part.firstVertex);
        }
        b.geometries = appendBytes(s, geometries.data, sizeof(uint32_t) * geometries.count);
        geometries.reset();
    }
    s->tail = uint32_t(alignUp(uint64_t(s->bytes.count), uint64_t(16)));
}

// What the frame's work on the device's structures records: the levels to build or refit, and the top level's build.
struct StructureWork {
    RayScene* scene;
    const uint32_t* builds;         // by index among the scene's bottom levels
    uint32_t buildCount;
    const uint32_t* refits;
    uint32_t refitCount;
    const PrGpuInstance* instances;
    uint32_t instanceCount;
    bool buildsTop;
};

// Records the builds of the bottom levels, then the build of the top level, with a barrier between them. The work is
// one pass of the graph, which declares the top level that it writes.
void recordStructures(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const StructureWork& w = *static_cast<const StructureWork*>(context);
    RayScene* s = w.scene;
    const Render* r = s->render;
    RawArray<PrGpuTriangles> triangles{};
    for (uint32_t pass = 0; pass < 2; ++pass) {
        const uint32_t* list = pass == 0 ? w.builds : w.refits;
        uint32_t count = pass == 0 ? w.buildCount : w.refitCount;
        for (uint32_t i = 0; i < count; ++i) {
            RayBottom& b = s->bottoms.data[list[i]];
            uint32_t vertexCount = r->meshes.data[b.mesh].vertexCount;
            geometriesOf(r, b, vertexCount, &triangles);
            PrGpuStructureBuild build{
                .structure = b.structure,
                .update = pass == 1,
                .triangles = triangles.data,
                .geometryCount = triangles.count,
            };
            prGpuCommandsBuildStructure(commands, &build);
            b.built = true;
        }
    }
    triangles.reset();
    if (!w.buildsTop)
        return;
    prGpuCommandsGlobalBarrier(commands, PrGpuAccessFlag_StructureWrite, PrGpuAccessFlag_StructureRead);
    PrGpuStructureBuild build{.structure = s->top, .instances = w.instances, .instanceCount = w.instanceCount};
    prGpuCommandsBuildStructure(commands, &build);
}

// What the frame's refits of levels in buffers record.
struct RefitWork {
    RayScene* scene;
    PrGpuGraph* graph;
    PrGpuGraphBuffer data;
    PrGpuGraphBuffer vertices;
    const uint32_t* refits;         // by index among the scene's bottom levels
    uint32_t refitCount;
    bool nodes;                     // the work refits the nodes, after the triangles
};

// Records the refit of the triangles, or of the nodes, of each deforming level in buffers, in one work: the levels
// write bytes of their own, so their dispatches run together.
void recordRefits(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const RefitWork& w = *static_cast<const RefitWork*>(context);
    RayScene* s = w.scene;
    const Render* r = s->render;
    PrGpuBuffer data = prGpuGraphBuffer(w.graph, w.data);
    PrGpuBuffer vertices = prGpuGraphBuffer(w.graph, w.vertices);
    PrGpuPipeline pipeline = w.nodes ? s->refitNodes : s->refitTriangles;
    prGpuCommandsSetPipeline(commands, pipeline);
    uint32_t groupSize = prGpuPipelineGroupSize(r->device, pipeline).width;
    if (!r->bindless) {
        prGpuCommandsSetRwBuffer(commands, RENDER_RAY_REFIT_SLOT_DATA, data, 0);
        prGpuCommandsSetRwBuffer(commands, RENDER_RAY_REFIT_SLOT_VERTICES, vertices, 0);
    }
    for (uint32_t i = 0; i < w.refitCount; ++i) {
        const RayBottom& b = s->bottoms.data[w.refits[i]];
        PrGpuBuffer indices = r->meshes.data[b.mesh].indices;
        RefitPush push{
            .triangles = b.triangles,
            .triangleCount = b.triangleCount,
            .nodes = b.nodes,
            .nodeCount = b.nodeCount,
            .ranges = b.ranges,
            .geometries = b.geometries,
        };
        if (r->bindless) {
            push.data = prGpuBufferStorageHandle(r->device, data);
            push.vertices = prGpuBufferStorageHandle(r->device, vertices);
            push.indices = indices.id;
        } else {
            prGpuCommandsSetBuffer(commands, RENDER_RAY_REFIT_SLOT_INDICES, indices, 0);
        }
        prGpuCommandsSetPush(commands, &push, sizeof(push));
        uint32_t count = w.nodes ? b.nodeCount : b.triangleCount;
        prGpuCommandsDispatch(commands, PrGpuExtent{(count + groupSize - 1) / groupSize, 1, 1});
    }
    if (!r->bindless) {
        prGpuCommandsSetRwBuffer(commands, RENDER_RAY_REFIT_SLOT_DATA, PrGpuBuffer{}, 0);
        prGpuCommandsSetRwBuffer(commands, RENDER_RAY_REFIT_SLOT_VERTICES, PrGpuBuffer{}, 0);
        prGpuCommandsSetBuffer(commands, RENDER_RAY_REFIT_SLOT_INDICES, PrGpuBuffer{}, 0);
    }
}

// Writes the rows of the inverse of an affine transform, computed in doubles, which maps the world into an instance's
// space. A singular transform has no inverse, and its rows are zero, so that no ray meets the instance.
void invertAffine(const PrAffine3& t, PrRenderVec4* out) {
    double a[3][3];
    for (int row = 0; row < 3; ++row) {
        for (int c = 0; c < 3; ++c)
            a[row][c] = double(t.m[row][c]);
    }
    const double inverse[3][3] = {
        {
            a[1][1] * a[2][2] - a[1][2] * a[2][1], a[0][2] * a[2][1] - a[0][1] * a[2][2],
            a[0][1] * a[1][2] - a[0][2] * a[1][1],
        },
        {
            a[1][2] * a[2][0] - a[1][0] * a[2][2], a[0][0] * a[2][2] - a[0][2] * a[2][0],
            a[0][2] * a[1][0] - a[0][0] * a[1][2],
        },
        {
            a[1][0] * a[2][1] - a[1][1] * a[2][0], a[0][1] * a[2][0] - a[0][0] * a[2][1],
            a[0][0] * a[1][1] - a[0][1] * a[1][0],
        },
    };
    double determinant = a[0][0] * inverse[0][0] + a[0][1] * inverse[1][0] + a[0][2] * inverse[2][0];
    double scale = determinant != 0 ? 1 / determinant : 0;
    for (int row = 0; row < 3; ++row) {
        double m[3] = {inverse[row][0] * scale, inverse[row][1] * scale, inverse[row][2] * scale};
        double offset = -(m[0] * double(t.m[0][3]) + m[1] * double(t.m[1][3]) + m[2] * double(t.m[2][3]));
        out[row] = PrRenderVec4{float(m[0]), float(m[1]), float(m[2]), float(offset)};
    }
}

// Returns true if two instances of a top level are the same.
bool sameInstance(const PrGpuInstance& a, const PrGpuInstance& b) {
    return a.id == b.id && a.mask == b.mask && a.flags == b.flags && a.structure.id == b.structure.id &&
        prMemCompare(&a.transform, &b.transform, sizeof(a.transform)) == 0;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrRenderRayScene : RayScene {};

PrStatus prRenderRaySceneCreate(PrRender* render, PrRenderScene scene, PrRenderRayScene* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    Render* r = render;
    if (!r->rayScenes)
        return PrStatus_NotSupported;
    PrRenderRayScene* s = allocZeroed<PrRenderRayScene>();
    s->render = render;
    s->scene = scene;
    s->hardware = !r->raySoftware;
    if (!s->hardware) {
        PrByteView code{kRenderRayRefitSlotShaders, sizeof(kRenderRayRefitSlotShaders)};
        if (r->bindless)
            code = PrByteView{kRenderRayRefitShaders, sizeof(kRenderRayRefitShaders)};
        PrStatus status = prGpuShaderLibraryCreate(r->device, code.data, code.size, &s->refitLibrary);
        if (status == PrStatus_Ok)
            status = prGpuPipelineCreateCompute(r->device, s->refitLibrary, "refitTriangles", "render ray refit",
                &s->refitTriangles);
        if (status == PrStatus_Ok)
            status = prGpuPipelineCreateCompute(r->device, s->refitLibrary, "refitNodes", "render ray refit nodes",
                &s->refitNodes);
        if (status != PrStatus_Ok) {
            prRenderRaySceneDestroy(s);
            return status;
        }
    }
    *out = s;
    return PrStatus_Ok;
}

void prRenderRaySceneDestroy(PrRenderRayScene* PR_NULLABLE rays) {
    if (rays == nullptr)
        return;
    RayScene* s = rays;
    PrGpuDevice* device = prRenderDevice(s->render);
    for (uint32_t i = 0; i < s->bottoms.count; ++i)
        prGpuStructureRelease(device, s->bottoms.data[i].structure);
    prGpuStructureRelease(device, s->top);
    prGpuBufferRelease(device, s->data.buffer);
    prGpuPipelineRelease(device, s->refitTriangles);
    prGpuPipelineRelease(device, s->refitNodes);
    prGpuShaderLibraryDestroy(s->refitLibrary);
    s->bottoms.reset();
    s->instances.reset();
    s->bytes.reset();
    prMemoryFree(rays);
}

const PrRenderRayFrame* prRenderRaySceneFrame(PrRenderRayScene* rays, PrGpuGraph* graph,
        const PrRenderContentFrame* PR_NULLABLE meshes) {
    RayScene* s = rays;
    PrRender* r = s->render;
    PrRenderRayFrame* frame = static_cast<PrRenderRayFrame*>(prGpuGraphAlloc(graph, sizeof(PrRenderRayFrame)));
    *frame = PrRenderRayFrame{.scene = s->scene, .hardware = s->hardware};
    RenderSceneState* scene = renderSceneFind(r, s->scene.id);
    if (scene == nullptr)
        return frame;

    // The frame's instances: each live instance of a mesh with data, by its level, which is its deformation's while it
    // deforms its mesh.
    for (uint32_t i = 0; i < s->bottoms.count; ++i)
        s->bottoms.data[i].used = false;
    PrRenderSceneDraws draws = prRenderSceneDraws(r, s->scene);
    const PrRenderInstanceRecord* records = scene->records.data;
    RawArray<RayInstance> found{};
    RawArray<uint32_t> rayOf{};             // by instance id, the instance's index among `found`, or UINT32_MAX
    rayOf.resize(scene->instances.count);
    for (uint32_t id = 0; id < scene->instances.count; ++id) {
        rayOf.data[id] = UINT32_MAX;
        const RenderInstanceState& state = scene->instances.data[id];
        if (!state.alive)
            continue;
        const PrRenderInstanceRecord& record = records[id];
        if (record.mesh == 0 || record.mesh >= r->meshes.count || !r->meshes.data[record.mesh].ready)
            continue;
        const RenderMeshState& mesh = r->meshes.data[record.mesh];
        uint32_t deformation = 0;
        uint32_t firstPart = mesh.firstPart;
        if (state.deformation != 0) {
            const RenderDeformation& d = scene->deformations.data[state.deformation];
            if (d.bound && d.mesh == record.mesh && d.meshSerial == mesh.serial) {
                deformation = state.deformation;
                firstPart = d.firstPart;
            }
        }
        uint32_t bottom = bottomOf(s, record.mesh, mesh.serial, deformation, firstPart, mesh.partCount);
        s->bottoms.data[bottom].used = true;
        rayOf.data[id] = found.count;
        RayInstance ray{.record = id, .bottom = bottom};
        prMemCopy(&ray.instance.transform, record.world, sizeof(ray.instance.transform));
        ray.instance.mask = maskOf(record.visibility);
        found.push(ray);
    }
    // A level that no instance uses any more is freed.
    uint32_t kept = 0;
    RawArray<uint32_t> moved{};             // by old index, the new index of a level
    moved.resize(s->bottoms.count);
    for (uint32_t i = 0; i < s->bottoms.count; ++i) {
        RayBottom& b = s->bottoms.data[i];
        if (!b.used) {
            prGpuStructureRelease(r->device, b.structure);
            s->bottomsMoved = true;
            moved.data[i] = UINT32_MAX;
            continue;
        }
        moved.data[i] = kept;
        s->bottoms.data[kept++] = b;
    }
    s->bottoms.count = kept;
    for (uint32_t i = 0; i < found.count; ++i)
        found.data[i].bottom = moved.data[found.data[i].bottom];
    moved.reset();

    // The draws by ray instance and part, and each instance's id, its first. An instance whose draws are all opaque is
    // opaque, and so is every instance on a device without bindless, whose shaders find no material's alpha at a hit.
    RawArray<uint32_t> table{};
    for (uint32_t i = 0; i < found.count; ++i) {
        found.data[i].instance.id = table.count;
        found.data[i].instance.flags = PrGpuInstanceFlag_ForceOpaque;
        for (uint32_t p = 0; p < s->bottoms.data[found.data[i].bottom].partCount; ++p)
            table.push(UINT32_MAX);
    }
    for (uint32_t d = 0; d < draws.count; ++d) {
        const PrRenderDrawRecord& draw = draws.draws[d];
        if (draw.instance >= rayOf.count || rayOf.data[draw.instance] == UINT32_MAX)
            continue;
        RayInstance& ray = found.data[rayOf.data[draw.instance]];
        const RayBottom& b = s->bottoms.data[ray.bottom];
        if (draw.part < b.firstPart || draw.part >= b.firstPart + b.partCount)
            continue;
        table.data[ray.instance.id + (draw.part - b.firstPart)] = d;
        if ((draw.flags & (kPrRenderDrawMask | kPrRenderDrawBlend)) != 0 && r->bindless)
            ray.instance.flags = 0;
    }
    rayOf.reset();

    // The levels: in buffers, laid out again if one was added or removed, or on the device, made for a level that has
    // no structure. A deforming level is refit in a frame that deformed its instance to a new pose.
    PrGpuBuffer deformed = scene->deformedBuffer.buffer;
    RawArray<uint32_t> builds{};
    RawArray<uint32_t> refits{};
    bool uploadBottoms = false;
    if (!s->hardware && s->bottomsMoved) {
        layoutBottoms(s);
        uploadBottoms = true;
    }
    s->bottomsMoved = false;
    RawArray<PrGpuTriangles> triangles{};
    for (uint32_t i = 0; i < s->bottoms.count; ++i) {
        RayBottom& b = s->bottoms.data[i];
        bool refit = b.deformation != 0 && scene->deformations.data[b.deformation].settling;
        if (!s->hardware) {
            if (b.deformation != 0 && b.triangleCount != 0 && refit)
                refits.push(i);
            continue;
        }
        if (b.structure.id == 0) {
            geometriesOf(r, b, r->meshes.data[b.mesh].vertexCount, &triangles);
            PrGpuStructureDesc desc{
                .kind = PrGpuStructureKind_Bottom,
                .flags = PrGpuStructureFlags(b.deformation != 0 ? PrGpuStructureFlag_Update : 0),
                .triangles = triangles.data,
                .geometryCount = triangles.count,
                .name = "render ray bottom",
            };
            if (triangles.count != 0 && prGpuStructureCreate(r->device, &desc, &b.structure) != PrStatus_Ok)
                b.structure = PrGpuStructure{};
            b.built = false;
        }
        if (b.structure.id == 0)
            continue;
        if (!b.built)
            builds.push(i);
        else if (refit)
            refits.push(i);
    }
    triangles.reset();

    // The top level's instances, and the box of each in the world: the level's root moved by the instance, or the
    // spheres of a deforming instance's parts in its pose, which hold its deformed vertices.
    RawArray<RenderRayBox> boxes{};
    PrGpuInstance* instances = static_cast<PrGpuInstance*>(prGpuGraphAlloc(graph,
        sizeof(PrGpuInstance) * (found.count != 0 ? found.count : 1)));
    uint32_t instanceCount = 0;
    for (uint32_t i = 0; i < found.count; ++i) {
        RayInstance ray = found.data[i];
        const RayBottom& b = s->bottoms.data[ray.bottom];
        const PrRenderInstanceRecord& record = records[ray.record];
        if (s->hardware) {
            if (b.structure.id == 0)
                continue;
            ray.instance.structure = b.structure;
        } else if (b.nodeCount == 0) {
            continue;
        }
        const RenderRayMesh* mesh = r->meshes.data[b.mesh].rays;
        RenderRayBox box{};
        if (b.deformation == 0 && mesh != nullptr && mesh->nodes.count != 0) {
            box = rootBox(record, mesh->nodes.data[0]);
        } else {
            for (uint32_t p = 0; p < b.partCount; ++p) {
                RenderRayBox part = sphereBox(record, r->parts.data[b.firstPart + p].bounds);
                for (int a = 0; a < 3; ++a) {
                    box.min[a] = p == 0 ? part.min[a] : prF32Min(box.min[a], part.min[a]);
                    box.max[a] = p == 0 ? part.max[a] : prF32Max(box.max[a], part.max[a]);
                }
            }
        }
        boxes.push(box);
        ray.box = box;
        found.data[instanceCount] = ray;
        instances[instanceCount++] = ray.instance;
    }
    // The top level is built again if an instance changed, or a level that it holds changed.
    bool changed = instanceCount != s->instances.count || builds.count != 0 || refits.count != 0 || uploadBottoms;
    for (uint32_t i = 0; i < instanceCount && !changed; ++i)
        changed = !sameInstance(instances[i], s->instances.data[i]);
    s->instances.clear();
    s->instances.append(instances, instanceCount);

    // The buffer: the draws, and in buffers the top level and the instances, after the bottom levels.
    if (changed || s->data.buffer.id == 0) {
        s->bytes.resize(s->hardware ? 0 : s->tail);
        uint32_t drawsAt = appendBytes(s, table.data, sizeof(uint32_t) * (table.count != 0 ? table.count : 1));
        uint32_t topAt = 0;
        uint32_t topCount = 0;
        uint32_t instancesAt = 0;
        if (!s->hardware) {
            RawArray<PrRenderRayNode> nodes{};
            renderRayTopBuild(boxes.data, boxes.count, &nodes);
            topAt = appendBytes(s, nodes.data, sizeof(PrRenderRayNode) * nodes.count);
            topCount = nodes.count;
            nodes.reset();
            RawArray<PrRenderRayInstance> placed{};
            for (uint32_t i = 0; i < instanceCount; ++i) {
                const RayBottom& b = s->bottoms.data[found.data[i].bottom];
                PrRenderRayInstance placedInstance{
                    .nodes = b.nodes,
                    .nodeCount = b.nodeCount,
                    .triangles = b.triangles,
                    .id = instances[i].id,
                    .mask = instances[i].mask,
                    .flags = instances[i].flags,
                };
                invertAffine(instances[i].transform, placedInstance.toObject);
                placed.push(placedInstance);
            }
            size_t placedBytes = sizeof(PrRenderRayInstance) * (placed.count != 0 ? placed.count : 1);
            instancesAt = appendBytes(s, placed.data, placedBytes);
            placed.reset();
        }
        bool made = renderRecordBufferReserve(r, &s->data, s->bytes.count, PrGpuBufferUsageFlag_Storage, "render ray scene");
        // A new buffer holds nothing, so it takes every byte.
        if (made && !s->hardware)
            uploadBottoms = true;
        uint32_t from = uploadBottoms || s->hardware ? 0 : s->tail;
        if (s->data.buffer.id != 0)
            prGpuBufferUpload(r->device, s->data.buffer, from, s->bytes.data + from, s->bytes.count - from);
        s->record.draws = drawsAt;
        s->record.top = topAt;
        s->record.topCount = topCount;
        s->record.instances = instancesAt;
        ++s->info.builds;
    }
    // An upload of the bottom levels resets every deforming level's triangles to its mesh's, which the frame then
    // refits.
    if (uploadBottoms && !s->hardware) {
        refits.clear();
        for (uint32_t i = 0; i < s->bottoms.count; ++i) {
            if (s->bottoms.data[i].deformation != 0 && s->bottoms.data[i].triangleCount != 0)
                refits.push(i);
        }
    }

    // The frame's record, and its resources in the graph.
    PrRenderRayRecord& record = s->record;
    record.scene = PrRenderSceneRecord{
        .instances = prRenderSceneInstanceBuffer(r, s->scene).id,
        .draws = draws.buffer.id,
        .parts = prRenderPartBuffer(r).id,
        .materials = prRenderMaterialBuffer(r).id,
    };
    record.data = s->data.buffer.id;
    frame->data = prGpuGraphImportBuffer(graph, s->data.buffer, PrGpuAccessFlag_ShaderRead);
    frame->instances = prGpuGraphImportBuffer(graph, prRenderSceneInstanceBuffer(r, s->scene),
        PrGpuAccessFlag_ShaderRead);
    frame->draws = prGpuGraphImportBuffer(graph, draws.buffer, PrGpuAccessFlag_ShaderRead);
    frame->parts = prGpuGraphImportBuffer(graph, prRenderPartBuffer(r), PrGpuAccessFlag_ShaderRead);
    PrGpuGraphBuffer vertices{};
    if (meshes != nullptr)
        vertices = prRenderMeshContentDeformed(meshes).vertices;
    if (vertices.id == 0 && deformed.id != 0)
        vertices = prGpuGraphImportBuffer(graph, deformed, PrGpuAccessFlag_ShaderRead);

    if (s->hardware) {
        if (s->top.id == 0 || s->topCapacity < instanceCount) {
            prGpuStructureRelease(r->device, s->top);
            uint32_t capacity = instanceCount > 16 ? instanceCount * 2 : 16;
            PrGpuStructureDesc desc{.kind = PrGpuStructureKind_Top, .instanceCount = capacity, .name = "render ray top"};
            s->top = PrGpuStructure{};
            s->topCapacity = 0;
            if (prGpuStructureCreate(r->device, &desc, &s->top) == PrStatus_Ok)
                s->topCapacity = capacity;
            changed = true;
        }
        record.structure = s->top.id;
        frame->top = prGpuGraphImportStructure(graph, s->top, PrGpuAccessFlag_ShaderRead);
        if (s->top.id != 0 && changed) {
            StructureWork* work = static_cast<StructureWork*>(prGpuGraphAlloc(graph, sizeof(StructureWork)));
            uint32_t* lists = static_cast<uint32_t*>(prGpuGraphAlloc(graph,
                sizeof(uint32_t) * (builds.count + refits.count + 1)));
            prMemCopy(lists, builds.data, sizeof(uint32_t) * builds.count);
            prMemCopy(lists + builds.count, refits.data, sizeof(uint32_t) * refits.count);
            *work = StructureWork{
                .scene = s,
                .builds = lists,
                .buildCount = builds.count,
                .refits = lists + builds.count,
                .refitCount = refits.count,
                .instances = instances,
                .instanceCount = instanceCount,
                .buildsTop = true,
            };
            PrGpuGraphPass pass = prGpuGraphAddWork(graph, "render ray structures", recordStructures, work);
            // A build or a refit of a deforming level reads the frame's deformed vertices.
            if (builds.count + refits.count != 0 && vertices.id != 0)
                prGpuGraphUseBuffer(graph, pass, vertices, PrGpuAccessFlag_StructureInput);
            prGpuGraphUseStructure(graph, pass, frame->top, PrGpuAccessFlag_StructureWrite);
            prGpuGraphLeaveStructure(graph, frame->top, PrGpuAccessFlag_ShaderRead);
        }
    } else if (refits.count != 0 && vertices.id != 0 && s->data.buffer.id != 0) {
        uint32_t* list = static_cast<uint32_t*>(prGpuGraphAlloc(graph, sizeof(uint32_t) * refits.count));
        prMemCopy(list, refits.data, sizeof(uint32_t) * refits.count);
        for (uint32_t step = 0; step < 2; ++step) {
            RefitWork* work = static_cast<RefitWork*>(prGpuGraphAlloc(graph, sizeof(RefitWork)));
            *work = RefitWork{s, graph, frame->data, vertices, list, refits.count, step == 1};
            PrGpuGraphPass pass = prGpuGraphAddWork(graph, step == 0 ? "render ray refit" : "render ray refit nodes",
                recordRefits, work);
            prGpuGraphUseBuffer(graph, pass, frame->data, PrGpuAccessFlag_ComputeWrite);
            if (step == 0)
                prGpuGraphUseBuffer(graph, pass, vertices, PrGpuAccessFlag_ComputeRead);
        }
        prGpuGraphLeaveBuffer(graph, frame->data, PrGpuAccessFlag_ShaderRead);
    }
    frame->record = record;

    uint32_t triangleCount = 0;
    uint64_t bytes = s->bytes.count;
    for (uint32_t i = 0; i < s->bottoms.count; ++i) {
        const RayBottom& b = s->bottoms.data[i];
        for (uint32_t p = 0; p < b.partCount; ++p)
            triangleCount += r->parts.data[b.firstPart + p].indexCount / 3;
        if (b.structure.id != 0)
            bytes += prGpuStructureInfo(r->device, b.structure).bytes;
    }
    if (s->top.id != 0)
        bytes += prGpuStructureInfo(r->device, s->top).bytes;
    s->info.instances = instanceCount;
    s->info.bottoms = s->bottoms.count;
    s->info.triangles = triangleCount;
    s->info.bytes = bytes;
    s->info.hardware = s->hardware;
    builds.reset();
    refits.reset();
    boxes.reset();
    found.reset();
    table.reset();
    return frame;
}

void prRenderRayFrameUse(const PrRenderRayFrame* frame, PrGpuGraph* graph, PrGpuGraphPass pass,
        PrGpuAccessFlags accesses) {
    if (frame->top.id != 0)
        prGpuGraphUseStructure(graph, pass, frame->top, accesses);
    if (frame->data.id != 0)
        prGpuGraphUseBuffer(graph, pass, frame->data, accesses);
    if (frame->instances.id != 0)
        prGpuGraphUseBuffer(graph, pass, frame->instances, accesses);
    if (frame->draws.id != 0)
        prGpuGraphUseBuffer(graph, pass, frame->draws, accesses);
    if (frame->parts.id != 0)
        prGpuGraphUseBuffer(graph, pass, frame->parts, accesses);
}

void prRenderRayFrameBindSlots(const PrRenderRayFrame* frame, PrGpuGraph* graph, PrGpuCommands* commands, uint32_t slot) {
    prGpuCommandsSetBuffer(commands, slot, prGpuGraphBuffer(graph, frame->data), 0);
}

PrRenderRaySceneInfo prRenderRaySceneInfo(const PrRenderRayScene* rays) {
    return rays->info;
}
