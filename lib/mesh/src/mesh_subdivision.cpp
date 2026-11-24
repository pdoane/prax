// Mesh subdivision: a polygon mesh as the control cage of a Catmull-Clark surface, refined uniformly.
//
// The masks are OpenSubdiv's for the Catmull-Clark scheme (opensubdiv/sdc/catmarkScheme.h and crease.h): Catmull and
// Clark's smooth rules, the crease rule along two sharp edges, the corner rule, semi-sharp features that blend the rule
// of a level with the next's, Halstead, Kass and DeRose's limit positions and the limit tangents of a smooth point.

#include "pr/mesh_subdivision.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/float.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/sort.h"
#include "pr/vec.h"

namespace pr_impl {

namespace {

constexpr uint32_t kNone = 0xffffffffu;
constexpr float kPi = 3.14159265358979323846f;

// The weights of OpenSubdiv's smooth triangle rule at an edge: a triangle's face weight, and a quad's.
constexpr float kTriangleFaceWeight = 0.470f;
constexpr float kQuadFaceWeight = 0.25f;

// The rule of a point, from the smoothest to the sharpest. A dart, of one sharp edge, is smooth.
enum {
    SubdRule_Smooth,
    SubdRule_Crease,
    SubdRule_Corner,
};
typedef uint8_t SubdRule;

// The weights that make a refined point, or a point's limit, of the points around it: its own point, each other end of
// its edges, each of its faces (a face's point when refining, and the corner across a quad at the limit), and the other
// ends of its two sharp edges, which a crease weighs.
struct SubdMask {
    float vertex;
    float edge;
    float face;
    float sharp;
    uint32_t sharpEdges[2];     // edges of the level, or kNone
};

// The weights that make an edge's refined point: each of its ends, and each of its two faces' points.
struct SubdEdgeMask {
    float vertex;
    float face;
};

// A level of a refinement: its faces, edges and points, and what is adjacent to what. Every face after the cage's is a
// quad.
struct SubdLevel {
    uint32_t pointCount;
    uint32_t faceCount;
    uint32_t edgeCount;
    RawArray<uint32_t> faceFirst;           // by face, and one past the last: its first corner
    RawArray<uint32_t> corners;             // by corner: its point
    RawArray<uint32_t> cornerFaces;         // by corner: its face
    RawArray<uint32_t> cornerEdges;         // by corner: the edge from its point to the next corner's
    RawArray<uint32_t> cornerSlots;         // by corner: its place among the corners of its edge
    RawArray<uint32_t> edgePoints;          // two by edge
    RawArray<float> edgeSharpness;          // by edge, as authored and refined, before boundaries
    RawArray<uint32_t> edgeCornerFirst;     // by edge, and one past the last: its first corner in `edgeCorners`
    RawArray<uint32_t> edgeCorners;         // the corners whose edge each edge is, edge after edge
    RawArray<uint32_t> pointEdgeFirst;      // by point, and one past the last
    RawArray<uint32_t> pointEdges;
    RawArray<uint32_t> pointCornerFirst;    // by point, and one past the last
    RawArray<uint32_t> pointCorners;
    RawArray<float> pointSharpness;         // by point
    RawArray<uint8_t> holes;                // by face
    RawArray<uint32_t> baseFaces;           // by face: the face of the cage that it is in
    RawArray<SubdMask> masks;               // by point: its refined point, for every level but the last
    RawArray<SubdEdgeMask> edgeMasks;       // by edge: its refined point, for every level but the last

    void reset() {
        faceFirst.reset();
        corners.reset();
        cornerFaces.reset();
        cornerEdges.reset();
        cornerSlots.reset();
        edgePoints.reset();
        edgeSharpness.reset();
        edgeCornerFirst.reset();
        edgeCorners.reset();
        pointEdgeFirst.reset();
        pointEdges.reset();
        pointCornerFirst.reset();
        pointCorners.reset();
        pointSharpness.reset();
        holes.reset();
        baseFaces.reset();
        masks.reset();
        edgeMasks.reset();
    }

    uint32_t faceSize(uint32_t face) const { return faceFirst.data[face + 1] - faceFirst.data[face]; }

    // Returns the corner after and before `corner` in its face.
    uint32_t next(uint32_t corner) const {
        uint32_t face = cornerFaces.data[corner];
        return corner + 1 < faceFirst.data[face + 1] ? corner + 1 : faceFirst.data[face];
    }
    uint32_t previous(uint32_t corner) const {
        uint32_t face = cornerFaces.data[corner];
        return corner > faceFirst.data[face] ? corner - 1 : faceFirst.data[face + 1] - 1;
    }

    uint32_t edgeCornerCount(uint32_t edge) const { return edgeCornerFirst.data[edge + 1] - edgeCornerFirst.data[edge]; }

    // Returns the sharpness that the rules give an edge: infinite on the boundary and where more than two faces meet.
    float sharpness(uint32_t edge) const {
        return edgeCornerCount(edge) != 2 ? kPrMeshSharpnessInfinite : edgeSharpness.data[edge];
    }

    // Returns the other end of an edge of `point`.
    uint32_t other(uint32_t edge, uint32_t point) const {
        return edgePoints.data[edge * 2] == point ? edgePoints.data[edge * 2 + 1] : edgePoints.data[edge * 2];
    }
};

// A refinement: each level, the last's limit masks, the description's face-varying interpolation, and the last level's
// quads that are not holes.
struct MeshSubdivision {
    RawArray<SubdLevel> levels;
    RawArray<SubdMask> limits;              // by point of the last level
    RawArray<uint32_t> drawn;               // by quad: its face of the last level
    RawArray<uint32_t> quads;
    RawArray<uint32_t> baseFaces;           // by quad
    PrMeshFaceVaryingLinear faceVaryingLinear;
};

// Returns a sharpness one level of refinement later: infinite stays infinite, and any other is one less, down to zero.
float decrement(float sharpness) {
    if (sharpness >= kPrMeshSharpnessInfinite)
        return kPrMeshSharpnessInfinite;
    return sharpness > 1 ? sharpness - 1 : 0;
}

// Fills a list of adjacency of `count` items by key, as offsets of `count` + 1 and the items of each key in order.
template <typename KeyOf>
void buildAdjacency(uint32_t keyCount, uint32_t count, KeyOf keyOf, RawArray<uint32_t>* first, RawArray<uint32_t>* items) {
    first->resizeZeroed(keyCount + 1);
    for (uint32_t i = 0; i < count; ++i)
        ++first->data[keyOf(i) + 1];
    for (uint32_t k = 0; k < keyCount; ++k)
        first->data[k + 1] += first->data[k];
    items->resize(count);
    RawArray<uint32_t> fill{};
    fill.append(first->data, keyCount);
    for (uint32_t i = 0; i < count; ++i)
        items->data[fill.data[keyOf(i)]++] = i;
    fill.reset();
}

// Builds a level's adjacency from its faces, corners, corner edges and edge points.
void connect(SubdLevel* level) {
    uint32_t cornerCount = level->corners.count;
    level->cornerFaces.resize(cornerCount);
    for (uint32_t f = 0; f < level->faceCount; ++f) {
        for (uint32_t c = level->faceFirst.data[f]; c < level->faceFirst.data[f + 1]; ++c)
            level->cornerFaces.data[c] = f;
    }
    buildAdjacency(level->edgeCount, cornerCount, [&](uint32_t c) { return level->cornerEdges.data[c]; },
        &level->edgeCornerFirst, &level->edgeCorners);
    level->cornerSlots.resize(cornerCount);
    for (uint32_t e = 0; e < level->edgeCount; ++e) {
        for (uint32_t k = level->edgeCornerFirst.data[e]; k < level->edgeCornerFirst.data[e + 1]; ++k)
            level->cornerSlots.data[level->edgeCorners.data[k]] = k - level->edgeCornerFirst.data[e];
    }
    buildAdjacency(level->pointCount, level->edgeCount * 2, [&](uint32_t i) { return level->edgePoints.data[i]; },
        &level->pointEdgeFirst, &level->pointEdges);
    for (uint32_t i = 0; i < level->pointEdges.count; ++i)
        level->pointEdges.data[i] /= 2;
    buildAdjacency(level->pointCount, cornerCount, [&](uint32_t c) { return level->corners.data[c]; },
        &level->pointCornerFirst, &level->pointCorners);
}

// Returns true if a point of a level is a boundary point: an end of an edge of one face.
bool isBoundaryPoint(const SubdLevel& level, uint32_t point) {
    for (uint32_t k = level.pointEdgeFirst.data[point]; k < level.pointEdgeFirst.data[point + 1]; ++k) {
        if (level.edgeCornerCount(level.pointEdges.data[k]) == 1)
            return true;
    }
    return false;
}

// The sharp edges of a point, by the sharpness of each edge, which `next` decrements first.
struct SubdSharp {
    uint32_t count;
    uint32_t edges[2];
};

SubdSharp sharpEdgesOf(const SubdLevel& level, uint32_t point, bool next) {
    SubdSharp sharp{.count = 0, .edges = {kNone, kNone}};
    for (uint32_t k = level.pointEdgeFirst.data[point]; k < level.pointEdgeFirst.data[point + 1]; ++k) {
        uint32_t edge = level.pointEdges.data[k];
        float s = level.sharpness(edge);
        if ((next ? decrement(s) : s) <= 0)
            continue;
        if (sharp.count < 2)
            sharp.edges[sharp.count] = edge;
        ++sharp.count;
    }
    return sharp;
}

// Returns the rule of a point: a corner if it is sharp or has more than two sharp edges, or if a smooth rule cannot
// hold because its faces and edges do not form one ring.
SubdRule ruleOf(const SubdLevel& level, uint32_t point, float pointSharpness, const SubdSharp& sharp) {
    if (pointSharpness > 0 || sharp.count > 2)
        return SubdRule_Corner;
    if (sharp.count == 2)
        return SubdRule_Crease;
    uint32_t edges = level.pointEdgeFirst.data[point + 1] - level.pointEdgeFirst.data[point];
    uint32_t faces = level.pointCornerFirst.data[point + 1] - level.pointCornerFirst.data[point];
    return edges == faces && edges >= 3 ? SubdRule_Smooth : SubdRule_Corner;
}

// Returns the mask of a rule at a point of `valence` edges, whose sharp edges are `sharp`.
SubdMask ruleMask(SubdRule rule, uint32_t valence, const SubdSharp& sharp) {
    switch (rule) {
        case SubdRule_Smooth: {
            float n = float(valence);
            return SubdMask{.vertex = (n - 2) / n, .edge = 1 / (n * n), .face = 1 / (n * n), .sharpEdges = {kNone, kNone}};
        }
        case SubdRule_Crease:
            return SubdMask{.vertex = 0.75f, .sharp = 0.125f, .sharpEdges = {sharp.edges[0], sharp.edges[1]}};
        default:
            return SubdMask{.vertex = 1, .sharpEdges = {kNone, kNone}};
    }
}

// Returns the mask of a point's refined point. A point whose rule is sharper than the rule of its refined point, as a
// semi-sharp feature that smooths at this level, blends the two by the mean sharpness of what smooths
// (Sdc::Crease::ComputeFractionalWeightAtVertex).
SubdMask vertexMask(const SubdLevel& level, uint32_t point) {
    float sharpness = level.pointSharpness.data[point];
    SubdSharp sharp = sharpEdgesOf(level, point, false);
    SubdSharp next = sharpEdgesOf(level, point, true);
    SubdRule rule = ruleOf(level, point, sharpness, sharp);
    SubdRule nextRule = ruleOf(level, point, decrement(sharpness), next);
    uint32_t valence = level.pointEdgeFirst.data[point + 1] - level.pointEdgeFirst.data[point];
    SubdMask mask = ruleMask(nextRule, valence, next);
    if (rule == nextRule)
        return mask;
    float sum = 0;
    uint32_t transitions = 0;
    if (sharpness > 0 && decrement(sharpness) <= 0) {
        sum += sharpness;
        ++transitions;
    }
    for (uint32_t k = level.pointEdgeFirst.data[point]; k < level.pointEdgeFirst.data[point + 1]; ++k) {
        float s = level.sharpness(level.pointEdges.data[k]);
        if (s > 0 && decrement(s) <= 0) {
            sum += s;
            ++transitions;
        }
    }
    float w = transitions != 0 ? prF32Min(sum / float(transitions), 1) : 0;
    SubdMask sharper = ruleMask(rule, valence, sharp);
    SubdMask blend{
        .vertex = w * sharper.vertex + (1 - w) * mask.vertex,
        .edge = w * sharper.edge + (1 - w) * mask.edge,
        .face = w * sharper.face + (1 - w) * mask.face,
        .sharp = w * sharper.sharp + (1 - w) * mask.sharp,
        .sharpEdges = {mask.sharpEdges[0], mask.sharpEdges[1]},
    };
    if (sharper.sharpEdges[0] != kNone) {
        blend.sharpEdges[0] = sharper.sharpEdges[0];
        blend.sharpEdges[1] = sharper.sharpEdges[1];
    }
    return blend;
}

// Returns the mask of an edge's refined point. An edge of sharpness 1 or more, of one face or of more than two, is cut
// at its middle, and a semi-sharp edge of less blends the middle with the smooth rule by its sharpness.
SubdEdgeMask edgeMask(const SubdLevel& level, uint32_t edge, PrMeshTriangleRule triangleRule) {
    float s = level.sharpness(edge);
    if (s >= 1)
        return SubdEdgeMask{.vertex = 0.5f, .face = 0};
    SubdEdgeMask smooth{.vertex = 0.25f, .face = 0.25f};
    uint32_t first = level.edgeCornerFirst.data[edge];
    uint32_t sizes[2] = {
        level.faceSize(level.cornerFaces.data[level.edgeCorners.data[first]]),
        level.faceSize(level.cornerFaces.data[level.edgeCorners.data[first + 1]]),
    };
    if (triangleRule == PrMeshTriangleRule_Smooth && (sizes[0] == 3 || sizes[1] == 3)) {
        float face = 0.5f * ((sizes[0] == 3 ? kTriangleFaceWeight : kQuadFaceWeight) +
            (sizes[1] == 3 ? kTriangleFaceWeight : kQuadFaceWeight));
        smooth = SubdEdgeMask{.vertex = 0.5f * (1 - 2 * face), .face = face};
    }
    if (s <= 0)
        return smooth;
    return SubdEdgeMask{.vertex = (1 - s) * smooth.vertex + s * 0.5f, .face = (1 - s) * smooth.face};
}

// Returns the mask of a point's limit on a level of quads: a corner's own point, a crease's two thirds of its own and a
// sixth of each sharp neighbor, and a smooth point of n edges n / (n + 5) of its own, 4 / (n (n + 5)) of each neighbor
// along an edge, and 1 / (n (n + 5)) of each corner across a quad.
SubdMask limitMask(const SubdLevel& level, uint32_t point) {
    SubdSharp sharp = sharpEdgesOf(level, point, false);
    SubdRule rule = ruleOf(level, point, level.pointSharpness.data[point], sharp);
    if (rule == SubdRule_Corner)
        return SubdMask{.vertex = 1, .sharpEdges = {kNone, kNone}};
    if (rule == SubdRule_Crease)
        return SubdMask{.vertex = 2.0f / 3, .sharp = 1.0f / 6, .sharpEdges = {sharp.edges[0], sharp.edges[1]}};
    float n = float(level.pointEdgeFirst.data[point + 1] - level.pointEdgeFirst.data[point]);
    return SubdMask{
        .vertex = n / (n + 5),
        .edge = 4 / (n * (n + 5)),
        .face = 1 / (n * (n + 5)),
        .sharpEdges = {kNone, kNone},
    };
}

// Makes the next level of `parent` in `child`: a face's point, an edge's point and a point's point, in that order, and
// for each corner of each face the quad of its point, its edge's point, its face's point and its previous edge's point.
void refineTopology(const SubdLevel& parent, SubdLevel* child) {
    uint32_t F = parent.faceCount;
    uint32_t E = parent.edgeCount;
    uint32_t cornerCount = parent.corners.count;
    child->pointCount = F + E + parent.pointCount;
    child->faceCount = cornerCount;
    child->edgeCount = 2 * E + cornerCount;
    child->faceFirst.resize(cornerCount + 1);
    child->corners.resize(cornerCount * 4);
    child->cornerEdges.resize(cornerCount * 4);
    child->holes.resize(cornerCount);
    child->baseFaces.resize(cornerCount);
    // The child of an edge at its end `point`.
    auto half = [&](uint32_t edge, uint32_t point) { return 2 * edge + (parent.edgePoints.data[edge * 2] == point ? 0 : 1); };
    for (uint32_t c = 0; c < cornerCount; ++c) {
        uint32_t face = parent.cornerFaces.data[c];
        uint32_t point = parent.corners.data[c];
        uint32_t edge = parent.cornerEdges.data[c];
        uint32_t before = parent.previous(c);
        uint32_t previousEdge = parent.cornerEdges.data[before];
        uint32_t* quad = child->corners.data + c * 4;
        quad[0] = F + E + point;
        quad[1] = F + edge;
        quad[2] = face;
        quad[3] = F + previousEdge;
        uint32_t* edges = child->cornerEdges.data + c * 4;
        edges[0] = half(edge, point);
        edges[1] = 2 * E + c;
        edges[2] = 2 * E + before;
        edges[3] = half(previousEdge, point);
        child->faceFirst.data[c] = c * 4;
        child->holes.data[c] = parent.holes.data[face];
        child->baseFaces.data[c] = parent.baseFaces.data[face];
    }
    child->faceFirst.data[cornerCount] = cornerCount * 4;
    child->edgePoints.resize(child->edgeCount * 2);
    child->edgeSharpness.resize(child->edgeCount);
    for (uint32_t e = 0; e < E; ++e) {
        uint32_t a = parent.edgePoints.data[e * 2];
        uint32_t b = parent.edgePoints.data[e * 2 + 1];
        float s = decrement(parent.edgeSharpness.data[e]);
        child->edgePoints.data[e * 4 + 0] = F + E + a;
        child->edgePoints.data[e * 4 + 1] = F + e;
        child->edgePoints.data[e * 4 + 2] = F + e;
        child->edgePoints.data[e * 4 + 3] = F + E + b;
        child->edgeSharpness.data[e * 2] = s;
        child->edgeSharpness.data[e * 2 + 1] = s;
    }
    for (uint32_t c = 0; c < cornerCount; ++c) {
        child->edgePoints.data[(2 * E + c) * 2] = F + parent.cornerEdges.data[c];
        child->edgePoints.data[(2 * E + c) * 2 + 1] = parent.cornerFaces.data[c];
        child->edgeSharpness.data[2 * E + c] = 0;
    }
    child->pointSharpness.resizeZeroed(child->pointCount);
    for (uint32_t p = 0; p < parent.pointCount; ++p)
        child->pointSharpness.data[F + E + p] = decrement(parent.pointSharpness.data[p]);
    connect(child);
}

// An edge of the cage as a pair of points, the smaller first, and the corner that it leaves.
struct CageEdge {
    uint32_t low;
    uint32_t high;
    uint32_t corner;
};

bool cageEdgeLess(const CageEdge& a, const CageEdge& b) {
    return a.low != b.low ? a.low < b.low : a.high < b.high;
}

// Makes the cage's level of a description that holds together. A crease of an edge that the faces do not have is
// ignored.
void buildCage(const PrMeshSubdivisionDesc& desc, SubdLevel* cage) {
    cage->pointCount = desc.pointCount;
    cage->faceCount = desc.faceCount;
    cage->faceFirst.resize(desc.faceCount + 1);
    uint32_t at = 0;
    for (uint32_t f = 0; f < desc.faceCount; ++f) {
        cage->faceFirst.data[f] = at;
        at += desc.faceCounts[f];
    }
    cage->faceFirst.data[desc.faceCount] = at;
    cage->corners.append(desc.corners, desc.cornerCount);
    cage->cornerFaces.resize(desc.cornerCount);
    for (uint32_t f = 0; f < desc.faceCount; ++f) {
        for (uint32_t c = cage->faceFirst.data[f]; c < cage->faceFirst.data[f + 1]; ++c)
            cage->cornerFaces.data[c] = f;
    }
    // The edges are the distinct pairs of points of consecutive corners.
    RawArray<CageEdge> pairs{};
    pairs.resize(desc.cornerCount);
    for (uint32_t c = 0; c < desc.cornerCount; ++c) {
        uint32_t a = cage->corners.data[c];
        uint32_t b = cage->corners.data[cage->next(c)];
        pairs.data[c] = CageEdge{a < b ? a : b, a < b ? b : a, c};
    }
    sortItems(pairs.span(), cageEdgeLess);
    cage->cornerEdges.resize(desc.cornerCount);
    cage->edgeCount = 0;
    for (uint32_t i = 0; i < pairs.count; ++i) {
        const CageEdge& pair = pairs.data[i];
        if (i == 0 || pair.low != pairs.data[i - 1].low || pair.high != pairs.data[i - 1].high) {
            uint32_t a = cage->corners.data[pair.corner];
            cage->edgePoints.push(a);
            cage->edgePoints.push(a == pair.low ? pair.high : pair.low);
            ++cage->edgeCount;
        }
        cage->cornerEdges.data[pair.corner] = cage->edgeCount - 1;
    }
    cage->edgeSharpness.resizeZeroed(cage->edgeCount);
    for (uint32_t i = 0; i < desc.creaseCount; ++i) {
        const PrMeshCrease& crease = desc.creases[i];
        uint32_t a = crease.points[0];
        uint32_t b = crease.points[1];
        CageEdge key{a < b ? a : b, a < b ? b : a, 0};
        uint32_t low = 0;
        uint32_t high = pairs.count;
        while (low < high) {
            uint32_t middle = (low + high) / 2;
            if (cageEdgeLess(pairs.data[middle], key))
                low = middle + 1;
            else
                high = middle;
        }
        if (low < pairs.count && !cageEdgeLess(key, pairs.data[low]))
            cage->edgeSharpness.data[cage->cornerEdges.data[pairs.data[low].corner]] = crease.sharpness;
    }
    pairs.reset();
    connect(cage);
    cage->pointSharpness.resizeZeroed(desc.pointCount);
    for (uint32_t i = 0; i < desc.sharpPointCount; ++i)
        cage->pointSharpness.data[desc.sharpPoints[i].point] = desc.sharpPoints[i].sharpness;
    cage->holes.resizeZeroed(desc.faceCount);
    for (uint32_t i = 0; i < desc.holeCount; ++i)
        cage->holes.data[desc.holes[i]] = 1;
    cage->baseFaces.resize(desc.faceCount);
    for (uint32_t f = 0; f < desc.faceCount; ++f)
        cage->baseFaces.data[f] = f;
    for (uint32_t p = 0; p < desc.pointCount; ++p) {
        if (!isBoundaryPoint(*cage, p))
            continue;
        uint32_t faces = cage->pointCornerFirst.data[p + 1] - cage->pointCornerFirst.data[p];
        if (desc.boundary == PrMeshBoundary_EdgeAndCorner && faces == 1)
            cage->pointSharpness.data[p] = kPrMeshSharpnessInfinite;
        // Without boundary interpolation, the faces at a boundary point are holes.
        for (uint32_t k = cage->pointCornerFirst.data[p]; desc.boundary == PrMeshBoundary_None &&
                k < cage->pointCornerFirst.data[p + 1]; ++k)
            cage->holes.data[cage->cornerFaces.data[cage->pointCorners.data[k]]] = 1;
    }
}

// Returns true if a description holds together, as prMeshSubdivisionCreate checks it.
bool holdsTogether(const PrMeshSubdivisionDesc& desc) {
    uint64_t sum = 0;
    for (uint32_t f = 0; f < desc.faceCount; ++f) {
        if (desc.faceCounts[f] < 3)
            return false;
        sum += desc.faceCounts[f];
    }
    if (sum != desc.cornerCount)
        return false;
    for (uint32_t c = 0; c < desc.cornerCount; ++c) {
        if (desc.corners[c] >= desc.pointCount)
            return false;
    }
    for (uint32_t i = 0; i < desc.creaseCount; ++i) {
        if (desc.creases[i].points[0] >= desc.pointCount || desc.creases[i].points[1] >= desc.pointCount)
            return false;
    }
    for (uint32_t i = 0; i < desc.sharpPointCount; ++i) {
        if (desc.sharpPoints[i].point >= desc.pointCount)
            return false;
    }
    for (uint32_t i = 0; i < desc.holeCount; ++i) {
        if (desc.holes[i] >= desc.faceCount)
            return false;
    }
    return true;
}

// Sets the count of `values` to `count`, with the values past the old count zero.
void growZeroed(RawArray<float>* values, uint32_t count) {
    uint32_t old = values->count;
    values->resize(count);
    if (count > old)
        prMemZero(values->data + old, size_t(count - old) * sizeof(float));
}

// Writes `width` floats of the weighted sum `weight` * `from` added to `to`.
void accumulate(float* to, const float* from, float weight, uint32_t width) {
    for (uint32_t k = 0; k < width; ++k)
        to[k] += from[k] * weight;
}

// Writes a level's refined points of data that its points carry to `out`, by its masks, or linearly if `linear`.
void refineLevel(const SubdLevel& level, const float* in, uint32_t width, bool linear, float* out) {
    uint32_t F = level.faceCount;
    uint32_t E = level.edgeCount;
    prMemZero(out, size_t(F + E + level.pointCount) * width * sizeof(float));
    for (uint32_t f = 0; f < F; ++f) {
        float weight = 1 / float(level.faceSize(f));
        for (uint32_t c = level.faceFirst.data[f]; c < level.faceFirst.data[f + 1]; ++c)
            accumulate(out + size_t(f) * width, in + size_t(level.corners.data[c]) * width, weight, width);
    }
    for (uint32_t e = 0; e < E; ++e) {
        SubdEdgeMask mask = linear ? SubdEdgeMask{.vertex = 0.5f, .face = 0} : level.edgeMasks.data[e];
        float* to = out + size_t(F + e) * width;
        accumulate(to, in + size_t(level.edgePoints.data[e * 2]) * width, mask.vertex, width);
        accumulate(to, in + size_t(level.edgePoints.data[e * 2 + 1]) * width, mask.vertex, width);
        for (uint32_t k = level.edgeCornerFirst.data[e]; mask.face != 0 && k < level.edgeCornerFirst.data[e + 1]; ++k)
            accumulate(to, out + size_t(level.cornerFaces.data[level.edgeCorners.data[k]]) * width, mask.face, width);
    }
    for (uint32_t p = 0; p < level.pointCount; ++p) {
        float* to = out + size_t(F + E + p) * width;
        if (linear) {
            accumulate(to, in + size_t(p) * width, 1, width);
            continue;
        }
        const SubdMask& mask = level.masks.data[p];
        accumulate(to, in + size_t(p) * width, mask.vertex, width);
        for (uint32_t k = level.pointEdgeFirst.data[p]; mask.edge != 0 && k < level.pointEdgeFirst.data[p + 1]; ++k)
            accumulate(to, in + size_t(level.other(level.pointEdges.data[k], p)) * width, mask.edge, width);
        for (uint32_t k = level.pointCornerFirst.data[p]; mask.face != 0 && k < level.pointCornerFirst.data[p + 1]; ++k)
            accumulate(to, out + size_t(level.cornerFaces.data[level.pointCorners.data[k]]) * width, mask.face, width);
        for (uint32_t edge : mask.sharpEdges) {
            if (edge != kNone)
                accumulate(to, in + size_t(level.other(edge, p)) * width, mask.sharp, width);
        }
    }
}

// Writes the limit of each point of the last level, a level of quads, by its limit mask.
void limitLevel(const SubdLevel& level, const RawArray<SubdMask>& limits, const float* in, uint32_t width, float* out) {
    prMemZero(out, size_t(level.pointCount) * width * sizeof(float));
    for (uint32_t p = 0; p < level.pointCount; ++p) {
        const SubdMask& mask = limits.data[p];
        float* to = out + size_t(p) * width;
        accumulate(to, in + size_t(p) * width, mask.vertex, width);
        for (uint32_t k = level.pointEdgeFirst.data[p]; mask.edge != 0 && k < level.pointEdgeFirst.data[p + 1]; ++k)
            accumulate(to, in + size_t(level.other(level.pointEdges.data[k], p)) * width, mask.edge, width);
        for (uint32_t k = level.pointCornerFirst.data[p]; mask.face != 0 && k < level.pointCornerFirst.data[p + 1]; ++k) {
            uint32_t across = level.next(level.next(level.pointCorners.data[k]));
            accumulate(to, in + size_t(level.corners.data[across]) * width, mask.face, width);
        }
        for (uint32_t edge : mask.sharpEdges) {
            if (edge != kNone)
                accumulate(to, in + size_t(level.other(edge, p)) * width, mask.sharp, width);
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Face-varying data

// Face-varying data on a level: the value of each corner, and the values.
struct SubdValues {
    RawArray<uint32_t> indices;     // by corner
    RawArray<float> values;
    uint32_t count;
};

// Returns true if the values of an edge's two faces agree at both of its ends. An edge of one face is the boundary, and
// one of more than two faces is never continuous.
bool continuousEdge(const SubdLevel& level, const SubdValues& data, uint32_t edge) {
    if (level.edgeCornerCount(edge) != 2)
        return false;
    uint32_t first = level.edgeCorners.data[level.edgeCornerFirst.data[edge]];
    uint32_t second = level.edgeCorners.data[level.edgeCornerFirst.data[edge] + 1];
    const uint32_t* v = data.indices.data;
    return v[first] == v[level.next(second)] && v[level.next(first)] == v[second];
}

// The value of a region of a point and what the rules make of it: the point's own value, the regions that meet at the
// point, and the region's edges at the point with the other end's value in the region's face. An edge that both of the
// region's faces hold is inside the region, and an edge that one holds is on its boundary.
struct SubdRegion {
    uint32_t value;
    uint32_t regions;
    uint32_t faces;
    uint32_t boundaryEdges[2];
    uint32_t boundaryCount;
    uint32_t darts;
};

// What a region of a point keeps of its value at a level: its own value (linear), the crease rule along its boundary,
// or the point's own mask (smooth).
enum {
    SubdRegionRule_Linear,
    SubdRegionRule_Crease,
    SubdRegionRule_Smooth,
};
typedef uint8_t SubdRegionRule;

// The region of `point` whose corners have `value`: its faces, its edges, and the rule of its value under `option`.
SubdRegionRule regionRule(const SubdLevel& level, const SubdValues& data, uint32_t point, uint32_t value,
        PrMeshFaceVaryingLinear option, SubdRegion* region, RawArray<uint32_t>* scratch) {
    *region = SubdRegion{.value = value};
    scratch->clear();
    // The distinct values at the point, and the region's edges, each with the number of the region's faces that hold
    // it.
    for (uint32_t k = level.pointCornerFirst.data[point]; k < level.pointCornerFirst.data[point + 1]; ++k) {
        uint32_t c = level.pointCorners.data[k];
        uint32_t v = data.indices.data[c];
        bool seen = false;
        for (uint32_t j = level.pointCornerFirst.data[point]; j < k && !seen; ++j)
            seen = data.indices.data[level.pointCorners.data[j]] == v;
        region->regions += seen ? 0 : 1;
        if (v != value)
            continue;
        ++region->faces;
        uint32_t edges[2] = {level.cornerEdges.data[c], level.cornerEdges.data[level.previous(c)]};
        for (uint32_t edge : edges) {
            if (continuousEdge(level, data, edge))
                continue;
            scratch->push(edge);
        }
    }
    // An edge that the region holds on both sides is a dart's seam; one that it holds on one side bounds it.
    for (uint32_t i = 0; i < scratch->count; ++i) {
        uint32_t edge = scratch->data[i];
        uint32_t times = 0;
        bool first = true;
        for (uint32_t j = 0; j < scratch->count; ++j) {
            times += scratch->data[j] == edge ? 1 : 0;
            first = first && !(j < i && scratch->data[j] == edge);
        }
        if (!first)
            continue;
        if (times >= 2 && level.edgeCornerCount(edge) == 2) {
            ++region->darts;
        } else {
            if (region->boundaryCount < 2)
                region->boundaryEdges[region->boundaryCount] = edge;
            ++region->boundaryCount;
        }
    }
    if (option == PrMeshFaceVaryingLinear_All)
        return SubdRegionRule_Linear;
    if (region->boundaryCount == 0) {
        bool dart = region->darts != 0 && option == PrMeshFaceVaryingLinear_CornersPlus2;
        return dart ? SubdRegionRule_Linear : SubdRegionRule_Smooth;
    }
    if (region->boundaryCount != 2)
        return SubdRegionRule_Linear;
    SubdSharp sharp = sharpEdgesOf(level, point, false);
    bool corner = ruleOf(level, point, level.pointSharpness.data[point], sharp) == SubdRule_Corner &&
        (level.pointSharpness.data[point] > 0 || sharp.count > 2);
    bool cornersPinned = option == PrMeshFaceVaryingLinear_CornersOnly ||
        option == PrMeshFaceVaryingLinear_CornersPlus1 || option == PrMeshFaceVaryingLinear_CornersPlus2;
    bool junctionsPinned =
        option == PrMeshFaceVaryingLinear_CornersPlus1 || option == PrMeshFaceVaryingLinear_CornersPlus2;
    if (option == PrMeshFaceVaryingLinear_Boundaries || corner || (cornersPinned && region->faces == 1) ||
            (junctionsPinned && region->regions >= 3))
        return SubdRegionRule_Linear;
    return SubdRegionRule_Crease;
}

// Returns the value at the other end of `edge` from `point`, in the region of `value`: the mean over the region's faces
// that hold the edge.
const float* PR_NULLABLE regionNeighbor(const SubdLevel& level, const SubdValues& data, uint32_t point, uint32_t value,
        uint32_t edge, uint32_t width, float* out) {
    uint32_t count = 0;
    prMemZero(out, width * sizeof(float));
    for (uint32_t k = level.pointCornerFirst.data[point]; k < level.pointCornerFirst.data[point + 1]; ++k) {
        uint32_t c = level.pointCorners.data[k];
        if (data.indices.data[c] != value)
            continue;
        uint32_t ends[2] = {level.next(c), level.previous(c)};
        uint32_t edges[2] = {level.cornerEdges.data[c], level.cornerEdges.data[level.previous(c)]};
        for (uint32_t i = 0; i < 2; ++i) {
            if (edges[i] != edge)
                continue;
            accumulate(out, data.values.data + size_t(data.indices.data[ends[i]]) * width, 1, width);
            ++count;
        }
    }
    for (uint32_t k = 0; count != 0 && k < width; ++k)
        out[k] /= float(count);
    return count != 0 ? out : nullptr;
}

// Writes the value of a region by a crease's or a point's mask, of `faceValues` for its faces' points, or by the limit
// mask if `faceValues` is null, to `out`.
void regionValue(const SubdLevel& level, const SubdValues& data, uint32_t point, const SubdRegion& region,
        SubdRegionRule rule, const SubdMask& mask, const float* PR_NULLABLE faceValues, uint32_t width, float* out,
        RawArray<float>* scratch) {
    const float* own = data.values.data + size_t(region.value) * width;
    prMemZero(out, width * sizeof(float));
    scratch->resize(width);
    if (rule == SubdRegionRule_Linear) {
        accumulate(out, own, 1, width);
        return;
    }
    if (rule == SubdRegionRule_Crease) {
        bool limit = faceValues == nullptr;
        accumulate(out, own, limit ? 2.0f / 3 : 0.75f, width);
        for (uint32_t i = 0; i < 2; ++i) {
            if (regionNeighbor(level, data, point, region.value, region.boundaryEdges[i], width, scratch->data))
                accumulate(out, scratch->data, limit ? 1.0f / 6 : 0.125f, width);
        }
        return;
    }
    accumulate(out, own, mask.vertex, width);
    for (uint32_t k = level.pointEdgeFirst.data[point]; mask.edge != 0 && k < level.pointEdgeFirst.data[point + 1]; ++k) {
        if (regionNeighbor(level, data, point, region.value, level.pointEdges.data[k], width, scratch->data))
            accumulate(out, scratch->data, mask.edge, width);
    }
    for (uint32_t k = level.pointCornerFirst.data[point]; mask.face != 0 && k < level.pointCornerFirst.data[point + 1]; ++k) {
        uint32_t c = level.pointCorners.data[k];
        const float* face = data.values.data + size_t(data.indices.data[level.next(level.next(c))]) * width;
        if (faceValues != nullptr)
            face = faceValues + size_t(level.cornerFaces.data[c]) * width;
        accumulate(out, face, mask.face, width);
    }
    for (uint32_t edge : mask.sharpEdges) {
        if (edge != kNone && regionNeighbor(level, data, point, region.value, edge, width, scratch->data))
            accumulate(out, scratch->data, mask.sharp, width);
    }
}

// Refines face-varying data of one level into the next: a value for each face, one for an edge whose faces agree or one
// for each face otherwise, and one for each region of each point.
void refineValues(const SubdLevel& level, const SubdValues& in, uint32_t width, PrMeshFaceVaryingLinear option,
        SubdValues* out) {
    uint32_t F = level.faceCount;
    uint32_t cornerCount = level.corners.count;
    bool linear = option == PrMeshFaceVaryingLinear_All;
    RawArray<float>& values = out->values;
    values.clear();
    growZeroed(&values, F * width);
    for (uint32_t f = 0; f < F; ++f) {
        float weight = 1 / float(level.faceSize(f));
        for (uint32_t c = level.faceFirst.data[f]; c < level.faceFirst.data[f + 1]; ++c)
            accumulate(values.data + size_t(f) * width, in.values.data + size_t(in.indices.data[c]) * width, weight, width);
    }
    // The value of each edge's point for each of its corners.
    RawArray<uint32_t> edgeValues{};
    edgeValues.resize(level.edgeCorners.count);
    for (uint32_t e = 0; e < level.edgeCount; ++e) {
        uint32_t first = level.edgeCornerFirst.data[e];
        bool continuous = !linear && continuousEdge(level, in, e);
        for (uint32_t k = first; k < level.edgeCornerFirst.data[e + 1]; ++k) {
            if (continuous && k != first) {
                edgeValues.data[k] = edgeValues.data[first];
                continue;
            }
            uint32_t c = level.edgeCorners.data[k];
            uint32_t at = values.count / width;
            edgeValues.data[k] = at;
            growZeroed(&values, values.count + width);
            float* to = values.data + size_t(at) * width;
            SubdEdgeMask mask = continuous ? level.edgeMasks.data[e] : SubdEdgeMask{.vertex = 0.5f, .face = 0};
            accumulate(to, in.values.data + size_t(in.indices.data[c]) * width, mask.vertex, width);
            accumulate(to, in.values.data + size_t(in.indices.data[level.next(c)]) * width, mask.vertex, width);
            for (uint32_t j = first; mask.face != 0 && j < level.edgeCornerFirst.data[e + 1]; ++j)
                accumulate(to, values.data + size_t(level.cornerFaces.data[level.edgeCorners.data[j]]) * width, mask.face,
                    width);
        }
    }
    // The value of each region of each point, which each of its corners takes.
    RawArray<uint32_t> pointValues{};
    pointValues.resize(cornerCount);
    RawArray<uint32_t> edgeScratch{};
    RawArray<float> valueScratch{};
    for (uint32_t p = 0; p < level.pointCount; ++p) {
        for (uint32_t k = level.pointCornerFirst.data[p]; k < level.pointCornerFirst.data[p + 1]; ++k) {
            uint32_t c = level.pointCorners.data[k];
            uint32_t value = in.indices.data[c];
            uint32_t found = kNone;
            for (uint32_t j = level.pointCornerFirst.data[p]; j < k && found == kNone; ++j) {
                uint32_t earlier = level.pointCorners.data[j];
                if (in.indices.data[earlier] == value)
                    found = pointValues.data[earlier];
            }
            if (found != kNone) {
                pointValues.data[c] = found;
                continue;
            }
            SubdRegion region{};
            SubdRegionRule rule = regionRule(level, in, p, value, option, &region, &edgeScratch);
            uint32_t at = values.count / width;
            growZeroed(&values, values.count + width);
            // The face values were written first, and do not move as the array grows past them.
            regionValue(level, in, p, region, rule, level.masks.data[p], values.data, width, values.data + size_t(at) * width,
                &valueScratch);
            pointValues.data[c] = at;
        }
    }
    out->count = values.count / width;
    out->indices.resize(cornerCount * 4);
    for (uint32_t c = 0; c < cornerCount; ++c) {
        uint32_t before = level.previous(c);
        uint32_t* quad = out->indices.data + c * 4;
        quad[0] = pointValues.data[c];
        quad[1] = edgeValues.data[level.edgeCornerFirst.data[level.cornerEdges.data[c]] + level.cornerSlots.data[c]];
        quad[2] = level.cornerFaces.data[c];
        quad[3] = edgeValues.data[level.edgeCornerFirst.data[level.cornerEdges.data[before]] +
            level.cornerSlots.data[before]];
    }
    edgeValues.reset();
    pointValues.reset();
    edgeScratch.reset();
    valueScratch.reset();
}

// Returns the normal of a quad of the last level, of length twice its area: the cross product of its diagonals.
PrVec3 quadNormal(const SubdLevel& level, const float* positions, uint32_t face) {
    const uint32_t* quad = level.corners.data + level.faceFirst.data[face];
    auto at = [&](uint32_t i) {
        const float* p = positions + size_t(quad[i]) * 3;
        return PrVec3{p[0], p[1], p[2]};
    };
    PrVec3 a = at(2) - at(0);
    PrVec3 b = at(3) - at(1);
    return PrVec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

PrVec3 normalized(PrVec3 v) {
    float length = prF32Sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return length > 0 ? PrVec3{v.x / length, v.y / length, v.z / length} : PrVec3{0, 0, 1};
}

// Returns the limit normal of a smooth point of `valence` quads from its limit tangents (Sdc::Scheme<CATMARK>'s
// assignSmoothLimitTangentMasks), or false if its quads do not make one ring. The ring runs from a quad across its
// leaving edge to the next quad, so quad i + 1 lies between edges i and i + 1.
bool smoothNormal(const SubdLevel& level, const float* positions, uint32_t point, PrVec3 facing, PrVec3* out) {
    uint32_t valence = level.pointCornerFirst.data[point + 1] - level.pointCornerFirst.data[point];
    if (valence < 3 || valence > 64)
        return false;
    uint32_t edgeEnds[64];
    uint32_t across[64];
    uint32_t corner = level.pointCorners.data[level.pointCornerFirst.data[point]];
    for (uint32_t i = 0; i < valence; ++i) {
        uint32_t edge = level.cornerEdges.data[corner];
        edgeEnds[i] = level.corners.data[level.next(corner)];
        if (level.edgeCornerCount(edge) != 2)
            return false;
        uint32_t first = level.edgeCorners.data[level.edgeCornerFirst.data[edge]];
        uint32_t neighbor = first == corner ? level.edgeCorners.data[level.edgeCornerFirst.data[edge] + 1] : first;
        // The neighbor's corner leaves the edge's far end, so the point is its next corner.
        corner = level.next(neighbor);
        if (level.corners.data[corner] != point)
            return false;
        across[(i + 1) % valence] = level.corners.data[level.next(level.next(corner))];
    }
    if (corner != level.pointCorners.data[level.pointCornerFirst.data[point]])
        return false;
    float n = float(valence);
    float theta = 2 * kPi / n;
    float lambda = 5.0f / 16 + (prF32Cos(theta) + prF32Cos(theta / 2) * prF32Sqrt(2 * (9 + prF32Cos(theta)))) / 16;
    PrVec3 t1{0, 0, 0};
    PrVec3 t2{0, 0, 0};
    for (uint32_t i = 0; i < valence; ++i) {
        const float* e = positions + size_t(edgeEnds[i]) * 3;
        const float* f = positions + size_t(across[(i + 1) % valence]) * 3;
        float edge1 = 4 * prF32Cos(float(i) * theta);
        float face1 = (prF32Cos(float(i) * theta) + prF32Cos(float(i + 1) * theta)) / (4 * lambda - 1);
        // The second tangent is the first turned by one edge.
        float edge2 = 4 * prF32Cos(float(i + valence - 1) * theta);
        float face2 = (prF32Cos(float(i + valence - 1) * theta) + prF32Cos(float(i) * theta)) / (4 * lambda - 1);
        t1 = t1 + PrVec3{e[0], e[1], e[2]} * edge1 + PrVec3{f[0], f[1], f[2]} * face1;
        t2 = t2 + PrVec3{e[0], e[1], e[2]} * edge2 + PrVec3{f[0], f[1], f[2]} * face2;
    }
    PrVec3 normal{t1.y * t2.z - t1.z * t2.y, t1.z * t2.x - t1.x * t2.z, t1.x * t2.y - t1.y * t2.x};
    if (normal.x * facing.x + normal.y * facing.y + normal.z * facing.z < 0)
        normal = normal * -1.0f;
    *out = normalized(normal);
    return normal.x != 0 || normal.y != 0 || normal.z != 0;
}

// Refines data of the cage's points through every level, by the masks or linearly, into `out`, which holds a value for
// each point of the last level, at its limit if `limit`.
void refinePoints(const MeshSubdivision* s, const float* values, uint32_t width, bool linear, bool limit, float* out) {
    RawArray<float> buffers[2]{};
    const float* in = values;
    for (uint32_t i = 0; i + 1 < s->levels.count; ++i) {
        const SubdLevel& level = s->levels.data[i];
        float* to = out;
        if (i + 2 < s->levels.count || limit) {
            buffers[i % 2].resize((level.faceCount + level.edgeCount + level.pointCount) * width);
            to = buffers[i % 2].data;
        }
        refineLevel(level, in, width, linear, to);
        in = to;
    }
    if (limit)
        limitLevel(s->levels.last(), s->limits, in, width, out);
    buffers[0].reset();
    buffers[1].reset();
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque type
struct PrMeshSubdivision : MeshSubdivision {};

PrMeshSubdivisionDesc prMeshSubdivisionDescDefault(void) {
    return PrMeshSubdivisionDesc{
        .boundary = PrMeshBoundary_EdgeAndCorner,
        .faceVaryingLinear = PrMeshFaceVaryingLinear_CornersPlus1,
        .triangleRule = PrMeshTriangleRule_CatmullClark,
        .levels = 1,
    };
}

uint64_t prMeshSubdivisionQuadCount(const uint32_t* PR_NULLABLE counts, uint32_t faceCount, uint32_t levels) {
    if (levels == 0)
        return faceCount;
    uint64_t quads = 0;
    for (uint32_t f = 0; f < faceCount; ++f)
        quads += counts[f];
    for (uint32_t level = 1; level < levels; ++level) {
        if (quads > UINT64_MAX / 4)
            return UINT64_MAX;
        quads *= 4;
    }
    return quads;
}

PrStatus prMeshSubdivisionCreate(const PrMeshSubdivisionDesc* desc, PrMeshSubdivision* PR_NULLABLE* PR_NONNULL out) {
    PR_ASSERT(desc->levels >= 1);
    *out = nullptr;
    if (!holdsTogether(*desc))
        return PrStatus_InvalidData;
    // Each level's points, edges and corners fit 32 bits: a level's corners are four times the last's.
    uint64_t corners = desc->cornerCount;
    uint64_t points = uint64_t(desc->pointCount) + desc->faceCount + desc->cornerCount;
    for (uint32_t level = 0; level < desc->levels; ++level) {
        if (corners * 4 > UINT32_MAX || points + corners * 2 > UINT32_MAX)
            return PrStatus_Limit;
        points += corners * 2;
        corners *= 4;
    }
    PrMeshSubdivision* s = allocZeroed<PrMeshSubdivision>();
    s->faceVaryingLinear = desc->faceVaryingLinear;
    s->levels.resizeZeroed(desc->levels + 1);
    buildCage(*desc, &s->levels.data[0]);
    for (uint32_t i = 0; i < desc->levels; ++i) {
        SubdLevel& level = s->levels.data[i];
        level.masks.resize(level.pointCount);
        for (uint32_t p = 0; p < level.pointCount; ++p)
            level.masks.data[p] = vertexMask(level, p);
        level.edgeMasks.resize(level.edgeCount);
        PrMeshTriangleRule rule = i == 0 ? desc->triangleRule : PrMeshTriangleRule_CatmullClark;
        for (uint32_t e = 0; e < level.edgeCount; ++e)
            level.edgeMasks.data[e] = edgeMask(level, e, rule);
        refineTopology(level, &s->levels.data[i + 1]);
    }
    const SubdLevel& last = s->levels.last();
    s->limits.resize(last.pointCount);
    for (uint32_t p = 0; p < last.pointCount; ++p)
        s->limits.data[p] = limitMask(last, p);
    for (uint32_t f = 0; f < last.faceCount; ++f) {
        if (last.holes.data[f] != 0)
            continue;
        s->drawn.push(f);
        s->quads.append(last.corners.data + last.faceFirst.data[f], 4);
        s->baseFaces.push(last.baseFaces.data[f]);
    }
    *out = s;
    return PrStatus_Ok;
}

void prMeshSubdivisionDestroy(PrMeshSubdivision* PR_NULLABLE subdivision) {
    if (subdivision == nullptr)
        return;
    for (SubdLevel& level : subdivision->levels.span())
        level.reset();
    subdivision->levels.reset();
    subdivision->limits.reset();
    subdivision->drawn.reset();
    subdivision->quads.reset();
    subdivision->baseFaces.reset();
    prMemoryFree(subdivision);
}

PrMeshSubdivisionInfo prMeshSubdivisionInfo(const PrMeshSubdivision* subdivision) {
    return PrMeshSubdivisionInfo{
        .pointCount = subdivision->levels.last().pointCount,
        .quadCount = subdivision->drawn.count,
        .quads = subdivision->quads.data,
        .baseFaces = subdivision->baseFaces.data,
    };
}

void prMeshSubdivisionRefineVertex(const PrMeshSubdivision* subdivision, const float* values, uint32_t width,
        PrMeshSubdivisionAt at, float* out) {
    refinePoints(subdivision, values, width, false, at == PrMeshSubdivisionAt_Limit, out);
}

void prMeshSubdivisionRefineVarying(const PrMeshSubdivision* subdivision, const float* values, uint32_t width, float* out) {
    refinePoints(subdivision, values, width, true, false, out);
}

PrStatus prMeshSubdivisionRefineFaceVarying(const PrMeshSubdivision* subdivision, const uint32_t* indices,
        const float* values, uint32_t valueCount, uint32_t width, PrMeshSubdivisionAt at, float* out) {
    const SubdLevel& cage = subdivision->levels.data[0];
    for (uint32_t c = 0; c < cage.corners.count; ++c) {
        if (indices[c] >= valueCount)
            return PrStatus_OutOfRange;
    }
    SubdValues data[2]{};
    data[0].indices.append(indices, cage.corners.count);
    data[0].values.append(values, valueCount * width);
    data[0].count = valueCount;
    PrMeshFaceVaryingLinear option = subdivision->faceVaryingLinear;
    uint32_t current = 0;
    for (uint32_t i = 0; i + 1 < subdivision->levels.count; ++i) {
        refineValues(subdivision->levels.data[i], data[current], width, option, &data[1 - current]);
        current = 1 - current;
    }
    // The limit of each region of each point of the last level, which each corner of a drawn quad takes.
    const SubdLevel& last = subdivision->levels.last();
    const SubdValues& final = data[current];
    RawArray<uint32_t> edgeScratch{};
    RawArray<float> valueScratch{};
    for (uint32_t q = 0; q < subdivision->drawn.count; ++q) {
        uint32_t face = subdivision->drawn.data[q];
        for (uint32_t k = 0; k < 4; ++k) {
            uint32_t c = last.faceFirst.data[face] + k;
            uint32_t point = last.corners.data[c];
            if (at == PrMeshSubdivisionAt_Level) {
                prMemCopy(out + (size_t(q) * 4 + k) * width, final.values.data + size_t(final.indices.data[c]) * width,
                    width * sizeof(float));
                continue;
            }
            SubdRegion region{};
            SubdRegionRule rule = regionRule(last, final, point, final.indices.data[c], option, &region, &edgeScratch);
            regionValue(last, final, point, region, rule, subdivision->limits.data[point], nullptr, width,
                out + (size_t(q) * 4 + k) * width, &valueScratch);
        }
    }
    edgeScratch.reset();
    valueScratch.reset();
    for (SubdValues& level : data) {
        level.indices.reset();
        level.values.reset();
    }
    return PrStatus_Ok;
}

void prMeshSubdivisionNormals(const PrMeshSubdivision* subdivision, const float* positions, float* out) {
    const SubdLevel& last = subdivision->levels.last();
    RawArray<PrVec3> faceNormals{};
    faceNormals.resize(last.faceCount);
    for (uint32_t f = 0; f < last.faceCount; ++f)
        faceNormals.data[f] = quadNormal(last, positions, f);
    // By corner of the last level, its normal, for the corners of the drawn quads.
    RawArray<PrVec3> normals{};
    normals.resize(last.corners.count);
    RawArray<uint32_t> sectors{};
    for (uint32_t p = 0; p < last.pointCount; ++p) {
        uint32_t first = last.pointCornerFirst.data[p];
        uint32_t end = last.pointCornerFirst.data[p + 1];
        PrVec3 facing{0, 0, 0};
        for (uint32_t k = first; k < end; ++k)
            facing = facing + faceNormals.data[last.cornerFaces.data[last.pointCorners.data[k]]];
        PrVec3 smooth{};
        SubdSharp sharp = sharpEdgesOf(last, p, false);
        if (ruleOf(last, p, last.pointSharpness.data[p], sharp) == SubdRule_Smooth &&
                smoothNormal(last, positions, p, facing, &smooth)) {
            for (uint32_t k = first; k < end; ++k)
                normals.data[last.pointCorners.data[k]] = smooth;
            continue;
        }
        // The corners between infinitely sharp edges, or edges of one face, share the mean of their quads' normals.
        sectors.resize(end - first);
        for (uint32_t k = first; k < end; ++k)
            sectors.data[k - first] = k - first;
        auto root = [&](uint32_t i) {
            while (sectors.data[i] != i)
                i = sectors.data[i];
            return i;
        };
        for (uint32_t k = first; k < end; ++k) {
            uint32_t c = last.pointCorners.data[k];
            uint32_t edge = last.cornerEdges.data[c];
            if (last.edgeCornerCount(edge) != 2 || last.edgeSharpness.data[edge] >= kPrMeshSharpnessInfinite)
                continue;
            uint32_t a = last.edgeCorners.data[last.edgeCornerFirst.data[edge]];
            uint32_t b = last.edgeCorners.data[last.edgeCornerFirst.data[edge] + 1];
            uint32_t neighbor = last.next(a == c ? b : a);
            for (uint32_t j = first; j < end; ++j) {
                if (last.pointCorners.data[j] == neighbor)
                    sectors.data[root(j - first)] = root(k - first);
            }
        }
        for (uint32_t k = first; k < end; ++k) {
            PrVec3 sum{0, 0, 0};
            for (uint32_t j = first; j < end; ++j) {
                if (root(j - first) == root(k - first))
                    sum = sum + faceNormals.data[last.cornerFaces.data[last.pointCorners.data[j]]];
            }
            normals.data[last.pointCorners.data[k]] = normalized(sum);
        }
    }
    for (uint32_t q = 0; q < subdivision->drawn.count; ++q) {
        uint32_t c = last.faceFirst.data[subdivision->drawn.data[q]];
        for (uint32_t k = 0; k < 4; ++k) {
            PrVec3 n = normals.data[c + k];
            float* to = out + (size_t(q) * 4 + k) * 3;
            to[0] = n.x;
            to[1] = n.y;
            to[2] = n.z;
        }
    }
    faceNormals.reset();
    normals.reset();
    sectors.reset();
}
