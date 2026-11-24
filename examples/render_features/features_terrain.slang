// The render features' terrain as a kind of geometry (pr/render_geometry.slang), which the example's shader set adds as
// GEOMETRY Terrain (examples/CMakeLists.txt): a height field over a square of patches, each drawn as a grid of 2^level
// quads a side from its vertices' ids alone, whose height and normal the shader computes. A patch's edge that meets a
// coarser neighbor puts its vertices on the neighbor's edge, so the two meet without a crack. A material reads the
// first set of texture coordinates, which run from 0 to 1 over the square in x and z, and has no other attribute.
//
// A draw's push data (PrRenderDrawPush) is one patch: `draw` is the patch's index, by row in z and then column in x,
// `data0` its level and its neighbors' (featuresTerrainPack), and `data1` its material's id. Its triangles are found
// again from the draw, and from the levels in the high bits of their word, with the material from the content's words.

#pragma once

#include "pr/render_geometry.slang"

#include "features_terrain_shape.h"

// Returns the terrain's height at a point of the square, in meters, and its slope there, dh/dx and dh/dz
// (featuresTerrainHeight in features_terrain.cpp).
float featuresTerrainHeight(float2 p) {
    return 0.6 * sin(0.45 * p.x) * cos(0.35 * p.y) + 0.25 * sin(0.9 * p.x + 0.7 * p.y) + 0.2;
}

float2 featuresTerrainSlope(float2 p) {
    float wave = 0.25 * cos(0.9 * p.x + 0.7 * p.y);
    return float2(0.27 * cos(0.45 * p.x) * cos(0.35 * p.y) + 0.9 * wave,
        -0.21 * sin(0.45 * p.x) * sin(0.35 * p.y) + 0.7 * wave);
}

// A vertex of a patch: its place in the world, and its unit normal.
struct FeaturesTerrainCorner {
    float3 position;
    float3 normal;
};

// Returns the vertex of the terrain at a point of its square.
FeaturesTerrainCorner featuresTerrainAt(float2 p) {
    float2 slope = featuresTerrainSlope(p);
    FeaturesTerrainCorner corner;
    corner.position = float3(p.x, featuresTerrainHeight(p), p.y);
    corner.normal = normalize(float3(-slope.x, 1, -slope.y));
    return corner;
}

// Returns the vertex `id` of the triangles of the patch `patch` at the levels `levels`: two triangles for each quad, in
// the order of the quads by row and then column, each counterclockwise seen from above. A vertex on an edge whose
// neighbor is coarser lies on the neighbor's edge, between the two of its vertices on either side.
FeaturesTerrainCorner featuresTerrainCorner(uint patch, uint levels, uint id) {
    uint level = levels & 7;
    uint n = 1u << level;
    uint quad = id / 6;
    uint corner = id % 6;
    // The corners of a quad's two triangles: (0, 0), (0, 1), (1, 0), and (1, 0), (0, 1), (1, 1).
    uint2 offset = uint2(corner == 2 || corner == 3 || corner == 5 ? 1 : 0,
        corner == 1 || corner == 4 || corner == 5 ? 1 : 0);
    uint2 at = uint2(quad % n, quad / n) + offset;
    float side = float(kFeaturesTerrainSize) / float(kFeaturesTerrainPatches);
    float2 origin = float2(float(patch % kFeaturesTerrainPatches), float(patch / kFeaturesTerrainPatches)) * side -
        0.5 * float(kFeaturesTerrainSize);
    float step = side / float(n);
    // The neighbors' levels: in -x, +x, -z and +z, of 3 bits each after the patch's own.
    uint edgeLevel = level;
    bool alongZ = false;
    if (at.x == 0) {
        edgeLevel = (levels >> 3) & 7;
        alongZ = true;
    } else if (at.x == n) {
        edgeLevel = (levels >> 6) & 7;
        alongZ = true;
    } else if (at.y == 0) {
        edgeLevel = (levels >> 9) & 7;
    } else if (at.y == n) {
        edgeLevel = (levels >> 12) & 7;
    }
    uint along = alongZ ? at.y : at.x;
    uint stride = edgeLevel < level ? 1u << (level - edgeLevel) : 1u;
    uint rest = along % stride;
    if (rest == 0)
        return featuresTerrainAt(origin + float2(at) * step);
    uint2 low = at;
    uint2 high = at;
    if (alongZ) {
        low.y -= rest;
        high.y = low.y + stride;
    } else {
        low.x -= rest;
        high.x = low.x + stride;
    }
    FeaturesTerrainCorner a = featuresTerrainAt(origin + float2(low) * step);
    FeaturesTerrainCorner b = featuresTerrainAt(origin + float2(high) * step);
    float t = float(rest) / float(stride);
    FeaturesTerrainCorner blended;
    blended.position = lerp(a.position, b.position, t);
    blended.normal = normalize(lerp(a.normal, b.normal, t));
    return blended;
}

// Writes the corners of the triangle whose word is `triangle` (FeaturesTerrain::triangleVertex) of the patch `patch`.
void featuresTerrainTriangle(uint patch, uint triangle, out FeaturesTerrainCorner a, out FeaturesTerrainCorner b,
    out FeaturesTerrainCorner c) {
    uint levels = triangle >> 16;
    uint first = (triangle & 0xffff) * 3;
    a = featuresTerrainCorner(patch, levels, first);
    b = featuresTerrainCorner(patch, levels, first + 1);
    c = featuresTerrainCorner(patch, levels, first + 2);
}

// Returns the terrain's texture coordinates at a point of the world.
float2 featuresTerrainUv(float3 position) {
    return position.xz / float(kFeaturesTerrainSize) + 0.5;
}

// Returns the point of the terrain that a fragment or a triangle's pixel shows.
RenderSurfaceInputs featuresTerrainInputs(float3 position, float3 normal, float3 geometric, uint material) {
    RenderSurfaceInputs inputs;
    inputs.position = position;
    inputs.normal = normalize(normal);
    inputs.geometricNormal = normalize(dot(geometric, inputs.normal) < 0 ? -geometric : geometric);
    // The tangent runs along x, over the surface.
    inputs.tangent = float4(normalize(cross(float3(0, 0, 1), inputs.normal)), 1);
    inputs.worldScale = 1;
    inputs.material = material;
    return inputs;
}

struct FeaturesTerrain : IRenderGeometryTriangles {
    struct Vertex {
        uint id : SV_VertexID;
    };

    struct Varyings {
        float4 clip : SV_Position;
        float3 position : TEXCOORD0;    // in the world
        float3 normal : TEXCOORD1;      // in the world, not of unit length
        nointerpolation uint material : TEXCOORD2;
    };

    // The terrain's one set of texture coordinates.
    struct Point : IRenderGeometryPoint {
        RenderTexCoord uv;

        bool texCoordSet(uint set, out RenderTexCoord value) {
            value = uv;
            return set == 0;
        }

        bool colorSet(uint set, out float4 value) {
            value = float4(1, 1, 1, 1);
            return false;
        }
    };

    // A triangle's texture coordinates at its corners, and their weights at a pixel with the weights' derivatives.
    struct Corners {
        float2 uv[3];
        float3 weights;
        float3 weightsDx;
        float3 weightsDy;
    };

    static Varyings vertex(Vertex vertex) {
        FeaturesTerrainCorner corner = featuresTerrainCorner(renderPush.draw, renderPush.data0, vertex.id);
        Varyings out;
        out.position = corner.position;
        out.normal = corner.normal;
        out.material = renderPush.data1;
        out.clip = renderClipPoint(renderFrameView(), corner.position);
        return out;
    }

    static RenderSurfaceInputs inputs(Varyings varyings, bool isFront) {
        // The triangle is flat, so the differences of its position between neighboring pixels lie in its plane.
        float3 across = cross(prGpuDdxFine(varyings.position), prGpuDdyFine(varyings.position));
        float facing = isFront ? 1.0 : -1.0;
        return featuresTerrainInputs(varyings.position, varyings.normal * facing, across, varyings.material);
    }

    static Point point(Varyings varyings) {
        Point point;
        point.uv = renderVaryingTexCoord(featuresTerrainUv(varyings.position));
        return point;
    }

    static RenderTriangleVaryings triangleVertex(uint id) {
        FeaturesTerrainCorner corner = featuresTerrainCorner(renderPush.draw, renderPush.data0, id);
        RenderTriangleVaryings out;
        out.clip = renderClipPoint(renderFrameView(), corner.position);
        out.draw = renderPush.draw;
        out.triangle = id / 3 | renderPush.data0 << 16;
        return out;
    }

    static RenderSurfaceInputs triangleInputs(uint4 words, uint draw, uint triangle, float2 pixel,
        out Corners corners) {
        FeaturesTerrainCorner a, b, c;
        featuresTerrainTriangle(draw, triangle, a, b, c);
        RenderTrianglePoint at = renderTrianglePoint(a.position, b.position, c.position, pixel, false);
        return pointInputs(words, a, b, c, at, corners);
    }

    static RenderSurfaceInputs triangleRayInputs(uint4 words, uint draw, uint triangle, RenderRayPoint point,
        out Corners corners) {
        FeaturesTerrainCorner a, b, c;
        featuresTerrainTriangle(draw, triangle, a, b, c);
        RenderTrianglePoint at = renderRayTrianglePoint(a.position, b.position, c.position, point);
        return pointInputs(words, a, b, c, at, corners);
    }

    // Returns the point of the surface at the weights of a triangle's corners, and writes the corners at that point.
    static RenderSurfaceInputs pointInputs(uint4 words, FeaturesTerrainCorner a, FeaturesTerrainCorner b,
        FeaturesTerrainCorner c, RenderTrianglePoint at, out Corners corners) {
        float3 w = at.weights;
        float facing = at.isFront ? 1.0 : -1.0;
        float3 position = a.position * w.x + b.position * w.y + c.position * w.z;
        float3 normal = (a.normal * w.x + b.normal * w.y + c.normal * w.z) * facing;
        float3 across = cross(b.position - a.position, c.position - a.position);
        corners.uv[0] = featuresTerrainUv(a.position);
        corners.uv[1] = featuresTerrainUv(b.position);
        corners.uv[2] = featuresTerrainUv(c.position);
        corners.weights = w;
        corners.weightsDx = at.weightsDx;
        corners.weightsDy = at.weightsDy;
        return featuresTerrainInputs(position, normal, across, words.x);
    }

    static Point trianglePoint(Corners corners) {
        float3 w = corners.weights;
        float3 dx = corners.weightsDx;
        float3 dy = corners.weightsDy;
        Point point;
        point.uv.value = corners.uv[0] * w.x + corners.uv[1] * w.y + corners.uv[2] * w.z;
        point.uv.dx = corners.uv[0] * dx.x + corners.uv[1] * dx.y + corners.uv[2] * dx.z;
        point.uv.dy = corners.uv[0] * dy.x + corners.uv[1] * dy.y + corners.uv[2] * dy.z;
        return point;
    }
};
