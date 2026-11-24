#include "pr/array.h"
#include "pr/float.h"
#include "pr/mesh_subdivision.h"
#include "pr/status.h"
#include "pr/vec.h"

#include "mesh/tests/mesh_fixture.h"

namespace pr_impl {

namespace {

constexpr float kEpsilon = 1e-5f;

// A cage: its points, faces and options, and the refinement made of it.
struct Cage {
    Array<PrVec3> points;
    Array<uint32_t> counts;
    Array<uint32_t> corners;
    Array<PrMeshCrease> creases;
    Array<uint32_t> holes;
    PrMeshSubdivisionDesc desc = prMeshSubdivisionDescDefault();
    PrMeshSubdivision* subdivision = nullptr;

    ~Cage() { prMeshSubdivisionDestroy(subdivision); }

    template <uint32_t N>
    void face(const uint32_t (&indices)[N]) {
        counts.push(N);
        for (uint32_t p : indices)
            corners.push(p);
    }

    PrMeshSubdivisionInfo refine(uint32_t levels) {
        prMeshSubdivisionDestroy(subdivision);
        desc.pointCount = points.count();
        desc.faceCounts = counts.data();
        desc.faceCount = counts.count();
        desc.corners = corners.data();
        desc.cornerCount = corners.count();
        desc.creases = creases.data();
        desc.creaseCount = creases.count();
        desc.holes = holes.data();
        desc.holeCount = holes.count();
        desc.levels = levels;
        REQUIRE(prMeshSubdivisionCreate(&desc, &subdivision) == PrStatus_Ok);
        return prMeshSubdivisionInfo(subdivision);
    }

    // Returns the refined positions, at the last level's points or at their limits.
    Array<PrVec3> positions(PrMeshSubdivisionAt at) const {
        Array<PrVec3> out;
        out.resize(prMeshSubdivisionInfo(subdivision).pointCount);
        prMeshSubdivisionRefineVertex(subdivision, &points.data()->x, 3, at, &out.data()->x);
        return out;
    }
};

// Makes the cube of side 2 about the origin, its faces wound counterclockwise seen from outside.
void cube(Cage* cage) {
    for (uint32_t i = 0; i < 8; ++i)
        cage->points.push(PrVec3{i & 1 ? 1.0f : -1.0f, i & 2 ? 1.0f : -1.0f, i & 4 ? 1.0f : -1.0f});
    cage->face({0, 2, 3, 1});      // z = -1
    cage->face({4, 5, 7, 6});      // z = 1
    cage->face({0, 1, 5, 4});      // y = -1
    cage->face({2, 6, 7, 3});      // y = 1
    cage->face({0, 4, 6, 2});      // x = -1
    cage->face({1, 3, 7, 5});      // x = 1
}

// Makes the grid of `n` by `n` unit quads in the plane z = 0, from the origin.
void grid(Cage* cage, uint32_t n) {
    for (uint32_t y = 0; y <= n; ++y) {
        for (uint32_t x = 0; x <= n; ++x)
            cage->points.push(PrVec3{float(x), float(y), 0});
    }
    for (uint32_t y = 0; y < n; ++y) {
        for (uint32_t x = 0; x < n; ++x) {
            uint32_t a = y * (n + 1) + x;
            cage->face({a, a + 1, a + n + 2, a + n + 1});
        }
    }
}

bool near(PrVec3 a, PrVec3 b, float epsilon = kEpsilon) {
    return prF32Abs(a.x - b.x) <= epsilon && prF32Abs(a.y - b.y) <= epsilon && prF32Abs(a.z - b.z) <= epsilon;
}

// Returns how many of `points` are near `expected`.
uint32_t countNear(const Array<PrVec3>& points, PrVec3 expected) {
    uint32_t count = 0;
    for (PrVec3 p : points)
        count += near(p, expected) ? 1 : 0;
    return count;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("mesh");

TEST_CASE("a cube's first refinement has Catmull and Clark's face, edge and vertex points") {
    // Catmull and Clark (1978): a face's point is its centroid, an edge's point is the mean of its ends and its faces'
    // points, and a point of n edges is (Q + 2 R + (n - 3) S) / n, of Q the mean of its faces' points, R the mean of
    // its edges' middles and S itself. A corner of the cube, (1, 1, 1) of n = 3, has Q = (1, 1, 1) / 3 and R = (2, 2,
    // 2) / 3, so it moves to (5, 5, 5) / 9. An edge from (1, 1, 1) to (1, 1, -1) has the points (1, 0, 0) and (0, 1, 0)
    // of its faces, so its point is (0.75, 0.75, 0).
    Cage cage;
    cube(&cage);
    PrMeshSubdivisionInfo info = cage.refine(1);
    CHECK(info.quadCount == 24);
    CHECK(info.pointCount == 26);
    Array<PrVec3> level = cage.positions(PrMeshSubdivisionAt_Level);
    for (uint32_t i = 0; i < 8; ++i) {
        float x = i & 1 ? 5.0f / 9 : -5.0f / 9;
        float y = i & 2 ? 5.0f / 9 : -5.0f / 9;
        float z = i & 4 ? 5.0f / 9 : -5.0f / 9;
        CHECK(countNear(level, {x, y, z}) == 1);
    }
    CHECK(countNear(level, {0.75f, 0.75f, 0}) == 1);
    CHECK(countNear(level, {-0.75f, 0, 0.75f}) == 1);
    CHECK(countNear(level, {1, 0, 0}) == 1);
    CHECK(countNear(level, {0, 0, -1}) == 1);
    // Each quad is a corner of a face of the cage.
    for (uint32_t q = 0; q < info.quadCount; ++q)
        CHECK(info.baseFaces[q] == q / 4);
}

TEST_CASE("a cube's limit is Halstead, Kass and DeRose's, with the normals that its symmetry gives") {
    // Halstead, Kass and DeRose (1993) give the limit of a point of n edges of a mesh of quads as (n^2 S + 4 sum e_i +
    // sum f_i) / (n (n + 5)), of e_i its neighbors along its edges and f_i the corners across its quads. For the cage's
    // corner (1, 1, 1): S = (1, 1, 1), sum e_i = (1, 1, 1) and sum f_i = (-1, -1, -1), so the limit is (9 + 4 - 1) / 24
    // = 1/2 in each coordinate, whatever the level that it is read at.
    for (uint32_t levels = 1; levels <= 3; ++levels) {
        Cage cage;
        cube(&cage);
        PrMeshSubdivisionInfo info = cage.refine(levels);
        Array<PrVec3> limit = cage.positions(PrMeshSubdivisionAt_Limit);
        CHECK(countNear(limit, {0.5f, 0.5f, 0.5f}) == 1);
        CHECK(countNear(limit, {-0.5f, 0.5f, -0.5f}) == 1);
        // The surface is symmetric about each plane of the axes, so the normal at a corner's limit is along the corner,
        // and at a face's middle along the face's axis.
        Array<float> normals;
        normals.resize(info.quadCount * 12);
        prMeshSubdivisionNormals(cage.subdivision, &limit.data()->x, normals.data());
        uint32_t corners = 0;
        uint32_t middles = 0;
        float third = 1 / prF32Sqrt(3);
        for (uint32_t q = 0; q < info.quadCount; ++q) {
            for (uint32_t k = 0; k < 4; ++k) {
                PrVec3 p = limit[info.quads[q * 4 + k]];
                PrVec3 n{normals[(q * 4 + k) * 3], normals[(q * 4 + k) * 3 + 1], normals[(q * 4 + k) * 3 + 2]};
                if (near(p, {0.5f, 0.5f, 0.5f})) {
                    CHECK(near(n, {third, third, third}, 1e-4f));
                    ++corners;
                }
                if (near(p, {limit[info.quads[q * 4 + k]].x, 0, 0}) && p.x > 0.5f) {
                    CHECK(near(n, {1, 0, 0}, 1e-4f));
                    ++middles;
                }
            }
        }
        CHECK(corners == 3);
        CHECK(middles == 4);
    }
}

TEST_CASE("a quad's boundary keeps its corners, rounds them, or makes the quad a hole, by its boundary option") {
    // Along an infinitely sharp boundary, a point moves by the crease rule, 3/4 of itself and 1/8 of each neighbor
    // along the boundary, to the limit 2/3 of itself and 1/6 of each neighbor. A corner of EdgeOnly moves so: from (0,
    // 0), its neighbors at the first level are (0.5, 0) and (0, 0.5), and it is (1/8, 1/8) there and (1/6, 1/6) at its
    // limit. EdgeAndCorner keeps it at (0, 0).
    {
        Cage cage;
        grid(&cage, 1);
        cage.desc.boundary = PrMeshBoundary_EdgeAndCorner;
        CHECK(cage.refine(1).quadCount == 4);
        CHECK(countNear(cage.positions(PrMeshSubdivisionAt_Level), {0, 0, 0}) == 1);
        CHECK(countNear(cage.positions(PrMeshSubdivisionAt_Limit), {0, 0, 0}) == 1);
        CHECK(countNear(cage.positions(PrMeshSubdivisionAt_Limit), {0.5f, 0, 0}) == 1);
    }
    {
        Cage cage;
        grid(&cage, 1);
        cage.desc.boundary = PrMeshBoundary_EdgeOnly;
        CHECK(cage.refine(1).quadCount == 4);
        CHECK(countNear(cage.positions(PrMeshSubdivisionAt_Level), {0.125f, 0.125f, 0}) == 1);
        CHECK(countNear(cage.positions(PrMeshSubdivisionAt_Limit), {1.0f / 6, 1.0f / 6, 0}) == 1);
    }
    {
        // Without boundary interpolation, every face at a boundary point is a hole: of a grid of 3 by 3, the middle
        // face alone is drawn.
        Cage cage;
        grid(&cage, 3);
        cage.desc.boundary = PrMeshBoundary_None;
        PrMeshSubdivisionInfo info = cage.refine(2);
        CHECK(info.quadCount == 16);
        for (uint32_t q = 0; q < info.quadCount; ++q)
            CHECK(info.baseFaces[q] == 4);
    }
}

TEST_CASE("an infinitely sharp crease stays sharp, and a semi-sharp one blends by its sharpness") {
    // The four edges of the cube's face y = 1 are a loop of infinitely sharp edges. Each of its points moves by the
    // crease rule along the loop, and every point of the face is a mean of points of the face, so the face stays in the
    // plane y = 1 at every level and at the limit, with the normal +y inside it. The smooth cube's face bulges below
    // it.
    Cage cage;
    cube(&cage);
    const uint32_t loop[5] = {2, 6, 7, 3, 2};
    for (uint32_t i = 0; i < 4; ++i)
        cage.creases.push(PrMeshCrease{{loop[i], loop[i + 1]}, kPrMeshSharpnessInfinite});
    PrMeshSubdivisionInfo info = cage.refine(3);
    Array<PrVec3> limit = cage.positions(PrMeshSubdivisionAt_Limit);
    Array<float> normals;
    normals.resize(info.quadCount * 12);
    prMeshSubdivisionNormals(cage.subdivision, &limit.data()->x, normals.data());
    uint32_t top = 0;
    for (uint32_t q = 0; q < info.quadCount; ++q) {
        if (info.baseFaces[q] != 3)
            continue;
        for (uint32_t k = 0; k < 4; ++k) {
            ++top;
            CHECK(limit[info.quads[q * 4 + k]].y == doctest::Approx(1));
            CHECK(near({normals[(q * 4 + k) * 3], normals[(q * 4 + k) * 3 + 1], normals[(q * 4 + k) * 3 + 2]},
                {0, 1, 0}, 1e-4f));
        }
    }
    CHECK(top == 64 * 4);
    Cage smooth;
    cube(&smooth);
    smooth.refine(3);
    float highest = -1;
    for (PrVec3 p : smooth.positions(PrMeshSubdivisionAt_Limit))
        highest = prF32Max(highest, p.y);
    CHECK(highest < 0.9f);

    // An edge of sharpness 1/2 has the mean of the smooth edge point and the middle: of the edge from (1, 1, 1) to (-1,
    // 1, 1), the smooth point (0, 0.75, 0.75) and the middle (0, 1, 1) make (0, 0.875, 0.875).
    Cage soft;
    cube(&soft);
    soft.creases.push(PrMeshCrease{{7, 6}, 0.5f});
    soft.refine(1);
    CHECK(countNear(soft.positions(PrMeshSubdivisionAt_Level), {0, 0.875f, 0.875f}) == 1);
}

TEST_CASE("smooth triangles weigh an edge's faces by OpenSubdiv's triangle rule") {
    // A tetrahedron's edge between two triangles, with the smooth rule: each face weighs 0.47 and each end 0.5 (1 - 2 *
    // 0.47) = 0.03 (Sdc::Scheme<CATMARK>::assignSmoothMaskForEdge).
    Cage cage;
    cage.points.push(PrVec3{1, 1, 1});
    cage.points.push(PrVec3{1, -1, -1});
    cage.points.push(PrVec3{-1, 1, -1});
    cage.points.push(PrVec3{-1, -1, 1});
    cage.face({0, 1, 2});
    cage.face({0, 3, 1});
    cage.face({0, 2, 3});
    cage.face({1, 3, 2});
    cage.desc.triangleRule = PrMeshTriangleRule_Smooth;
    cage.refine(1);
    // The edge from point 0 to point 1 has the faces (0, 1, 2) and (0, 3, 1).
    PrVec3 a = cage.points[0];
    PrVec3 b = cage.points[1];
    PrVec3 f0 = (cage.points[0] + cage.points[1] + cage.points[2]) * (1.0f / 3);
    PrVec3 f1 = (cage.points[0] + cage.points[3] + cage.points[1]) * (1.0f / 3);
    PrVec3 expected = (a + b) * 0.03f + (f0 + f1) * 0.47f;
    CHECK(countNear(cage.positions(PrMeshSubdivisionAt_Level), expected) == 1);
    cage.desc.triangleRule = PrMeshTriangleRule_CatmullClark;
    cage.refine(1);
    CHECK(countNear(cage.positions(PrMeshSubdivisionAt_Level), (a + b + f0 + f1) * 0.25f) == 1);
}

TEST_CASE("face-varying data follows its linear interpolation, and keeps each side of a seam its own") {
    // A quad whose values are its points' x and y. With EdgeOnly, its corner is no corner of the surface: with None,
    // the corner's value moves as the corner does, to (1/6, 1/6) at the limit. CornersOnly keeps a region's corner,
    // which a single quad's corners are, at (0, 0). All interpolates bilinearly.
    struct Case {
        PrMeshFaceVaryingLinear option;
        PrVec3 corner;
    };
    const Case cases[] = {
        {PrMeshFaceVaryingLinear_None, {1.0f / 6, 1.0f / 6, 0}},
        {PrMeshFaceVaryingLinear_CornersOnly, {0, 0, 0}},
        {PrMeshFaceVaryingLinear_CornersPlus1, {0, 0, 0}},
        {PrMeshFaceVaryingLinear_Boundaries, {0, 0, 0}},
        {PrMeshFaceVaryingLinear_All, {0, 0, 0}},
    };
    for (const Case& c : cases) {
        Cage cage;
        grid(&cage, 1);
        cage.desc.boundary = PrMeshBoundary_EdgeOnly;
        cage.desc.faceVaryingLinear = c.option;
        PrMeshSubdivisionInfo info = cage.refine(2);
        // A value for each point, which each corner at the point takes.
        const float values[8] = {0, 0, 1, 0, 0, 1, 1, 1};
        Array<float> out;
        out.resize(info.quadCount * 8);
        REQUIRE(prMeshSubdivisionRefineFaceVarying(cage.subdivision, cage.corners.data(), values, 4, 2,
            PrMeshSubdivisionAt_Limit, out.data()) == PrStatus_Ok);
        Array<PrVec3> corners;
        for (uint32_t i = 0; i < info.quadCount * 4; ++i)
            corners.push(PrVec3{out[i * 2], out[i * 2 + 1], 0});
        CAPTURE(c.option);
        CHECK(countNear(corners, c.corner) == 1);
        // A value inside the face is a mean of the values, and the middle is (0.5, 0.5) by symmetry.
        CHECK(countNear(corners, {0.5f, 0.5f, 0}) == 4);
    }

    // Two quads side by side, each with values of its own, as two islands of texture coordinates: the left's in [0, 1]
    // and the right's in [10, 11]. No value of a quad of one is made of the other's.
    Cage cage;
    grid(&cage, 1);
    cage.points.push(PrVec3{2, 0, 0});
    cage.points.push(PrVec3{2, 1, 0});
    cage.face({1, 4, 5, 2});
    PrMeshSubdivisionInfo info = cage.refine(2);
    const uint32_t indices[8] = {0, 1, 2, 3, 4, 5, 6, 7};
    const float values[8] = {0, 0.25f, 1, 0.5f, 10, 10.5f, 11, 10.25f};
    Array<float> out;
    out.resize(info.quadCount * 4);
    REQUIRE(prMeshSubdivisionRefineFaceVarying(cage.subdivision, indices, values, 8, 1, PrMeshSubdivisionAt_Limit,
        out.data()) == PrStatus_Ok);
    for (uint32_t q = 0; q < info.quadCount; ++q) {
        for (uint32_t k = 0; k < 4; ++k) {
            float v = out[q * 4 + k];
            if (info.baseFaces[q] == 0)
                CHECK((v >= 0 && v <= 1));
            else
                CHECK((v >= 10 && v <= 11));
        }
    }
    const uint32_t wrong[8] = {0, 1, 2, 3, 4, 5, 6, 8};
    CHECK(prMeshSubdivisionRefineFaceVarying(cage.subdivision, wrong, values, 8, 1, PrMeshSubdivisionAt_Limit,
        out.data()) == PrStatus_OutOfRange);
}

TEST_CASE("a hole is refined with its neighbors and not drawn, and a cage that does not hold together is refused") {
    Cage whole;
    grid(&whole, 2);
    PrMeshSubdivisionInfo all = whole.refine(1);
    Cage holed;
    grid(&holed, 2);
    holed.holes.push(0);
    PrMeshSubdivisionInfo some = holed.refine(1);
    CHECK(all.quadCount == 16);
    CHECK(some.quadCount == 12);
    Array<PrVec3> a = whole.positions(PrMeshSubdivisionAt_Limit);
    Array<PrVec3> b = holed.positions(PrMeshSubdivisionAt_Limit);
    REQUIRE(a.count() == b.count());
    for (uint32_t i = 0; i < a.count(); ++i)
        CHECK(near(a[i], b[i]));
    CHECK(prMeshSubdivisionQuadCount(whole.counts.data(), whole.counts.count(), 1) == 16);
    CHECK(prMeshSubdivisionQuadCount(whole.counts.data(), whole.counts.count(), 3) == 256);

    PrMeshSubdivisionDesc desc = prMeshSubdivisionDescDefault();
    const uint32_t counts[1] = {2};
    const uint32_t corners[2] = {0, 1};
    desc.pointCount = 2;
    desc.faceCounts = counts;
    desc.faceCount = 1;
    desc.corners = corners;
    desc.cornerCount = 2;
    PrMeshSubdivision* subdivision = nullptr;
    CHECK(prMeshSubdivisionCreate(&desc, &subdivision) == PrStatus_InvalidData);
    CHECK(subdivision == nullptr);
}

TEST_SUITE_END();
