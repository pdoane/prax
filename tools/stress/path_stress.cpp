// The paths stress test (./dev.sh stress paths): lib/path's fills and combinations over random shapes, each made from a
// seed, so that a shape that fails is made again from its kind and seed.
//
// `path_stress [--seeds N] [--minutes M] [--kind KIND --seed SEED]` checks the shape of each kind for seeds 0 to N - 1,
// 60 by default, or for as many seeds as M minutes allow, or the one shape that a kind and a seed name. It prints each
// shape that fails, with its kind, its seed and what went wrong, and a count of the shapes of each kind, and exits with
// 1 if any failed. The kinds, and what is checked of each:
//
//   polygons   one to three rings of 3 to 14 points within 100 by 100, every fourth shape snapped to a grid of 20 for
//              shared vertices and collinear edges: the tessellator's triangles cover each point of a grid once where
//              the fill rule fills it and not at all elsewhere, by both rules; and with a fringe, so wherever the point
//              lies away from the boundary
//   curves     one to three contours through points within 120 by 120, a third of their segments quadratic, and a box
//              that cuts them on some sides: the sparse rasterizer's spans of each kind, cut to the box, cover each
//              pixel at most once, and as the rasterizer covers it, by both rules
//   pairs      two self-intersecting polygons within 100 by 100: the two combined by each operation, by both rules,
//              wind once around what they cover, and cover each point of a grid as the shapes' windings say they do

#include "pr/array.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/float_convert.h"
#include "pr/min_max.h"
#include "pr/path.h"
#include "pr/path_polyline.h"
#include "pr/path_rasterizer.h"
#include "pr/path_sparse.h"
#include "pr/path_tessellator.h"
#include "pr/random.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/time.h"

#include "tools/harness/harness.h"

#include <stdlib.h>

using namespace harness;
using namespace pr;

namespace {

constexpr PrPathFillRule kRules[] = {PrPathFillRule_NonZero, PrPathFillRule_EvenOdd};

const char* ruleName(PrPathFillRule rule) {
    return rule == PrPathFillRule_NonZero ? "nonzero" : "evenodd";
}

// A shape: its paths, and the box that a fill of curves is cut to.
struct Shape {
    Array<PrPath*> paths;
    PrIRect box{};

    ~Shape() {
        for (PrPath* path : paths)
            prPathDestroy(path);
    }
};

// The kinds of shape, each with its own check.
enum {
    Kind_Polygons,
    Kind_Curves,
    Kind_Pairs,
    Kind_Count,
};
typedef uint8_t Kind;

constexpr const char* kKindNames[Kind_Count] = {"polygons", "curves", "pairs"};

// The generator of the shape of `kind` and `seed`, whose sequence no other shape's generator shares.
PrRandom generatorOf(Kind kind, uint64_t seed) {
    return PrRandom{.state = seed * Kind_Count + kind};
}

PrVec2 pointWithin(PrRandom* random, float size, PrVec2 shift = {}) {
    float x = prRandomF32(random) * size + shift.x;
    return PrVec2{x, prRandomF32(random) * size + shift.y};
}

void polygonsOf(PrRandom* random, uint64_t seed, Shape* shape) {
    PrPath* path = prPathCreate();
    shape->paths.push(path);
    for (uint64_t ring = 0; ring < 1 + seed % 3; ++ring) {
        uint32_t count = 3 + prRandomU32Below(random, 12);
        for (uint32_t i = 0; i < count; ++i) {
            PrVec2 p = pointWithin(random, 100);
            if (seed % 4 == 0)
                p = PrVec2{prF32Floor(p.x / 20) * 20, prF32Floor(p.y / 20) * 20};
            if (i == 0)
                prPathMoveTo(path, p);
            else
                prPathLineTo(path, p);
        }
        prPathClose(path);
    }
}

void curvesOf(PrRandom* random, Shape* shape) {
    PrPath* path = prPathCreate();
    shape->paths.push(path);
    float shiftX = prRandomF32(random) * 3 - 1.5f;
    PrVec2 shift{shiftX, prRandomF32(random) * 3 - 1.5f};
    uint32_t contours = 1 + prRandomU32Below(random, 3);
    for (uint32_t c = 0; c < contours; ++c) {
        prPathMoveTo(path, pointWithin(random, 120, shift));
        uint32_t segments = 2 + prRandomU32Below(random, 8);
        for (uint32_t i = 0; i < segments; ++i) {
            if (prRandomF32(random) < 0.3f) {
                PrVec2 control = pointWithin(random, 120, shift);
                prPathQuadTo(path, control, pointWithin(random, 120, shift));
            } else {
                prPathLineTo(path, pointWithin(random, 120, shift));
            }
        }
        prPathClose(path);
    }
    int32_t left = int32_t(prRandomU32Below(random, 30)) - 10;
    int32_t top = int32_t(prRandomU32Below(random, 30)) - 10;
    int32_t width = 60 + int32_t(prRandomU32Below(random, 80));
    shape->box = PrIRect{left, top, left + width, top + 60 + int32_t(prRandomU32Below(random, 80))};
}

void pairsOf(PrRandom* random, uint64_t seed, Shape* shape) {
    // The polygons have more points as the seed grows, through a cycle of twelve sizes.
    const uint32_t counts[] = {12 + uint32_t(seed % 12), 9 + uint32_t(seed % 12)};
    for (uint32_t count : counts) {
        PrPath* path = prPathCreate();
        shape->paths.push(path);
        for (uint32_t i = 0; i < count; ++i) {
            if (i == 0)
                prPathMoveTo(path, pointWithin(random, 100));
            else
                prPathLineTo(path, pointWithin(random, 100));
        }
        prPathClose(path);
    }
}

double twiceArea(PrVec2 a, PrVec2 b, PrVec2 c) {
    return (double(b.x) - double(a.x)) * (double(c.y) - double(a.y)) -
        (double(b.y) - double(a.y)) * (double(c.x) - double(a.x));
}

// Calls `each` with the ends of each edge of a path of straight contours.
template <typename Each>
void edges(const PrPath* path, Each each) {
    const PrPathVerb* verbs = prPathVerbs(path);
    const PrVec2* points = prPathPoints(path);
    uint32_t at = 0;
    uint32_t start = 0;
    for (uint32_t i = 0; i < prPathVerbCount(path); ++i) {
        if (verbs[i] == PrPathVerb_Move) {
            start = at++;
        } else if (verbs[i] == PrPathVerb_Line) {
            ++at;
        } else if (verbs[i] == PrPathVerb_Close) {
            for (uint32_t k = start; k < at; ++k)
                each(points[k], points[k + 1 < at ? k + 1 : start]);
        }
    }
}

// The winding of a path of straight contours around a point, counted by the crossings of a ray toward +x.
int winding(const PrPath* path, PrVec2 p) {
    int w = 0;
    edges(path, [&](PrVec2 a, PrVec2 b) {
        if ((a.y <= p.y) == (b.y <= p.y))
            return;
        float x = a.x + (p.y - a.y) / (b.y - a.y) * (b.x - a.x);
        if (x > p.x)
            w += b.y > a.y ? 1 : -1;
    });
    return w;
}

bool fills(PrPathFillRule rule, int w) {
    return rule == PrPathFillRule_EvenOdd ? (w & 1) != 0 : w != 0;
}

// The distance from the point to the nearest edge of a path of straight contours.
double nearestEdge(const PrPath* path, PrVec2 p) {
    double nearest = 1e9;
    edges(path, [&](PrVec2 a, PrVec2 b) {
        double dx = double(b.x) - double(a.x);
        double dy = double(b.y) - double(a.y);
        double length2 = dx * dx + dy * dy;
        double u = length2 > 0 ? ((double(p.x) - double(a.x)) * dx + (double(p.y) - double(a.y)) * dy) / length2 : 0;
        u = u < 0 ? 0 : u > 1 ? 1 : u;
        double ex = double(a.x) + u * dx - double(p.x);
        double ey = double(a.y) + u * dy - double(p.y);
        nearest = prF64Min(nearest, prF64Sqrt(ex * ex + ey * ey));
    });
    return nearest;
}

// The number of triangles of the mesh that contain the point.
uint32_t containing(const PrPathMesh& mesh, PrVec2 p) {
    uint32_t count = 0;
    for (uint32_t i = 0; i + 2 < mesh.indexCount; i += 3) {
        PrVec2 a = mesh.points[mesh.indices[i]];
        PrVec2 b = mesh.points[mesh.indices[i + 1]];
        PrVec2 c = mesh.points[mesh.indices[i + 2]];
        double d1 = twiceArea(a, b, p);
        double d2 = twiceArea(b, c, p);
        double d3 = twiceArea(c, a, p);
        if ((d1 > 0 && d2 > 0 && d3 > 0) || (d1 < 0 && d2 < 0 && d3 < 0))
            ++count;
    }
    return count;
}

String polygons(const PrPath* path) {
    PrPathTessellator* t = prPathTessellatorCreate();
    PrPathPolyline polyline{};
    prPathFlatten(path, prAffine2Identity(), 0.1f, PrPathFlattening_Balanced, &polyline);
    String detail;
    for (PrPathFillRule rule : kRules) {
        PrPathMesh mesh = prPathTessellatorFill(t, &polyline, rule, 0);
        uint32_t wrong = 0;
        // Points off a grid of 20 and its diagonals, where the snapped shapes put their vertices and edges.
        for (int sy = 0; sy < 40; ++sy) {
            for (int sx = 0; sx < 40; ++sx) {
                PrVec2 p{float(sx) * 2.5f + 0.3173f, float(sy) * 2.5f + 0.7331f};
                wrong += containing(mesh, p) != (fills(rule, winding(path, p)) ? 1u : 0u) ? 1 : 0;
            }
        }
        if (wrong != 0 && detail.isEmpty())
            detail = format("{}: {} points covered otherwise", ruleName(rule), wrong);
    }
    // With a fringe, the points away from the boundary.
    PrPathMesh mesh = prPathTessellatorFill(t, &polyline, PrPathFillRule_NonZero, 1);
    uint32_t wrong = 0;
    for (int sy = 0; sy < 50; ++sy) {
        for (int sx = 0; sx < 50; ++sx) {
            PrVec2 p{float(sx) * 2 + 0.3173f, float(sy) * 2 + 0.7331f};
            if (nearestEdge(path, p) < 1.5)
                continue;
            wrong += containing(mesh, p) != (winding(path, p) != 0 ? 1u : 0u) ? 1 : 0;
        }
    }
    if (wrong != 0 && detail.isEmpty())
        detail = format("with a fringe: {} points away from the boundary covered otherwise", wrong);
    prPathPolylineReset(&polyline);
    prPathTessellatorDestroy(t);
    return detail;
}

float coverageOfWinding(float winding, PrPathFillRule rule) {
    float magnitude = prF32Abs(winding);
    if (rule == PrPathFillRule_EvenOdd) {
        magnitude -= 2 * prF32Floor(magnitude / 2);
        return magnitude > 1 ? 2 - magnitude : magnitude;
    }
    return prF32Min(magnitude, 1.0f);
}

// The integral of clamp(u, 0, 1) from 0 to u.
float integral(float u) {
    if (u <= 0)
        return 0;
    return u < 1 ? u * u / 2 : u - 0.5f;
}

// The winding of a pixel in a tile record, as pr/path_sparse.h defines it.
float tileWinding(const float* record, uint32_t height, float px, uint32_t row) {
    uint32_t count = uint32_t(record[0]);
    float winding = record[1 + row];
    const float* segments = record + 1 + height;
    for (uint32_t i = 0; i < count; ++i) {
        const float* s = segments + i * 4;
        float top = prF32Min(s[1], s[3]);
        float bottom = prF32Max(s[1], s[3]);
        float y0 = prF32Max(top, float(row));
        float y1 = prF32Min(bottom, float(row + 1));
        if (!(y1 > y0))
            continue;
        auto xAt = [&](float y) { return s[0] + (s[2] - s[0]) * (y - s[1]) / (s[3] - s[1]); };
        float xa = xAt(y0);
        float xb = xAt(y1);
        float average;
        if (prF32Abs(xb - xa) < 1e-6f)
            average = prF32Min(prF32Max(px + 1 - (xa + xb) / 2, 0.0f), 1.0f);
        else
            average = (integral(px + 1 - xa) - integral(px + 1 - xb)) / (xb - xa);
        winding += (s[3] > s[1] ? 1 : -1) * (y1 - y0) * average;
    }
    return winding;
}

// Renders the spans into the pixels of the box. Returns what went wrong: a span outside the box, or a pixel that two
// spans cover.
String render(const PrPathSparse& sparse, const PrPathSparseRasterizerOptions& options, PrPathFillRule rule,
        PrIRect box, Array<uint8_t>* pixels) {
    uint32_t width = uint32_t(box.right - box.left);
    uint32_t height = uint32_t(box.bottom - box.top);
    Array<uint8_t> covered(size_t(width) * height);
    for (uint32_t i = 0; i < sparse.spanCount; ++i) {
        const PrPathSparseSpan& s = sparse.spans[i];
        if (s.origin.x < box.left || s.origin.y < box.top || s.origin.x + int32_t(s.extent.x) > box.right ||
                s.origin.y + int32_t(s.extent.y) > box.bottom)
            return format("span {} lies outside the box", i);
        for (uint32_t y = 0; y < s.extent.y; ++y) {
            for (uint32_t x = 0; x < s.extent.x; ++x) {
                uint32_t row = uint32_t(s.origin.y - box.top + int32_t(y));
                uint32_t at = row * width + uint32_t(s.origin.x - box.left + int32_t(x));
                if (covered[at] != 0)
                    return format("span {} covers a pixel that another covers", i);
                covered[at] = 1;
                uint8_t value = 255;
                if (s.data != kPrPathSparseSolid && options.kind == PrPathSparseKind_Coverage) {
                    value = sparse.coverage[s.data + y * s.extent.x + x];
                } else if (s.data != kPrPathSparseSolid) {
                    uint32_t tile = x / options.tileExtent.x;
                    const float* record = sparse.tileData + s.data;
                    for (uint32_t k = 0; k < tile; ++k)
                        record += 1 + s.extent.y + uint32_t(record[0]) * 4;
                    float px = float(x - tile * options.tileExtent.x);
                    value = uint8_t(coverageOfWinding(tileWinding(record, s.extent.y, px, y), rule) * 255 + 0.5f);
                }
                (*pixels)[at] = value;
            }
        }
    }
    return {};
}

String curves(const PrPath* path, PrIRect box) {
    const PrPathSparseRasterizerOptions kinds[] = {
        {PrPathSparseKind_Coverage, {4, 4}},
        {PrPathSparseKind_Segments, {16, 16}},
        {PrPathSparseKind_Segments, {8, 4}},
        {PrPathSparseKind_Coverage, {16, 2}},
    };
    uint32_t width = uint32_t(box.right - box.left);
    uint32_t height = uint32_t(box.bottom - box.top);
    PrPathPolyline polyline{};
    prPathFlatten(path, prAffine2Identity(), 0.05f, PrPathFlattening_Balanced, &polyline);
    PrPathRasterizer* reference = prPathRasterizerCreate();
    String detail;
    for (PrPathFillRule rule : kRules) {
        Array<uint8_t> expected(size_t(width) * height);
        PrPixels mask{expected.data(), width, {width, height}};
        prPathRasterizerFill(reference, &polyline, rule, PrPathCoverage_Area, PrIVec2{box.left, box.top}, mask);
        for (const PrPathSparseRasterizerOptions& options : kinds) {
            PrPathSparseRasterizer* rasterizer = prPathSparseRasterizerCreate(&options);
            PrPathSparse sparse = prPathSparseRasterizerFill(rasterizer, &polyline, rule, box);
            Array<uint8_t> drawn(size_t(width) * height);
            String wrong = render(sparse, options, rule, box, &drawn);
            int largest = 0;
            for (uint32_t i = 0; wrong.isEmpty() && i < drawn.count(); ++i) {
                int difference = int(drawn[i]) - int(expected[i]);
                largest = max(largest, difference < 0 ? -difference : difference);
            }
            if (wrong.isEmpty() && largest > 2)
                wrong = format("a pixel differs by {} from the rasterizer's", largest);
            if (!wrong.isEmpty() && detail.isEmpty()) {
                detail = format("{}, {} tiles of {}x{}: {}", ruleName(rule),
                    options.kind == PrPathSparseKind_Coverage ? "coverage" : "segment", options.tileExtent.x,
                    options.tileExtent.y, wrong);
            }
            prPathSparseRasterizerDestroy(rasterizer);
        }
    }
    prPathRasterizerDestroy(reference);
    prPathPolylineReset(&polyline);
    return detail;
}

// Returns true if the combination `op` covers a point that the first region covers if `ia` and the second if `ib`.
bool combines(PrPathPolylineOp op, bool ia, bool ib) {
    if (op == PrPathPolylineOp_Union)
        return ia || ib;
    if (op == PrPathPolylineOp_Intersect)
        return ia && ib;
    if (op == PrPathPolylineOp_Difference)
        return ia && !ib;
    return ia != ib;
}

String pairs(const PrPath* a, const PrPath* b) {
    const PrPathPolylineOp ops[] = {
        PrPathPolylineOp_Union, PrPathPolylineOp_Intersect, PrPathPolylineOp_Difference, PrPathPolylineOp_Xor,
    };
    const char* const names[] = {"union", "intersect", "difference", "xor"};
    PrPathPolyline flatA{};
    PrPathPolyline flatB{};
    prPathFlatten(a, prAffine2Identity(), 0.01f, PrPathFlattening_Inside, &flatA);
    prPathFlatten(b, prAffine2Identity(), 0.01f, PrPathFlattening_Inside, &flatB);
    String detail;
    for (PrPathFillRule rule : kRules) {
        for (uint32_t o = 0; o < countOf(ops); ++o) {
            PrPathPolyline result{};
            prPathPolylineCombine(&flatA, rule, &flatB, rule, ops[o], &result);
            PrPath* out = prPathCreate();
            prPathAddPolyline(out, &result, prAffine2Identity());
            uint32_t wrong = 0;
            uint32_t windings = 0;
            for (uint32_t y = 0; y < 50; ++y) {
                for (uint32_t x = 0; x < 50; ++x) {
                    PrVec2 p{float(x) * 2 + 0.37f, float(y) * 2 + 0.61f};
                    bool ia = fills(rule, winding(a, p));
                    bool ib = fills(rule, winding(b, p));
                    bool expected = combines(ops[o], ia, ib);
                    int w = winding(out, p);
                    windings += w < -1 || w > 1 ? 1 : 0;
                    wrong += (w != 0) != expected ? 1 : 0;
                }
            }
            if ((wrong != 0 || windings != 0) && detail.isEmpty()) {
                detail = format("{} by {}: {} points covered otherwise, {} wound more than once", names[o],
                    ruleName(rule), wrong, windings);
            }
            prPathDestroy(out);
            prPathPolylineReset(&result);
        }
    }
    prPathPolylineReset(&flatA);
    prPathPolylineReset(&flatB);
    return detail;
}

// Makes the shape of `kind` and `seed`, and returns what the library does wrong with it, or an empty string.
String check(Kind kind, uint64_t seed) {
    PrRandom random = generatorOf(kind, seed);
    Shape shape;
    if (kind == Kind_Polygons) {
        polygonsOf(&random, seed, &shape);
        return polygons(shape.paths[0]);
    }
    if (kind == Kind_Curves) {
        curvesOf(&random, &shape);
        return curves(shape.paths[0], shape.box);
    }
    pairsOf(&random, seed, &shape);
    return pairs(shape.paths[0], shape.paths[1]);
}

// Checks the shape of `kind` and `seed`, and prints it if it fails. Returns true if it passes.
bool passes(Kind kind, uint64_t seed) {
    String detail = check(kind, seed);
    if (detail.isEmpty())
        return true;
    harnessWriteLine(format("{} seed {}: {}", kKindNames[kind], seed, detail));
    return false;
}

[[noreturn]] void usage() {
    harnessWriteLine("usage: path_stress [--seeds N] [--minutes M] [--kind polygons|curves|pairs --seed SEED]");
    exit(2);
}

} // namespace

int main(int argc, char** argv) {
    uint64_t seeds = 60;
    double minutes = 0;
    int kind = -1;
    int64_t only = -1;
    for (int i = 1; i < argc; ++i) {
        PrStringView arg(argv[i]);
        if (i + 1 >= argc)
            usage();
        PrStringView value(argv[++i]);
        double number = 0;
        if (arg != "--kind" && prF64ParsePrefix(value, &number) != value.size)
            usage();
        if (arg == "--seeds") {
            seeds = uint64_t(number);
        } else if (arg == "--minutes") {
            minutes = number;
        } else if (arg == "--seed") {
            only = int64_t(number);
        } else if (arg == "--kind") {
            for (int k = 0; k < Kind_Count; ++k)
                kind = value == kKindNames[k] ? k : kind;
            if (kind < 0)
                usage();
        } else {
            usage();
        }
    }
    if ((kind < 0) != (only < 0))
        usage();
    if (only >= 0)
        return passes(Kind(kind), uint64_t(only)) ? 0 : 1;
    // Each kind's shape of each seed in turn, until the seeds or the minutes run out.
    double end = prTimeMonotonicMilliseconds() + minutes * 60000;
    uint64_t checked = 0;
    uint32_t failed = 0;
    for (uint64_t seed = 0; minutes > 0 ? prTimeMonotonicMilliseconds() < end : seed < seeds; ++seed) {
        for (int k = 0; k < Kind_Count; ++k)
            failed += passes(Kind(k), seed) ? 0 : 1;
        ++checked;
    }
    harnessWriteLine(format("paths: {} shapes of each kind checked, {} failed", checked, failed));
    return failed == 0 ? 0 : 1;
}
