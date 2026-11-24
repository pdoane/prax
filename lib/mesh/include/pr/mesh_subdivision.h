// Mesh subdivision: a polygon mesh as the control cage of a Catmull-Clark surface, refined uniformly.
//
// The rules are OpenSubdiv's for the Catmull-Clark scheme, with the options that OpenUSD's UsdGeomMesh exposes: the
// interpolation of boundaries, of face-varying data and of triangles, creases and corners of any sharpness, and holes.
// A polygon mesh is laid out as pr/mesh_polygons.h lays it out: a count of corners for each face, and the point of each
// corner, face after face.
//
// A refinement cuts each face of n corners into n quads at its first level, and each quad into four at each level
// after. Data that is interpolated as positions are is read at the last level's points, or at the limit surface that
// the refinement converges to, where each point of the last level lands.

#pragma once

#include "pr/base.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// How the surface treats its boundary (UsdGeomMesh's `interpolateBoundary`, OpenSubdiv's VtxBoundaryInterpolation).
enum {
    // The faces at a boundary point are holes, which support the faces inside them and are not drawn.
    PrMeshBoundary_None,

    // The boundary is a smooth curve through its points' limits, to which the surface extends.
    PrMeshBoundary_EdgeOnly,

    // As EdgeOnly, and the curve interpolates each corner: a point of exactly one face.
    PrMeshBoundary_EdgeAndCorner,
};
typedef uint8_t PrMeshBoundary;

// Where face-varying data is interpolated linearly instead of smoothly (UsdGeomMesh's `faceVaryingLinearInterpolation`,
// OpenSubdiv's FVarLinearInterpolation). A region is a set of faces about a point whose corners share one value there,
// and its boundary is where the values differ or the mesh ends.
enum {
    PrMeshFaceVaryingLinear_None,           // smooth wherever the surface is smooth
    PrMeshFaceVaryingLinear_CornersOnly,    // a region's corner, which is of one face, keeps its value
    PrMeshFaceVaryingLinear_CornersPlus1,   // CornersOnly, and a point where three regions or more meet
    PrMeshFaceVaryingLinear_CornersPlus2,   // CornersPlus1, and the end of a seam inside a region
    PrMeshFaceVaryingLinear_Boundaries,     // linear along every region's boundary
    PrMeshFaceVaryingLinear_All,            // linear everywhere
};
typedef uint8_t PrMeshFaceVaryingLinear;

// The weights of a triangle's subdivision (UsdGeomMesh's `triangleSubdivisionRule`): Catmull-Clark's, or OpenSubdiv's
// smooth triangle weights, which change the points of a triangle's edges.
enum {
    PrMeshTriangleRule_CatmullClark,
    PrMeshTriangleRule_Smooth,
};
typedef uint8_t PrMeshTriangleRule;

// The sharpness that makes an edge or a point infinitely sharp. A sharpness of zero has no effect, and one between is a
// semi-sharp feature that each level of refinement makes one less sharp.
PR_CONSTANT float kPrMeshSharpnessInfinite = 10;

// An edge between two points, and its sharpness.
typedef struct PrMeshCrease {
    uint32_t points[2];
    float sharpness;
} PrMeshCrease;

// A point and its sharpness.
typedef struct PrMeshSharpPoint {
    uint32_t point;
    float sharpness;
} PrMeshSharpPoint;

// A control cage and how it is refined. An edge that `creases` names twice takes the last sharpness. An edge of no face
// is ignored, and so is a crease of an edge that the faces do not have.
typedef struct PrMeshSubdivisionDesc {
    uint32_t pointCount;
    const uint32_t* PR_NULLABLE faceCounts;
    uint32_t faceCount;
    const uint32_t* PR_NULLABLE corners;    // the point of each corner of each face
    uint32_t cornerCount;
    const PrMeshCrease* PR_NULLABLE creases;
    uint32_t creaseCount;
    const PrMeshSharpPoint* PR_NULLABLE sharpPoints;
    uint32_t sharpPointCount;
    const uint32_t* PR_NULLABLE holes;      // faces that are not drawn
    uint32_t holeCount;
    PrMeshBoundary boundary;
    PrMeshFaceVaryingLinear faceVaryingLinear;
    PrMeshTriangleRule triangleRule;
    uint32_t levels;                        // at least one
} PrMeshSubdivisionDesc;

// Returns a description of no faces, refined one level, by UsdGeomMesh's defaults: EdgeAndCorner, CornersPlus1 and
// CatmullClark.
PrMeshSubdivisionDesc prMeshSubdivisionDescDefault(void);

// Returns the number of quads that `levels` levels of refinement make of faces of `counts` corners, holes included: the
// sum of the counts times 4 to the power of `levels` - 1, or the face count itself for no level. Returns UINT64_MAX if
// the number does not fit in 64 bits.
uint64_t prMeshSubdivisionQuadCount(const uint32_t* PR_NULLABLE counts, uint32_t faceCount, uint32_t levels);

// Where refined data is read: at the last level's points, or at their limits on the surface.
enum {
    PrMeshSubdivisionAt_Level,
    PrMeshSubdivisionAt_Limit,
};
typedef uint8_t PrMeshSubdivisionAt;

// A refined mesh: the topology of each level, from which data of the cage is refined. It is immutable once created, so
// any number of threads may refine data with it at once.
typedef struct PrMeshSubdivision PrMeshSubdivision;

// Refines the cage that `desc` describes. Returns InvalidData for a face of fewer than three corners, counts that do
// not sum to `cornerCount`, or a corner, a crease, a sharp point or a hole that names nothing, and Limit for a
// refinement whose counts do not fit 32 bits. On failure, `*out` is null.
PrStatus prMeshSubdivisionCreate(const PrMeshSubdivisionDesc* desc, PrMeshSubdivision* PR_NULLABLE* PR_NONNULL out);

// Frees the refinement.
void prMeshSubdivisionDestroy(PrMeshSubdivision* PR_NULLABLE subdivision);

// The refined mesh: its points, and its quads that are not holes, each four points counterclockwise as their faces of
// the cage wind, with the face of the cage that each is in. The arrays stay valid for the subdivision's life.
typedef struct PrMeshSubdivisionInfo {
    uint32_t pointCount;
    uint32_t quadCount;
    const uint32_t* PR_NULLABLE quads;      // four points each
    const uint32_t* PR_NULLABLE baseFaces;  // by quad
} PrMeshSubdivisionInfo;

// Returns the refined mesh.
PrMeshSubdivisionInfo prMeshSubdivisionInfo(const PrMeshSubdivision* subdivision);

// Refines data that each point of the cage carries, `width` floats each, as the points are refined, and writes its
// value `at` each refined point to `out`. Positions are refined so.
void prMeshSubdivisionRefineVertex(const PrMeshSubdivision* subdivision, const float* values, uint32_t width,
    PrMeshSubdivisionAt at, float* out);

// Refines data that each point of the cage carries, `width` floats each, linearly over each face, and writes the value
// of each refined point to `out` (UsdGeomPrimvar's `varying`).
void prMeshSubdivisionRefineVarying(const PrMeshSubdivision* subdivision, const float* values, uint32_t width, float* out);

// Refines face-varying data: `indices` gives each corner of the cage the value that it has, of `valueCount` values of
// `width` floats each. Writes the value `at` each corner of each quad to `out`, four values a quad, smooth or linear as
// the description's face-varying interpolation says. Returns OutOfRange for an index that is not less than
// `valueCount`, and writes nothing then.
PrStatus prMeshSubdivisionRefineFaceVarying(const PrMeshSubdivision* subdivision, const uint32_t* indices,
    const float* values, uint32_t valueCount, uint32_t width, PrMeshSubdivisionAt at, float* out);

// Writes the unit normal of each corner of each quad to `out`, three floats each, from `positions`, the limit positions
// of the refined points (prMeshSubdivisionRefineVertex). A point where the surface is smooth has the normal of the
// limit surface. A point on an infinitely sharp crease, on the boundary or at a corner has, for each set of quads
// between its sharp edges, the normal of those quads' plane on average. The normals point to the side from which the
// quads wind counterclockwise.
void prMeshSubdivisionNormals(const PrMeshSubdivision* subdivision, const float* positions, float* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
