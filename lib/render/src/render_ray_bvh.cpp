// The trees of a ray scene in buffers, built on the CPU: a mesh's bottom level from lib/mesh's hierarchy, laid out in
// preorder with escapes, and a top level over the boxes of instances.

#include "render/src/render_ray_bvh.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/float.h"
#include "pr/mesh_bvh.h"
#include "pr/sort.h"
#include "pr/span.h"

namespace pr_impl {

// A traversal's stack holds a path of lib/mesh's tree.
static_assert(kPrRenderRayMaxDepth == kPrMeshBvhMaxDepth);

namespace {

// What the conversion of lib/mesh's tree reads: the tree, the mesh's triangles, and the triangle's geometry and its
// index in its geometry, by triangle of the tree.
struct Conversion {
    PrMeshBvhView bvh;
    const PrRenderGeometryVertex* vertices;
    const uint32_t* indices;
    const uint32_t* geometries;     // by triangle
    const uint32_t* primitives;     // by triangle
    RenderRayMesh* out;
};

// Appends lib/mesh's node `index` and its subtree to the level in preorder, with the triangles of its leaves.
void convert(Conversion& c, uint32_t index) {
    const PrMeshBvhNode& node = c.bvh.nodes[index];
    RenderRayMesh& out = *c.out;
    uint32_t at = out.nodes.count;
    uint32_t firstTriangle = out.triangles.count;
    out.nodes.push(PrRenderRayNode{
        .min = {node.min.x, node.min.y, node.min.z},
        .max = {node.max.x, node.max.y, node.max.z},
    });
    if (node.count == 0) {
        convert(c, node.first);
        convert(c, node.first + 1);
    } else {
        for (uint32_t k = node.first; k < node.first + node.count; ++k) {
            uint32_t triangle = c.bvh.triangles[k];
            const float* corners[3];
            for (uint32_t v = 0; v < 3; ++v)
                corners[v] = c.vertices[c.indices[triangle * 3 + v]].position;
            out.triangles.push(PrRenderRayTriangle{
                .a = {corners[0][0], corners[0][1], corners[0][2]},
                .geometry = c.geometries[triangle],
                .b = {corners[1][0], corners[1][1], corners[1][2]},
                .primitive = c.primitives[triangle],
                .c = {corners[2][0], corners[2][1], corners[2][2]},
            });
        }
        out.nodes.data[at].leaf = node.count << kPrRenderRayLeafShift | firstTriangle;
    }
    out.nodes.data[at].escape = out.nodes.count;
    out.ranges.data[at * 2] = firstTriangle;
    out.ranges.data[at * 2 + 1] = out.triangles.count - firstTriangle;
}

// A box of the top level, with its center.
struct TopItem {
    float center[3];
    uint32_t box;
};

// Appends the node over `count` items from `first` and its subtree to `nodes`, in preorder.
void buildTop(const RenderRayBox* boxes, TopItem* items, uint32_t first, uint32_t count, RawArray<PrRenderRayNode>* nodes) {
    PrRenderRayNode node{
        .min = {kPrF32Infinity, kPrF32Infinity, kPrF32Infinity},
        .max = {-kPrF32Infinity, -kPrF32Infinity, -kPrF32Infinity},
    };
    float low[3] = {kPrF32Infinity, kPrF32Infinity, kPrF32Infinity};
    float high[3] = {-kPrF32Infinity, -kPrF32Infinity, -kPrF32Infinity};
    for (uint32_t i = first; i < first + count; ++i) {
        const RenderRayBox& box = boxes[items[i].box];
        for (int a = 0; a < 3; ++a) {
            node.min[a] = prF32Min(node.min[a], box.min[a]);
            node.max[a] = prF32Max(node.max[a], box.max[a]);
            low[a] = prF32Min(low[a], items[i].center[a]);
            high[a] = prF32Max(high[a], items[i].center[a]);
        }
    }
    uint32_t at = nodes->count;
    nodes->push(node);
    if (count == 1) {
        PR_ASSERT(items[first].box <= kPrRenderRayLeafFirst);
        nodes->data[at].leaf = 1u << kPrRenderRayLeafShift | items[first].box;
    } else {
        int axis = 0;
        for (int a = 1; a < 3; ++a) {
            if (high[a] - low[a] > high[axis] - low[axis])
                axis = a;
        }
        sortItems(Span<TopItem>(items + first, count), [axis](const TopItem& x, const TopItem& y) {
            return x.center[axis] < y.center[axis];
        });
        uint32_t half = count / 2;
        buildTop(boxes, items, first, half, nodes);
        buildTop(boxes, items, first + half, count - half, nodes);
    }
    nodes->data[at].escape = nodes->count;
}

} // namespace

RenderRayMesh* renderRayMeshCreate(const PrRenderMeshData& data) {
    RenderRayMesh* mesh = allocZeroed<RenderRayMesh>();
    uint32_t triangleCount = 0;
    for (uint32_t p = 0; p < data.partCount; ++p)
        triangleCount += data.parts[p].indexCount / 3;
    if (triangleCount == 0)
        return mesh;
    // The parts' triangles, one after another, with the part and the index in the part of each.
    RawArray<uint32_t> indices{};
    RawArray<uint32_t> geometries{};
    RawArray<uint32_t> primitives{};
    indices.reserve(triangleCount * 3);
    for (uint32_t p = 0; p < data.partCount; ++p) {
        const PrRenderMeshPart& part = data.parts[p];
        for (uint32_t t = 0; t < part.indexCount / 3; ++t) {
            for (uint32_t v = 0; v < 3; ++v)
                indices.push(data.indices[part.firstIndex + t * 3 + v]);
            geometries.push(p);
            primitives.push(t);
        }
    }
    PrMeshAttributeView positions{
        data.geometry, data.vertexCount, uint32_t(sizeof(PrRenderGeometryVertex)),
        prMeshFormatFloat32(3),
    };
    PrMeshIndexView view{indices.data, indices.count, PrMeshIndexType_U32};
    RawArray<PrMeshBvhNode> nodes{};
    RawArray<uint32_t> order{};
    nodes.resize(prMeshBvhMaxNodes(triangleCount));
    order.resize(triangleCount);
    PrMeshBvhView bvh{};
    if (prMeshBvhBuild(positions, view, nodes.data, order.data, &bvh) == PrStatus_Ok && bvh.nodeCount != 0) {
        mesh->nodes.reserve(bvh.nodeCount);
        mesh->triangles.reserve(bvh.triangleCount);
        mesh->ranges.resize(bvh.nodeCount * 2);
        Conversion c{bvh, data.geometry, indices.data, geometries.data, primitives.data, mesh};
        convert(c, 0);
    }
    nodes.reset();
    order.reset();
    indices.reset();
    geometries.reset();
    primitives.reset();
    return mesh;
}

void renderRayMeshDestroy(RenderRayMesh* PR_NULLABLE mesh) {
    if (mesh == nullptr)
        return;
    mesh->nodes.reset();
    mesh->triangles.reset();
    mesh->ranges.reset();
    prMemoryFree(mesh);
}

void renderRayTopBuild(const RenderRayBox* boxes, uint32_t count, RawArray<PrRenderRayNode>* nodes) {
    nodes->clear();
    if (count == 0)
        return;
    RawArray<TopItem> items{};
    items.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        items.data[i].box = i;
        for (int a = 0; a < 3; ++a)
            items.data[i].center[a] = (boxes[i].min[a] + boxes[i].max[a]) * 0.5f;
    }
    nodes->reserve(count * 2 - 1);
    buildTop(boxes, items.data, 0, count, nodes);
    items.reset();
}

} // namespace pr_impl
