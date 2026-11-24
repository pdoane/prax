// lib/render's mesh content (pr/render_content.h): a scene's instances of meshes, which it deforms once in a frame,
// culls for each view of a renderer, orders the blended draws of, and draws into a renderer's passes through the mesh
// geometry of the layout of each draw's material (pr/render_mesh.slang).

#include "pr/render_mesh_content.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/memory.h"
#include "pr/render_content.h"
#include "pr/render_content_backend.h"
#include "pr/render_frame.h"
#include "pr/sort.h"
#include "pr/span.h"

#include "render/src/render.h"
#include "render/src/render_deform.h"
#include "render/src/render_mesh_cull.h"

namespace pr_impl {

namespace {

// A scene's content: the renderer and the scene.
struct MeshContent : PrRenderContent {
    PrRender* render;
    PrRenderScene scene;
};

// A scene's content in one frame: its records as of the frame, and the buffers of the graph that hold them.
struct MeshFrame : PrRenderContentFrame {
    PrRender* render;
    PrRenderSceneDraws draws;
    const PrRenderInstanceRecord* PR_NULLABLE instances;    // by instance id
    const PrRenderPartRecord* PR_NULLABLE parts;
    const PrRenderMaterialRecord* PR_NULLABLE materials;    // by material id
    PrRenderSceneRecord records;                            // the handles of the records' buffers
    PrGpuGraphBuffer instanceBuffer;
    PrGpuGraphBuffer drawBuffer;
    PrGpuGraphBuffer partBuffer;
    PrGpuGraphBuffer materialBuffer;
    PrRenderDeformedBuffers deformed;                       // none if nothing deforms
};

// A view's draws of the content: the arguments that its cull writes, by draw, and its blended draws from the farthest
// to the nearest. A light's view of casters orders no blended draw, and draws those that cast in their buckets' order,
// since depth alone is written.
struct MeshView : PrRenderContentView {
    MeshFrame* content;
    PrGpuGraphBuffer arguments;
    const uint32_t* PR_NULLABLE blendOrder;
    uint32_t blendCount;
    bool casters;
};

// What a view's cull reads while the graph records it.
struct MeshCull {
    PrRender* render;
    PrGpuGraph* graph;
    const MeshFrame* content;
    RenderMeshCullUniforms uniforms;
    PrGpuGraphBuffer arguments;
};

PrVec3 meshWorldPoint(const PrRenderInstanceRecord& instance, PrVec3 point) {
    const PrRenderVec4* w = instance.world;
    return PrVec3{
        w[0].x * point.x + w[0].y * point.y + w[0].z * point.z + w[0].w,
        w[1].x * point.x + w[1].y * point.y + w[1].z * point.z + w[1].w,
        w[2].x * point.x + w[2].y * point.y + w[2].z * point.z + w[2].w,
    };
}

// Returns the largest factor by which an instance scales a length along one of its mesh's axes.
float meshWorldScale(const PrRenderInstanceRecord& instance) {
    const PrRenderVec4* w = instance.world;
    float x = w[0].x * w[0].x + w[1].x * w[1].x + w[2].x * w[2].x;
    float y = w[0].y * w[0].y + w[1].y * w[1].y + w[2].y * w[2].y;
    float z = w[0].z * w[0].z + w[1].z * w[1].z + w[2].z * w[2].z;
    return prF32Sqrt(prF32Max(x, prF32Max(y, z)));
}

// Declares that a pass reads the scene's records, and the vertices of its deforming instances, which the frame's
// deformation writes.
void meshUseRecords(const MeshFrame& c, PrGpuGraph* graph, PrGpuGraphPass pass) {
    if (c.deformed.vertices.id != 0)
        prGpuGraphUseBuffer(graph, pass, c.deformed.vertices, PrGpuAccessFlag_ShaderRead);
    prGpuGraphUseBuffer(graph, pass, c.instanceBuffer, PrGpuAccessFlag_ShaderRead);
    prGpuGraphUseBuffer(graph, pass, c.drawBuffer, PrGpuAccessFlag_ShaderRead);
    prGpuGraphUseBuffer(graph, pass, c.partBuffer, PrGpuAccessFlag_ShaderRead);
    prGpuGraphUseBuffer(graph, pass, c.materialBuffer, PrGpuAccessFlag_ShaderRead);
}

// Binds the scene's instances, draws and parts at the slots of a pipeline, on a device without bindless. The renderer
// binds the materials.
void meshBindRecords(PrGpuCommands* commands, PrGpuGraph* graph, const MeshFrame& c, const PrRenderContentSlots& slots) {
    prGpuCommandsSetBuffer(commands, slots.instances, prGpuGraphBuffer(graph, c.instanceBuffer), 0);
    prGpuCommandsSetBuffer(commands, slots.draws, prGpuGraphBuffer(graph, c.drawBuffer), 0);
    prGpuCommandsSetBuffer(commands, slots.parts, prGpuGraphBuffer(graph, c.partBuffer), 0);
}

// The slots of the cull's pipeline at which it reads the records (render_mesh_cull.h).
constexpr PrRenderContentSlots kMeshCullSlots = {
    .instances = PR_RENDER_SLOT_INSTANCES,
    .draws = PR_RENDER_SLOT_DRAWS,
    .parts = PR_RENDER_SLOT_PARTS,
};

// Records a view's cull, which writes the arguments of the view's draws.
void meshRecordCull(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const MeshCull& c = *static_cast<const MeshCull*>(context);
    const PrRender* r = c.render;
    PrGpuBuffer arguments = prGpuGraphBuffer(c.graph, c.arguments);
    RenderMeshCullUniforms uniforms = c.uniforms;
    uniforms.arguments = arguments.id != 0 && r->bindless ? prGpuBufferStorageHandle(r->device, arguments) : 0;
    prGpuCommandsSetPipeline(commands, r->meshCull);
    prGpuCommandsSetUniforms(commands, &uniforms, sizeof(uniforms));
    if (!r->bindless) {
        meshBindRecords(commands, c.graph, *c.content, kMeshCullSlots);
        prGpuCommandsSetRwBuffer(commands, RENDER_MESH_CULL_SLOT_ARGUMENTS, arguments, 0);
    }
    uint32_t groupSize = prGpuPipelineGroupSize(r->device, r->meshCull).width;
    prGpuCommandsDispatch(commands, PrGpuExtent{(uniforms.drawCount + groupSize - 1) / groupSize, 1, 1});
    if (!r->bindless)
        prGpuCommandsSetRwBuffer(commands, RENDER_MESH_CULL_SLOT_ARGUMENTS, PrGpuBuffer{}, 0);
}

// The depth of a view at a draw, for the order of blended draws.
struct MeshBlendDepth {
    uint32_t draw;
    float depth;
};

// Orders a view's blended draws from the farthest to the nearest, by the depth of the center of each part's bounds in
// the view.
void meshOrderBlended(MeshView* v, PrGpuGraph* graph, const PrRenderViewRecord& view) {
    const MeshFrame& c = *v->content;
    uint32_t first = c.draws.bucketFirst[kPrRenderMaterialBlend * kPrRenderDrawCullCount];
    uint32_t count = c.draws.count - first;
    if (count == 0)
        return;
    RawArray<MeshBlendDepth> depths{};
    depths.resize(count);
    const PrRenderVec4& row = view.viewProjection[3];
    for (uint32_t i = 0; i < count; ++i) {
        const PrRenderDrawRecord& draw = c.draws.draws[first + i];
        const PrRenderVec4& bounds = c.parts[draw.part].bounds;
        PrVec3 center = meshWorldPoint(c.instances[draw.instance], PrVec3{bounds.x, bounds.y, bounds.z});
        depths.data[i] = {first + i, row.x * center.x + row.y * center.y + row.z * center.z + row.w};
    }
    sortItems(Span<MeshBlendDepth>(depths.data, count), [](const MeshBlendDepth& a, const MeshBlendDepth& b) {
        return a.depth != b.depth ? a.depth > b.depth : a.draw < b.draw;
    });
    uint32_t* order = static_cast<uint32_t*>(prGpuGraphAlloc(graph, size_t(count) * sizeof(uint32_t)));
    for (uint32_t i = 0; i < count; ++i)
        order[i] = depths.data[i].draw;
    depths.reset();
    v->blendOrder = order;
    v->blendCount = count;
}

// ---------------------------------------------------------------------------------------------------------------------
// Draws

// What a view's draws into one pass have bound, so that a draw binds only what differs from the draw before it.
struct MeshBound {
    PrRenderPassPipeline pipeline;
    bool requested;
    PrRenderPipelineRequest request;
    uint32_t geometry;
    uint32_t firstVertex;           // the vertex of `geometry` that the vertex buffer starts at
    uint32_t attributes;
    uint32_t firstAttribute;        // the vertex of `attributes` that the second vertex buffer starts at
    uint32_t indices;
    uint32_t firstIndex;            // the index of `indices` that the index buffer starts at
    uint32_t material;              // the material whose textures are bound, or kMeshNoMaterial
};

constexpr uint32_t kMeshNoMaterial = 0xffffffffu;

// Returns the ways of culling of a draw's faces.
PrRenderDrawCullFlags meshCullOf(const PrRenderDrawRecord& draw) {
    PrRenderDrawCullFlags cull = 0;
    if ((draw.flags & kPrRenderDrawDoubleSided) != 0)
        cull |= PrRenderDrawCullFlag_DoubleSided;
    if ((draw.flags & kPrRenderDrawMirrored) != 0)
        cull |= PrRenderDrawCullFlag_Mirrored;
    return cull;
}

// Makes the pipeline of a draw current, from the pass, when the draw asks for another, and binds the records at the
// slots of a new pipeline. Returns false if the pass does not draw the draw.
bool meshUsePipeline(const MeshView& v, const PrRenderDrawPass& p, MeshBound* bound, const PrRenderDrawRecord& draw) {
    const MeshFrame& c = *v.content;
    uint32_t variant = c.materials[draw.material].variant;
    PrRenderPipelineRequest request{
        .kind = kPrRenderMesh,
        .geometry = c.render->shaders->variants[variant].layout,
        .variant = variant,
        .cull = meshCullOf(draw),
    };
    bool same = bound->requested && bound->request.variant == request.variant && bound->request.cull == request.cull;
    if (same)
        return bound->pipeline.pipeline.id != 0;
    PrRenderPassPipeline pipeline = p.pipeline(p.context, &request);
    bound->requested = true;
    bound->request = request;
    if (pipeline.pipeline.id != bound->pipeline.pipeline.id) {
        // A new pipeline starts from nothing bound. The textures that the last pipeline's slots hold are unbound if the
        // new one numbers its slots otherwise.
        PrGpuCommands* commands = prGpuPassCommands(p.pass);
        if (bound->material != kMeshNoMaterial && bound->pipeline.slots != pipeline.slots)
            prRenderMaterialSlotsUnbind(commands, bound->pipeline.slots);
        *bound = MeshBound{.pipeline = pipeline, .requested = true, .request = request, .material = kMeshNoMaterial};
        if (pipeline.pipeline.id != 0 && pipeline.slots != nullptr)
            meshBindRecords(commands, p.graph, c, *pipeline.slots);
    }
    return pipeline.pipeline.id != 0;
}

// Records one of the scene's draws with the current pipeline, if the view's cull kept it.
void meshDrawOne(const MeshView& v, const PrRenderDrawPass& p, MeshBound* bound, uint32_t index) {
    const MeshFrame& c = *v.content;
    const PrRender* r = c.render;
    PrGpuPass* pass = p.pass;
    PrGpuCommands* commands = prGpuPassCommands(pass);
    const PrRenderDrawRecord& draw = c.draws.draws[index];
    const PrRenderPartRecord& part = c.parts[draw.part];
    if (!p.triangles) {
        // Each vertex buffer starts at the part's first vertex, and the index buffer at its first index, so that the
        // part's indices name its vertices from zero without a base vertex, and its draw starts at index zero.
        if (bound->geometry != part.geometry || bound->firstVertex != part.firstVertex) {
            prGpuPassSetVertexBuffer(pass, 0, PrGpuBuffer{part.geometry},
                uint64_t(part.firstVertex) * kPrRenderGeometryBytes);
            bound->geometry = part.geometry;
            bound->firstVertex = part.firstVertex;
        }
        if (draw.attributes != 0 &&
                (bound->attributes != draw.attributes || bound->firstAttribute != draw.firstAttribute)) {
            uint32_t layout = r->shaders->variants[c.materials[draw.material].variant].layout;
            prGpuPassSetVertexBuffer(pass, 1, PrGpuBuffer{draw.attributes},
                uint64_t(draw.firstAttribute) * r->shaders->layouts[layout].stride);
            bound->attributes = draw.attributes;
            bound->firstAttribute = draw.firstAttribute;
        }
        if (bound->indices != part.indices || bound->firstIndex != part.firstIndex) {
            prGpuPassSetIndexBuffer(pass, PrGpuBuffer{part.indices}, uint64_t(part.firstIndex) * kPrRenderIndexBytes, true);
            bound->indices = part.indices;
            bound->firstIndex = part.firstIndex;
        }
    }
    if (bound->pipeline.slots != nullptr && bound->material != draw.material) {
        prRenderMaterialSlotsBind(r, commands, bound->pipeline.slots, PrRenderMaterial{draw.material}, p.behind,
            p.behindSampler);
        bound->material = draw.material;
    }
    PrRenderDrawPush push{
        .draw = index,
        .data0 = c.records.instances,
        .data1 = c.records.draws,
        .data2 = c.records.parts,
    };
    prGpuCommandsSetPush(commands, &push, sizeof(push));
    PrGpuBuffer arguments = prGpuGraphBuffer(p.graph, v.arguments);
    uint64_t offset = uint64_t(index) * kPrRenderArgumentsBytes;
    if (p.triangles)
        prGpuPassDrawIndirect(pass, arguments, offset, 1, kPrRenderArgumentsBytes);
    else
        prGpuPassDrawIndexedIndirect(pass, arguments, offset, 1, kPrRenderArgumentsBytes);
}

void meshDraw(PrRenderContentView* view, const PrRenderDrawPass* pass) {
    const MeshView& v = *static_cast<const MeshView*>(view);
    const MeshFrame& c = *v.content;
    if (c.draws.count == 0)
        return;
    MeshBound bound{.material = kMeshNoMaterial};
    if (pass->category == PrRenderDrawCategory_Blend && v.casters) {
        uint32_t first = c.draws.bucketFirst[kPrRenderMaterialBlend * kPrRenderDrawCullCount];
        for (uint32_t index = first; index < c.draws.count; ++index) {
            const PrRenderDrawRecord& draw = c.draws.draws[index];
            if ((draw.flags & kPrRenderDrawBehind) == 0 && meshUsePipeline(v, *pass, &bound, draw))
                meshDrawOne(v, *pass, &bound, index);
        }
    } else if (pass->category == PrRenderDrawCategory_Blend) {
        for (uint32_t i = 0; i < v.blendCount; ++i) {
            uint32_t index = v.blendOrder[i];
            if (meshUsePipeline(v, *pass, &bound, c.draws.draws[index]))
                meshDrawOne(v, *pass, &bound, index);
        }
    } else {
        // A bucket's draws are in the order of their variants, so the pipeline changes at most once for each variant
        // that a bucket holds.
        uint32_t alpha = pass->category == PrRenderDrawCategory_Mask ? kPrRenderMaterialMask : kPrRenderMaterialOpaque;
        for (uint32_t cull = 0; cull < kPrRenderDrawCullCount; ++cull) {
            uint32_t bucket = alpha * kPrRenderDrawCullCount + cull;
            for (uint32_t index = c.draws.bucketFirst[bucket]; index < c.draws.bucketFirst[bucket + 1]; ++index) {
                if (meshUsePipeline(v, *pass, &bound, c.draws.draws[index]))
                    meshDrawOne(v, *pass, &bound, index);
            }
        }
    }
    // The material's textures are unbound, so that a later pass may write them.
    if (bound.material != kMeshNoMaterial)
        prRenderMaterialSlotsUnbind(prGpuPassCommands(pass->pass), bound.pipeline.slots);
}

void meshUse(PrRenderContentView* view, PrGpuGraph* graph, PrGpuGraphPass pass) {
    const MeshView& v = *static_cast<const MeshView*>(view);
    meshUseRecords(*v.content, graph, pass);
    if (v.arguments.id != 0)
        prGpuGraphUseBuffer(graph, pass, v.arguments, PrGpuAccessFlag_IndirectRead);
}

PrRenderContentView* meshSelect(PrRenderContentFrame* frame, PrGpuGraph* graph, const PrRenderContentViewDesc* desc,
        PrRenderContentViewInfo* info) {
    MeshFrame* c = static_cast<MeshFrame*>(frame);
    MeshView* v = static_cast<MeshView*>(prGpuGraphAlloc(graph, sizeof(MeshView)));
    *v = MeshView{};
    v->casters = desc->casters;
    v->useFn = meshUse;
    v->drawFn = meshDraw;
    v->content = c;
    info->kind = kPrRenderMesh;
    info->words[1] = c->records.instances;
    info->words[2] = c->records.draws;
    info->words[3] = c->records.parts;
    if (c->draws.count == 0)
        return v;
    PrGpuBufferDesc buffer{
        .size = uint64_t(c->draws.count) * kPrRenderArgumentsBytes,
        .usage = PrGpuBufferUsageFlag_Storage | PrGpuBufferUsageFlag_Indirect,
        .memory = PrGpuMemory_Device,
        .name = "render arguments",
    };
    v->arguments = prGpuGraphAddBuffer(graph, &buffer);
    MeshCull* cull = static_cast<MeshCull*>(prGpuGraphAlloc(graph, sizeof(MeshCull)));
    *cull = MeshCull{
        .render = c->render,
        .graph = graph,
        .content = c,
        .uniforms = {
            .scene = c->records,
            .view = desc->area.view,
            .mask = desc->mask,
            .drawCount = c->draws.count,
            .casters = desc->casters ? 1u : 0u,
        },
        .arguments = v->arguments,
    };
    PrGpuGraphPass pass = prGpuGraphAddWork(graph, desc->casters ? "render cull light" : "render cull", meshRecordCull, cull);
    meshUseRecords(*c, graph, pass);
    prGpuGraphUseBuffer(graph, pass, v->arguments, PrGpuAccessFlag_ComputeWrite);
    if (!desc->casters) {
        meshOrderBlended(v, graph, desc->area.view);
        info->blended = v->blendCount;
        info->behind = c->draws.behindCount;
    }
    return v;
}

// Widens a box of a light's space so that it holds the bounds of every part that casts a shadow. The bounds are
// spheres, so the box is as tight across the light as they allow.
void meshBounds(PrRenderContentFrame* frame, const PrMatrix4* toLight, PrRenderShadowBounds* bounds) {
    const MeshFrame& c = *static_cast<const MeshFrame*>(frame);
    for (uint32_t i = 0; i < c.draws.count; ++i) {
        const PrRenderDrawRecord& draw = c.draws.draws[i];
        const PrRenderInstanceRecord& instance = c.instances[draw.instance];
        if ((draw.flags & kPrRenderDrawBehind) != 0 || (instance.visibility & kPrRenderVisibilityShadow) == 0)
            continue;
        const PrRenderVec4& sphere = c.parts[draw.part].bounds;
        PrVec3 center = meshWorldPoint(instance, PrVec3{sphere.x, sphere.y, sphere.z});
        prRenderShadowBoundsAddSphere(bounds, toLight, center, sphere.w * meshWorldScale(instance));
    }
}

// Prepares the scene's frame: deforms what is behind its pose, and imports the buffers of its records into the graph.
PrRenderContentFrame* meshPrepare(PrRenderContent* content, PrGpuGraph* graph, const PrRenderArea* PR_NULLABLE,
        uint32_t) {
    const MeshContent& m = *static_cast<const MeshContent*>(content);
    PrRender* r = m.render;
    PrRenderScene scene = m.scene;
    MeshFrame* c = static_cast<MeshFrame*>(prGpuGraphAlloc(graph, sizeof(MeshFrame)));
    *c = MeshFrame{};
    c->selectFn = meshSelect;
    c->boundsFn = meshBounds;
    c->render = r;
    RenderSceneState* s = renderSceneFind(r, scene.id);
    if (s == nullptr)
        return c;
    c->deformed = renderDeformAdd(r, graph, s);
    c->draws = prRenderSceneDraws(r, scene);
    c->instances = prRenderSceneInstanceRecords(r, scene);
    c->parts = prRenderParts(r);
    c->materials = prRenderMaterialRecords(r);
    PrGpuBuffer instances = prRenderSceneInstanceBuffer(r, scene);
    c->records = PrRenderSceneRecord{
        .instances = instances.id,
        .draws = c->draws.buffer.id,
        .parts = prRenderPartBuffer(r).id,
        .materials = prRenderMaterialBuffer(r).id,
    };
    c->instanceBuffer = prGpuGraphImportBuffer(graph, instances, PrGpuAccessFlag_ShaderRead);
    c->drawBuffer = prGpuGraphImportBuffer(graph, c->draws.buffer, PrGpuAccessFlag_ShaderRead);
    c->partBuffer = prGpuGraphImportBuffer(graph, prRenderPartBuffer(r), PrGpuAccessFlag_ShaderRead);
    c->materialBuffer = prGpuGraphImportBuffer(graph, prRenderMaterialBuffer(r), PrGpuAccessFlag_ShaderRead);
    return c;
}

void meshDestroy(PrRenderContent* content) {
    prMemoryFree(static_cast<MeshContent*>(content));
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrRenderContent* prRenderMeshContentCreate(PrRender* render, PrRenderScene scene) {
    MeshContent* content = allocZeroed<MeshContent>();
    content->prepareFn = meshPrepare;
    content->destroyFn = meshDestroy;
    content->render = render;
    content->scene = scene;
    return content;
}

PrRenderDeformedBuffers prRenderMeshContentDeformed(const PrRenderContentFrame* frame) {
    return static_cast<const MeshFrame*>(frame)->deformed;
}
