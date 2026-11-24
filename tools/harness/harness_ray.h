// A reference for ray tracing on the GPU: the nearest hit of a ray among instances of meshes, found by testing every
// triangle in double precision, under the rules of pr/gpu_ray.h and pr/gpu_ray.slang. The tests of lib/gpu's ray
// queries and of lib/render's ray scenes compare the GPU's hits with it.
//
// A hit that a small error could change is ambiguous: the ray passes within a tolerance of a triangle's edge or of the
// ends of its range, or two triangles lie at nearly the same distance. Float arithmetic on the GPU may decide such a
// ray either way, so a test skips it, and checks that few rays are ambiguous.

#pragma once

#include "pr/base.h"
#include "pr/float.h"
#include "pr/geom.h"
#include "pr/gpu_ray.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

// A mesh: three floats for each vertex, three indices for each triangle, and its geometries, each a range of triangles.
// A geometry's triangles are numbered from zero, as a hit reports them.
struct RayMesh {
    const float* positions;
    const uint32_t* indices;
    uint32_t geometryCount;
    const uint32_t* firstTriangles;     // by geometry, and the number of triangles after the last
    const bool* opaque;                 // by geometry
};

// An instance of a mesh, as PrGpuInstance places one.
struct RayInstance {
    PrAffine3 transform;
    uint32_t id;
    uint8_t mask;
    PrGpuInstanceFlags flags;
    const RayMesh* mesh;
};

// A ray, as pr/gpu_ray.slang's PrGpuRay lays one out.
struct RayDesc {
    float origin[3];
    float tMin;
    float direction[3];
    float tMax;
};

// The flags of a trace, as pr/gpu_ray.slang's kPrGpuRayOpaque and the others give them.
constexpr uint32_t kRayOpaque = 1u << 0;
constexpr uint32_t kRayCullBack = 1u << 1;
constexpr uint32_t kRayCullFront = 1u << 2;

// What the reference finds for one ray.
struct RayResult {
    bool hit;
    bool ambiguous;
    double t;
    uint32_t instance;
    uint32_t geometry;
    uint32_t primitive;
    double b1;                          // the weights of the triangle's second and third vertices
    double b2;
    bool front;

    // The triangle's edges from its first vertex to its second and third, in the space of its mesh, which turn an error
    // of the weights into a distance.
    double e1[3];
    double e2[3];
};

// Returns the distance in the space of the hit's mesh between the hit's point and the point that the weights `b1` and
// `b2` give on the same triangle.
inline double rayPointError(const RayResult& hit, double b1, double b2) {
    double error = 0;
    for (int c = 0; c < 3; ++c) {
        double d = (b1 - hit.b1) * hit.e1[c] + (b2 - hit.b2) * hit.e2[c];
        error += d * d;
    }
    return prF64Sqrt(error);
}

// The tolerance below which the reference calls a ray ambiguous: in barycentric weight, and in distance relative to the
// hit's.
constexpr double kRayEdgeTolerance = 1e-4;
constexpr double kRayDistanceTolerance = 1e-5;

// A transform in doubles, of three rows of four.
struct RayAffine {
    double m[3][4];
};

// Returns the inverse of an affine transform, which must not be singular.
inline RayAffine rayInverse(const PrAffine3& t) {
    double a[3][3];
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c)
            a[r][c] = double(t.m[r][c]);
    }
    double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
        a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    RayAffine inverse{};
    inverse.m[0][0] = (a[1][1] * a[2][2] - a[1][2] * a[2][1]) / det;
    inverse.m[0][1] = (a[0][2] * a[2][1] - a[0][1] * a[2][2]) / det;
    inverse.m[0][2] = (a[0][1] * a[1][2] - a[0][2] * a[1][1]) / det;
    inverse.m[1][0] = (a[1][2] * a[2][0] - a[1][0] * a[2][2]) / det;
    inverse.m[1][1] = (a[0][0] * a[2][2] - a[0][2] * a[2][0]) / det;
    inverse.m[1][2] = (a[0][2] * a[1][0] - a[0][0] * a[1][2]) / det;
    inverse.m[2][0] = (a[1][0] * a[2][1] - a[1][1] * a[2][0]) / det;
    inverse.m[2][1] = (a[0][1] * a[2][0] - a[0][0] * a[2][1]) / det;
    inverse.m[2][2] = (a[0][0] * a[1][1] - a[0][1] * a[1][0]) / det;
    for (int r = 0; r < 3; ++r) {
        inverse.m[r][3] = -(inverse.m[r][0] * double(t.m[0][3]) + inverse.m[r][1] * double(t.m[1][3]) +
            inverse.m[r][2] * double(t.m[2][3]));
    }
    return inverse;
}

// Returns the nearest hit of `ray` among the instances whose masks share a bit with `mask`, under `flags`. If `even`, a
// candidate, a triangle that is not opaque, is hit only if its primitive is even, as the tests' filter decides. If
// `any`, the result says only whether the ray hits anything, and is ambiguous only if every hit is.
inline RayResult rayTrace(const RayInstance* instances, uint32_t instanceCount, const RayDesc& ray, uint32_t mask,
        uint32_t flags, bool even, bool any = false) {
    RayResult best{};
    double secondT = 0;             // the distance of the second nearest hit, if `hasSecond`
    bool hasSecond = false;
    double edgeT = 0;               // the nearest distance at which the ray passes near an edge, if `nearEdge`
    bool nearEdge = false;
    uint32_t robustHits = 0;
    for (uint32_t i = 0; i < instanceCount; ++i) {
        const RayInstance& instance = instances[i];
        if ((instance.mask & mask) == 0)
            continue;
        RayAffine inverse = rayInverse(instance.transform);
        double o[3];
        double d[3];
        for (int r = 0; r < 3; ++r) {
            o[r] = inverse.m[r][0] * double(ray.origin[0]) + inverse.m[r][1] * double(ray.origin[1]) +
                inverse.m[r][2] * double(ray.origin[2]) + inverse.m[r][3];
            d[r] = inverse.m[r][0] * double(ray.direction[0]) + inverse.m[r][1] * double(ray.direction[1]) +
                inverse.m[r][2] * double(ray.direction[2]);
        }
        const RayMesh& mesh = *instance.mesh;
        for (uint32_t g = 0; g < mesh.geometryCount; ++g) {
            bool opaque = mesh.opaque[g];
            if ((instance.flags & PrGpuInstanceFlag_ForceOpaque) != 0)
                opaque = true;
            if ((instance.flags & PrGpuInstanceFlag_ForceCandidate) != 0)
                opaque = false;
            if ((flags & kRayOpaque) != 0)
                opaque = true;
            for (uint32_t tri = mesh.firstTriangles[g]; tri < mesh.firstTriangles[g + 1]; ++tri) {
                uint32_t primitive = tri - mesh.firstTriangles[g];
                double v[3][3];
                for (uint32_t k = 0; k < 3; ++k) {
                    const float* p = mesh.positions + size_t(mesh.indices[tri * 3 + k]) * 3;
                    for (int c = 0; c < 3; ++c)
                        v[k][c] = double(p[c]);
                }
                double e1[3] = {v[1][0] - v[0][0], v[1][1] - v[0][1], v[1][2] - v[0][2]};
                double e2[3] = {v[2][0] - v[0][0], v[2][1] - v[0][1], v[2][2] - v[0][2]};
                double n[3] = {
                    e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
                    e1[0] * e2[1] - e1[1] * e2[0],
                };
                double dn = d[0] * n[0] + d[1] * n[1] + d[2] * n[2];
                if (dn == 0)
                    continue;
                double w[3] = {o[0] - v[0][0], o[1] - v[0][1], o[2] - v[0][2]};
                double t = -(w[0] * n[0] + w[1] * n[1] + w[2] * n[2]) / dn;
                // The weights of the second and third vertices, by Cramer's rule on o + t d = v0 + b1 e1 + b2 e2.
                double q[3] = {w[1] * d[2] - w[2] * d[1], w[2] * d[0] - w[0] * d[2], w[0] * d[1] - w[1] * d[0]};
                double b1 = -(q[0] * e2[0] + q[1] * e2[1] + q[2] * e2[2]) / dn;
                double b2 = (q[0] * e1[0] + q[1] * e1[1] + q[2] * e1[2]) / dn;
                double b0 = 1 - b1 - b2;
                // A ray meets the front face, from which the vertices run counterclockwise, against its normal.
                bool front = dn < 0;
                if ((instance.flags & PrGpuInstanceFlag_FlipFacing) != 0)
                    front = !front;
                if ((flags & kRayCullBack) != 0 && !front)
                    continue;
                if ((flags & kRayCullFront) != 0 && front)
                    continue;
                if (!opaque && even && (primitive & 1) != 0)
                    continue;
                double scale = prF64Abs(t) > 1 ? prF64Abs(t) : 1;
                double edge = b0 < b1 ? b0 : b1;
                edge = edge < b2 ? edge : b2;
                bool inRange = t >= double(ray.tMin) && t <= double(ray.tMax);
                bool nearRange = prF64Abs(t - double(ray.tMin)) < kRayDistanceTolerance * scale ||
                    prF64Abs(t - double(ray.tMax)) < kRayDistanceTolerance * scale;
                if ((prF64Abs(edge) < kRayEdgeTolerance && (inRange || nearRange)) || (edge >= 0 && nearRange)) {
                    if (!nearEdge || t < edgeT)
                        edgeT = t;
                    nearEdge = true;
                    continue;
                }
                if (edge < 0 || !inRange)
                    continue;
                ++robustHits;
                if (!best.hit || t < best.t) {
                    if (best.hit) {
                        secondT = best.t;
                        hasSecond = true;
                    }
                    best = RayResult{
                        .hit = true,
                        .t = t,
                        .instance = instance.id,
                        .geometry = g,
                        .primitive = primitive,
                        .b1 = b1,
                        .b2 = b2,
                        .front = front,
                        .e1 = {e1[0], e1[1], e1[2]},
                        .e2 = {e2[0], e2[1], e2[2]},
                    };
                } else if (!hasSecond || t < secondT) {
                    secondT = t;
                    hasSecond = true;
                }
            }
        }
    }
    if (any) {
        best.ambiguous = robustHits == 0 && nearEdge;
        return best;
    }
    // An edge or a second hit matters only if it may lie in front of the hit, or there is no hit.
    double tolerance = kRayDistanceTolerance * (prF64Abs(best.t) > 1 ? prF64Abs(best.t) : 1);
    bool tie = best.hit && hasSecond && secondT - best.t < tolerance;
    bool edgeInFront = nearEdge && (!best.hit || edgeT <= best.t + tolerance);
    best.ambiguous = tie || edgeInFront;
    return best;
}

} // namespace harness

PR_ASSUME_NONNULL_END
