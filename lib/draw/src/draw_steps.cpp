// Filters as steps: a layer's filter graph, evaluated as steps over the layer's box, grouped into passes that each
// compute into a surface of their own. A wide blur halves its input to lower resolutions and expands its result back, a
// shadow blurs its alpha alone and tints and composites it in one step, conversions between encoded color and linear
// light are steps of their own, and a pass computes a head step that reads other pixels and then steps that read its
// result and other inputs at the pixel.

#include "draw/src/draw_steps.h"

#include "pr/color_space.h"
#include "pr/draw_filter.h"
#include "pr/float.h"
#include "pr/mem.h"
#include "pr/raw_array.h"

#include "draw/src/draw_bounds.h"
#include "draw/src/draw_filter.h"
#include "draw/src/draw_layers.h"
#include "draw/src/draw_lower.h"

namespace pr_impl {

namespace {

// Adds a transient surface of the steps over `box`, and returns it.
uint32_t surfaceAdd(DrawStepsHost& w, PrIRect box, PrDrawSurfaceFormat format, PrDrawSurfaceCause cause) {
    DrawPlanStorage& p = *w.storage;
    p.surfaces.push(PrDrawPlanSurface{.box = box, .kind = PrDrawSurfaceKind_Transient, .format = format, .cause = cause});
    return p.surfaces.count - 1;
}

// Adds a view of a surface alone, and returns it.
uint32_t viewAdd(DrawStepsHost& w, uint32_t surface) {
    w.storage->views.push(PrDrawPlanView{.surface = surface + 1});
    return w.storage->views.count - 1;
}

// Adds a step's data to the plan's, and returns where it starts.
uint32_t stepDataAdd(DrawStepsHost& w, const float* data, uint32_t count) {
    RawArray<float>& stepData = w.storage->stepData;
    stepData.append(data, count);
    return stepData.count - count;
}

// Adds a pass of steps into `surface`, after the passes that draw the surfaces of the views that they read.
void stepsAdd(DrawStepsHost& w, uint32_t surface, const PrDrawPlanStep* steps, uint32_t count) {
    DrawPlanStorage& p = *w.storage;
    RawArray<uint32_t> reads;
    for (uint32_t i = 0; i < count; ++i) {
        for (uint32_t input : steps[i].inputs) {
            PR_ASSERT((input < uint32_t(kPrDrawStepInputEarlier) || input + 1 == uint32_t(kPrDrawStepInputEarlier) + i) &&
                "a step of a pass reads no result but the one just before it");
            uint32_t view = input != 0 && input < uint32_t(kPrDrawStepInputEarlier) ? input - 1 : kArrayMissing;
            while (view != kArrayMissing) {
                const PrDrawPlanView& v = p.views.data[view];
                if (v.surface != 0 && reads.find(v.surface - 1) == kArrayMissing)
                    reads.push(v.surface - 1);
                view = v.under != 0 ? v.under - 1 : kArrayMissing;
            }
        }
    }
    p.surfaces.data[surface].flags |= PrDrawSurfaceFlag_Drawn;
    const uint32_t first = p.steps.count;
    p.steps.append(steps, count);
    const PrDrawPlanPass pass{.surface = surface, .step = first, .stepCount = count, .kind = PrDrawPassKind_Step};
    w.passFn(w.context, pass, reads.data, reads.count);
    reads.reset();
}

// The number of blurred levels, the unblurred input included, that a progressive blur mixes between.
constexpr uint32_t kProgressiveLevels = 5;

// How far a blur's kernel reaches, in sigmas, within the reach that bounds every blur (prDrawBlurReach). The Gaussian's
// tail past it holds 0.05% of the weight, which the kernel gives to the taps within it. A step edge blurred by the cut
// kernel lies within 0.03% of the range of the edge blurred by the whole Gaussian, which a blur in linear light keeps
// within a fraction of an 8-bit level once encoded.
constexpr float kBlurSupport = 3.5f;

// The least sigma, in the pixels of a halved input, that a blur halves its input down to. A blur of a sigma at least
// twice as wide halves its input along that axis (Reduce), blurs at the lower resolution and expands the result back
// (Expand), one halving at a time, so that its cost stays near that of this sigma however wide the blur is. A blurred
// input holds no detail finer than its sigma, so the halved pixels resolve what the blur keeps, and a sigma of two of
// them keeps an edge that moves by a pixel from moving by a halved pixel. On the GPU, a pass costs about twenty
// microseconds beyond its pixels, which halving pays back from a sigma of twice this.
constexpr float kReducedSigma = 2;

// The most halvings of an input along an axis, which bounds a plan's surfaces for any sigma.
constexpr uint32_t kMaxReductions = 12;

int32_t kernelRadius(float sigma) {
    return sigma > 0 ? int32_t(prF32Ceil(sigma * kBlurSupport)) : 0;
}

uint32_t reductionsOf(float sigma) {
    uint32_t n = 0;
    while (sigma * 0.5f >= kReducedSigma && n < kMaxReductions) {
        sigma *= 0.5f;
        ++n;
    }
    return n;
}

// Returns the sigma, in the pixels of an input halved `n` times, that blurs as `sigma` full pixels do. Each halving
// (weights 1, 3, 3, 1) and each expansion (bilinear, at the quarter points between pixels) spreads the result by a
// variance of 3/16 of a pixel of the halved side, which the sigma leaves out.
float reducedSigma(float sigma, uint32_t n) {
    float scale = 1 / float(1u << n);
    float s = sigma * scale;
    float spread = 0.5f * (1 - scale * scale);
    return n == 0 ? s : prF32Sqrt(prF32Max(s * s - spread, 0));
}

// Returns how many pixels a blur of `sigma` pixels reads on each side of a pixel along an axis. Each halving reads a
// pixel past the pixels that it fills, and each expansion one more of the halved side, so a reduced blur reads past its
// kernel by a few pixels of each level, which can lie beyond the blur's reach.
int32_t blurReads(float sigma) {
    uint32_t n = reductionsOf(sigma);
    int32_t radius = kernelRadius(reducedSigma(sigma, n));
    return n == 0 ? radius : int32_t(1u << n) * (radius + 3) - 3;
}

PrIRect outsetAxes(PrIRect box, int32_t x, int32_t y) {
    return PrIRect{box.left - x, box.top - y, box.right + x, box.bottom + y};
}

// Returns the box's pixels at half the resolution along each axis that halves: those that cover its pixels.
PrIRect halved(PrIRect box, bool x, bool y) {
    auto down = [](int32_t v) { return v >> 1; };
    auto up = [](int32_t v) { return (v + 1) >> 1; };
    return PrIRect{
        x ? down(box.left) : box.left, y ? down(box.top) : box.top, x ? up(box.right) : box.right,
        y ? up(box.bottom) : box.bottom,
    };
}

// Returns the pixels of the halved side that an expansion reads to fill the box: the two nearest centers of each of its
// pixels, along each axis that doubles.
PrIRect expansionReads(PrIRect box, bool x, bool y) {
    auto first = [](int32_t v) { return int32_t(prF32Floor((float(v) + 0.5f) * 0.5f - 0.5f)); };
    auto end = [](int32_t v) { return int32_t(prF32Floor((float(v) - 0.5f) * 0.5f - 0.5f)) + 2; };
    return PrIRect{
        x ? first(box.left) : box.left, y ? first(box.top) : box.top, x ? end(box.right) : box.right,
        y ? end(box.bottom) : box.bottom,
    };
}

// Returns the pixels of the input that a halving reads to fill the box: 2p - 1 to 2p + 2 for each pixel p, along each
// axis that halves.
PrIRect reductionReads(PrIRect box, bool x, bool y) {
    return PrIRect{
        x ? box.left * 2 - 1 : box.left, y ? box.top * 2 - 1 : box.top, x ? box.right * 2 + 1 : box.right,
        y ? box.bottom * 2 + 1 : box.bottom,
    };
}

bool holds(PrIRect outer, PrIRect inner) {
    return inner.left >= outer.left && inner.top >= outer.top && inner.right <= outer.right &&
        inner.bottom <= outer.bottom;
}

void rectValues(PrIRect r, float* out) {
    out[0] = float(r.left);
    out[1] = float(r.top);
    out[2] = float(r.right);
    out[3] = float(r.bottom);
}

// What a step computes in, which becomes the conversions of its inputs and what its result holds.
enum : uint32_t {
    Intent_Linear = 1u << 0,        // computes in linear light, and writes color premultiplied in linear light
    Intent_RawFirst = 1u << 1,      // reads its first input as stored, and writes what that input holds
    Intent_Alpha = 1u << 2,         // reads alpha alone, and writes alpha alone
};
typedef uint32_t Intent;

// What a value of a filter run holds.
enum : uint8_t {
    Holds_Encoded,              // color premultiplied in sRGB's encoding, as every surface beside the run's
    Holds_Linear,               // color premultiplied in linear light
    Holds_Alpha,                // alpha alone, or no color, which no conversion changes
};
typedef uint8_t Holds;

// A halving of an input that a wide blur made, which other blurs of the same input share.
struct Reduction {
    uint32_t input;
    bool halveX;
    bool halveY;
    PrImageEdgeMode edge;
    PrIRect edges;
    Intent intent;
    PrIRect box;                // the pixels of the halved side that it holds
    uint32_t view;
};

// A view converted from another, for steps that read it in the other space.
struct Conversion {
    uint32_t input;
    bool toLinear;
    uint32_t view;
};

// A value of a filter run: a view of the plan plus one, zero for transparent, or with kStepValue, the index of one of
// the run's steps, which get their passes and surfaces once the graph is complete (emitSteps).
constexpr uint32_t kStepValue = 1u << 31;

bool isStepValue(uint32_t value) {
    return (value & kStepValue) != 0;
}

// A step of a filter run, whose inputs are values of the run, and what its result holds. A step that takes the alpha of
// a value alone names that value in `alphaOf`, so that a gather that reads it may read the value itself with
// PrDrawStepFlag_Alpha, and a step that reads only its alpha may read the value.
struct RunStep {
    PrDrawPlanStep step;
    Holds holds;
    uint32_t alphaOf;
};

// A filter graph being evaluated into steps over a layer's box.
struct FilterRun {
    PrIRect box;                // the pixels that every step's surface lies within
    PrIRect region;             // where the graph produces output
    PrAffine2 toPixels;         // the layer's space to the pixels
    float scaleX;               // pixels per unit of the layer's space along each axis
    float scaleY;
    PrRect graph;               // the graph's region, in the layer's space
    PrDrawSurfaceCause cause;
    uint32_t source;
    uint32_t sourceAlpha;       // made on first use
    uint32_t backdrop;
    RawArray<uint32_t> results;
    RawArray<PrIRect> regions;  // each result's region
    RawArray<Reduction> reductions;
    RawArray<Conversion> conversions;
    RawArray<RunStep> steps;
};

bool referenceFilters(const DrawStepsHost& w) {
    return (w.planner->reference & PrDrawPlanReferenceFlag_Filters) != 0;
}

Holds holdsOf(const FilterRun& run, uint32_t value) {
    if (value == 0)
        return Holds_Alpha;
    return isStepValue(value) ? run.steps.data[value & ~kStepValue].holds : Holds_Encoded;
}

PrDrawPlanStep stepOf(PrDrawStepOp op) {
    return PrDrawPlanStep{.op = op};
}

// Returns true if a step of the operation reads the color of its input `input`, rather than its alpha alone or its
// texels as they are stored.
bool readsColor(PrDrawStepOp op, uint32_t input) {
    switch (op) {
        case PrDrawStepOp_Shadow:
            return input == 0;
        case PrDrawStepOp_Displacement:
            return input == 1;
        case PrDrawStepOp_Mix:
            return input < 2;
        default:
            return input < 2;
    }
}

// Returns `input` converted to linear light, or to encoded color, over the run's box, once in each direction. The
// conversion is a step of its own, which computes in the pass of the step that reads it where it alone reads it.
uint32_t convertedOf(FilterRun& run, uint32_t input, bool toLinear) {
    for (const Conversion& k : run.conversions) {
        if (k.input == input && k.toLinear == toLinear)
            return k.view;
    }
    PrDrawPlanStep step = stepOf(PrDrawStepOp_Convert);
    step.values[0] = toLinear ? 1 : 0;
    step.box = run.box;
    step.inputs[0] = input;
    run.steps.push(RunStep{.step = step, .holds = toLinear ? Holds_Linear : Holds_Encoded});
    uint32_t view = kStepValue | (run.steps.count - 1);
    run.conversions.push(Conversion{input, toLinear, view});
    return view;
}

// Computes the step over `region` and returns its value. An empty region is transparent, which takes no step. The
// step's intent decides its conversions: an input whose color it reads in the other space than it computes in is read
// through a conversion (convertedOf).
uint32_t stepOver(FilterRun& run, PrIRect region, PrDrawPlanStep step, Intent intent, uint32_t a, uint32_t b = 0,
        uint32_t c = 0) {
    if (prIRectIsEmpty(region))
        return 0;
    bool linear = (intent & Intent_Linear) != 0;
    bool alpha = (intent & Intent_Alpha) != 0;
    bool raw = (intent & Intent_RawFirst) != 0;
    uint32_t in[3] = {a, b, c};
    for (uint32_t k = 0; k < 2 && !alpha; ++k) {
        if (in[k] == 0 || (k == 0 && raw) || !readsColor(step.op, k))
            continue;
        Holds held = holdsOf(run, in[k]);
        if (held != Holds_Alpha && (held == Holds_Linear) != linear)
            in[k] = convertedOf(run, in[k], linear);
    }
    Holds holds = linear ? Holds_Linear : Holds_Encoded;
    if (raw)
        holds = holdsOf(run, a) == Holds_Alpha ? Holds_Encoded : holdsOf(run, a);
    if (alpha)
        holds = Holds_Alpha;
    step.box = region;
    for (uint32_t k = 0; k < 3; ++k)
        step.inputs[k] = in[k];
    run.steps.push(RunStep{.step = step, .holds = holds});
    return kStepValue | (run.steps.count - 1);
}

// The intent of the steps of a shadow, a glow or a feather that carry alpha alone: Intent_Alpha, which surfaces of one
// channel hold where the executor has them, or none in reference mode, which keeps color surfaces.
Intent alphaIntent(const DrawStepsHost& w) {
    return referenceFilters(w) ? Intent(0) : Intent(Intent_Alpha);
}

// Returns a step of black with the alpha of `value`, or with one minus its alpha if `inverse`.
uint32_t alphaStep(DrawStepsHost& w, FilterRun& run, uint32_t value, bool inverse) {
    if (value == 0 && !inverse)
        return 0;
    PrAffine4 m{};
    m.m[3][3] = inverse ? -1.0f : 1.0f;
    m.m[3][4] = inverse ? 1.0f : 0.0f;
    PrDrawPlanStep step = stepOf(PrDrawStepOp_ColorMatrix);
    step.data = stepDataAdd(w, &m.m[0][0], 20);
    step.dataCount = 20;
    uint32_t made = stepOver(run, run.box, step, alphaIntent(w), value);
    if (!inverse && !referenceFilters(w))
        run.steps.data[made & ~kStepValue].alphaOf = value;
    return made;
}

// Returns what a step that reads only the alpha of `value` may read in its place: the value whose alpha it takes, if it
// is an alpha step.
uint32_t alphaRead(const FilterRun& run, uint32_t value) {
    if (!isStepValue(value) || run.steps.data[value & ~kStepValue].alphaOf == 0)
        return value;
    return run.steps.data[value & ~kStepValue].alphaOf;
}

// Returns the input of a gather step that reads `value`: the value whose alpha an alpha step takes, which the step
// reads with PrDrawStepFlag_Alpha, so that taking the alpha costs no pass of its own.
uint32_t gatherRead(const FilterRun& run, uint32_t value, PrDrawPlanStep& step) {
    uint32_t read = alphaRead(run, value);
    if (read != value)
        step.flags |= PrDrawStepFlag_Alpha;
    return read;
}

// Sets the step's data to the kernel of a blur of `sigma` pixels: its radius r, then the weights of the taps 0 to r
// pixels from the center. A plan holds one kernel for each sigma.
void blurKernel(DrawStepsHost& w, PrDrawPlanStep& step, float sigma) {
    if (!(sigma > 0))
        return;
    for (const DrawKernel& k : w.planner->kernels) {
        if (k.sigma == sigma) {
            step.data = k.data;
            step.dataCount = k.count;
            return;
        }
    }
    int32_t radius = kernelRadius(sigma);
    RawArray<float>& kernel = w.planner->kernel;
    kernel.clear();
    kernel.push(float(radius));
    double total = 0;
    for (int32_t k = 0; k <= radius; ++k) {
        double weight = prF64Exp(-double(k * k) / (2 * double(sigma) * double(sigma)));
        total += k == 0 ? weight : 2 * weight;
        kernel.push(float(weight));
    }
    for (int32_t k = 0; k <= radius; ++k)
        kernel.data[k + 1] = float(double(kernel.data[k + 1]) / total);
    step.data = stepDataAdd(w, kernel.data, kernel.count);
    step.dataCount = kernel.count;
    w.planner->kernels.push(DrawKernel{sigma, step.data, step.dataCount});
}

// Returns the halving of `in` along the axes that halve, over `box` of the halved side, reading `in` within `edges`,
// extended beyond them by the edge mode.
uint32_t reduceStep(FilterRun& run, PrIRect box, uint32_t in, bool halveX, bool halveY, PrImageEdgeMode edge,
        PrIRect edges, Intent intent) {
    for (const Reduction& r : run.reductions) {
        if (r.input == in && r.halveX == halveX && r.halveY == halveY && r.edge == edge && r.intent == intent &&
                prMemEquals(&r.edges, &edges, sizeof edges) && holds(r.box, box))
            return r.view;
    }
    PrDrawPlanStep step = stepOf(PrDrawStepOp_Reduce);
    step.values[0] = halveX ? 1 : 0;
    step.values[1] = halveY ? 1 : 0;
    rectValues(edges, step.values + 2);
    step.values[6] = float(edge);
    uint32_t read = gatherRead(run, in, step);
    uint32_t view = stepOver(run, box, step, intent, read);
    run.reductions.push(Reduction{in, halveX, halveY, edge, edges, intent, box, view});
    return view;
}

// Returns `in` over `box`, extended beyond `edges` by the edge mode: the Pad step that a step reading `in` past `edges`
// by an edge mode reads instead, within `box`, so that no other step extends its input.
uint32_t padStep(FilterRun& run, PrIRect box, uint32_t in, PrImageEdgeMode edge, PrIRect edges, Intent intent) {
    PrDrawPlanStep step = stepOf(PrDrawStepOp_Pad);
    rectValues(edges, step.values);
    step.values[4] = float(edge);
    uint32_t read = gatherRead(run, in, step);
    return stepOver(run, box, step, intent, read);
}

// Blurs `in` by a Gaussian with sigmas in pixels, reading beyond `edges` by the edge mode, into `region`. Along an axis
// whose sigma is wide, the blur halves the input until it is not, blurs at that resolution and expands the result back.
// Each level of a reduced blur holds exactly the pixels that the step after it reads. An edge mode other than None
// extends the input as the first step reads it: the first halving reads it by the edge mode, which carries the
// extension into every level, and a blur without halvings pads it (padStep) over what its first pass reads. With
// `scale`, a step that reads the result bilinearly may read it at half the resolution along an axis: the blur then
// leaves out its last expansion, and sets `scale` to the result's pixels per pixel of what it returns along each axis,
// 1 or 2. A blur of no sigma is its input.
uint32_t blurSteps(DrawStepsHost& w, FilterRun& run, PrIRect region, uint32_t in, float sigmaX, float sigmaY,
        PrImageEdgeMode edge, PrIRect edges, Intent intent, PrVec2* PR_NULLABLE scale = nullptr) {
    if (scale != nullptr)
        *scale = PrVec2{1, 1};
    sigmaX = prF32Max(sigmaX, 0);
    sigmaY = prF32Max(sigmaY, 0);
    if (!(sigmaX > 0) && !(sigmaY > 0))
        return in;
    bool full = referenceFilters(w);
    uint32_t alongX = full ? 0 : reductionsOf(sigmaX);
    uint32_t alongY = full ? 0 : reductionsOf(sigmaY);
    uint32_t levels = alongX > alongY ? alongX : alongY;
    float reducedX = reducedSigma(sigmaX, alongX);
    float reducedY = reducedSigma(sigmaY, alongY);
    PrDrawPlanStep x = stepOf(PrDrawStepOp_BlurX);
    blurKernel(w, x, reducedX);
    PrDrawPlanStep y = stepOf(PrDrawStepOp_BlurY);
    blurKernel(w, y, reducedY);
    if (levels == 0) {
        PrIRect fill = prIRectIntersect(region, run.box);
        PrIRect rows = run.box;
        if (edge != PrImageEdgeMode_None) {
            if (prIRectIsEmpty(fill))
                return 0;
            int32_t ry = kernelRadius(reducedY);
            rows = outsetAxes(fill, 0, ry);
            PrIRect padded = outsetAxes(fill, kernelRadius(reducedX), ry);
            in = padStep(run, padded, in, edge, edges, intent);
            edges = padded;
        }
        rectValues(edges, x.values);
        rectValues(edges, y.values);
        uint32_t read = gatherRead(run, in, x);
        uint32_t across = stepOver(run, rows, x, intent, read);
        return stepOver(run, fill, y, intent, across);
    }
    PrIRect fills[kMaxReductions + 1];
    PrIRect reads[kMaxReductions + 1];
    PrIRect boxes[kMaxReductions + 1];
    fills[0] = prIRectIntersect(region, run.box);
    boxes[0] = run.box;
    for (uint32_t i = 0; i < levels; ++i) {
        fills[i + 1] = expansionReads(fills[i], i < alongX, i < alongY);
        boxes[i + 1] = halved(boxes[i], i < alongX, i < alongY);
    }
    PrIRect blurred = outsetAxes(fills[levels], 0, kernelRadius(reducedY));
    reads[levels] = outsetAxes(blurred, kernelRadius(reducedX), 0);
    for (uint32_t i = levels; i-- > 1;)
        reads[i] = reductionReads(reads[i + 1], i < alongX, i < alongY);
    if (edge == PrImageEdgeMode_None) {
        for (uint32_t i = 1; i <= levels; ++i)
            reads[i] = prIRectIntersect(reads[i], outsetAxes(boxes[i], 2, 2));
    }
    // A blur whose region or input is empty is transparent.
    for (uint32_t i = 0; i <= levels; ++i) {
        if (prIRectIsEmpty(i == 0 ? fills[0] : reads[i]))
            return 0;
    }
    // The levels lie in the pixels of the halved sides. The first halving reads the input extended by the edge mode, so
    // that the extension reaches every level at the halved resolution, without a pad at the input's.
    for (uint32_t i = 0; i < levels; ++i) {
        in = reduceStep(run, reads[i + 1], in, i < alongX, i < alongY, i == 0 ? edge : PrImageEdgeMode_None,
            i == 0 ? edges : reads[i], intent);
    }
    rectValues(reads[levels], x.values);
    uint32_t across = stepOver(run, blurred, x, intent, in);
    rectValues(blurred, y.values);
    uint32_t made = stepOver(run, fills[levels], y, intent, across);
    uint32_t last = 0;
    if (scale != nullptr) {
        *scale = PrVec2{alongX != 0 ? 2.0f : 1.0f, alongY != 0 ? 2.0f : 1.0f};
        last = 1;
    }
    for (uint32_t i = levels; i-- > last;) {
        PrDrawPlanStep expand = stepOf(PrDrawStepOp_Expand);
        expand.values[0] = i < alongX ? 2 : 1;
        expand.values[1] = i < alongY ? 2 : 1;
        made = stepOver(run, fills[i], expand, intent, made);
    }
    return made;
}

// Takes each channel's largest or smallest value within radii in pixels, as two steps. Radii below a pixel take none.
// Executors dilate and erode at a cost independent of the radius, and the filter's reach, which its radii count in,
// bounds them: a layer whose filter reaches past kDrawFilterMaxReach draws at the resolution that brings it within.
uint32_t morphologySteps(DrawStepsHost& w, FilterRun& run, PrIRect region, uint32_t in, float radiusX, float radiusY,
        PrDrawMorphologyOp op, Intent intent) {
    float rx = prF32Min(prF32Floor(prF32Max(radiusX, 0)), float(kDrawFilterMaxReach));
    float ry = prF32Min(prF32Floor(prF32Max(radiusY, 0)), float(kDrawFilterMaxReach));
    if (rx == 0 && ry == 0 && !referenceFilters(w))
        return in;
    PrDrawPlanStep x = stepOf(PrDrawStepOp_MorphologyX);
    x.values[0] = rx;
    x.values[1] = float(op);
    uint32_t read = gatherRead(run, in, x);
    uint32_t across = stepOver(run, run.box, x, intent, read);
    PrDrawPlanStep y = stepOf(PrDrawStepOp_MorphologyY);
    y.values[0] = ry;
    y.values[1] = float(op);
    return stepOver(run, region, y, intent, across);
}

// Returns a straight color, its channels decoded into linear light if `linear`.
PrColor tintOf(PrColor16 color, bool linear) {
    PrColor c = prColorFromColor16(color);
    c.a = prF32Clamp(c.a, 0, 1);
    if (linear) {
        c.r = prColorTransferDecode(PrColorTransfer_Srgb, c.r);
        c.g = prColorTransferDecode(PrColorTransfer_Srgb, c.g);
        c.b = prColorTransferDecode(PrColorTransfer_Srgb, c.b);
    }
    return c;
}

PrVec2 pixelOffset(const FilterRun& run, PrVec2 offset) {
    const PrAffine2& t = run.toPixels;
    return PrVec2{t.a * offset.x + t.c * offset.y, t.b * offset.x + t.d * offset.y};
}

// Returns a step that composites `a` onto `b` by the operator.
uint32_t compositeStep(FilterRun& run, PrIRect region, PrDrawComposite op, Intent space, uint32_t a, uint32_t b) {
    PrDrawPlanStep step = stepOf(PrDrawStepOp_Composite);
    step.values[0] = float(op);
    return stepOver(run, region, step, space, a, b);
}

// Returns the shadow over `region`: `blurred`'s alpha, which holds a pixel for each `scale` of the result's, read at
// the pixel moved back by `offset`, tinted by `color`, beneath the source, atop it if `inside`, or without it if
// `alone`. The reference tints and composites an unmoved shadow in steps of their own.
uint32_t shadowStep(DrawStepsHost& w, FilterRun& run, PrIRect region, PrColor color, PrVec2 offset, PrVec2 scale,
        bool inside, bool alone, Intent space, uint32_t source, uint32_t blurred) {
    if (referenceFilters(w) && offset.x == 0 && offset.y == 0) {
        PrAffine4 m{};
        m.m[0][4] = color.r;
        m.m[1][4] = color.g;
        m.m[2][4] = color.b;
        m.m[3][3] = color.a;
        PrDrawPlanStep tint = stepOf(PrDrawStepOp_ColorMatrix);
        tint.data = stepDataAdd(w, &m.m[0][0], 20);
        tint.dataCount = 20;
        uint32_t shadow = stepOver(run, region, tint, space, blurred);
        if (inside)
            return compositeStep(run, region, alone ? PrDrawComposite_SourceIn : PrDrawComposite_SourceAtop, space,
                shadow, source);
        return alone ? shadow : compositeStep(run, region, PrDrawComposite_SourceOver, space, source, shadow);
    }
    PrDrawPlanStep step = stepOf(PrDrawStepOp_Shadow);
    step.values[0] = offset.x;
    step.values[1] = offset.y;
    step.values[2] = color.r;
    step.values[3] = color.g;
    step.values[4] = color.b;
    step.values[5] = color.a;
    step.values[6] = inside ? 1 : 0;
    step.values[7] = scale.x;
    step.values[8] = scale.y;
    step.values[9] = alone ? 1 : 0;
    // The shadow reads only the alpha of what it blurred, and the shadow alone outside reads nothing of the source.
    return stepOver(run, region, step, space, alone && !inside ? 0 : source, alphaRead(run, blurred));
}

uint32_t filterInput(DrawStepsHost& w, FilterRun& run, int32_t which) {
    switch (which) {
        case PrDrawFilterInput_Source:
            return run.source;
        case PrDrawFilterInput_SourceAlpha:
            if (run.sourceAlpha == 0 && run.source != 0)
                run.sourceAlpha = alphaStep(w, run, run.source, false);
            return run.sourceAlpha;
        case PrDrawFilterInput_Backdrop:
            return run.backdrop;
        default:
            return which >= 0 && uint32_t(which) < run.results.count ? run.results.data[which] : 0;
    }
}

// Returns the region of an input: the graph's for the layer's inputs, and the region of the node that made a result.
PrIRect inputRegion(const FilterRun& run, int32_t which) {
    return which >= 0 && uint32_t(which) < run.regions.count ? run.regions.data[which] : run.region;
}

// Draws `brush` times `color` over the region into a surface of the run, in the layer's space, and returns its view.
uint32_t drawnNode(DrawStepsHost& w, const FilterRun& run, PrIRect region, const PrDrawBrush& brush, PrRect area) {
    region = prIRectIntersect(region, run.box);
    if (prIRectIsEmpty(region))
        return 0;
    const uint32_t surface = surfaceAdd(w, region, PrDrawSurfaceFormat_ColorF16, run.cause);
    w.storage->surfaces.data[surface].flags |= PrDrawSurfaceFlag_Drawn;
    w.fillFn(w.context, surface, run.toPixels, brush, area);
    return viewAdd(w, surface) + 1;
}

// A Shadow node: the alpha of its input, or the alpha that the input leaves empty, grown or shrunk by its spread and
// blurred alone, then one step that reads it at the offset, tints it and composites it with the input. The shadow shows
// only within the region, which reads the blur moved back, and a pixel beyond for the interpolation.
uint32_t shadowNode(DrawStepsHost& w, FilterRun& run, const PrDrawFilterNode& node, PrIRect region, Intent space,
        uint32_t source) {
    const PrDrawFilterShadow& s = node.shadow;
    PrVec2 d = pixelOffset(run, s.offset);
    Intent alpha = alphaIntent(w);
    uint32_t shade = alphaStep(w, run, source, s.inside);
    if (s.spread != 0) {
        float spread = prF32Abs(s.spread);
        PrDrawMorphologyOp op = s.spread > 0 ? PrDrawMorphologyOp_Dilate : PrDrawMorphologyOp_Erode;
        shade = morphologySteps(w, run, run.box, shade, spread * run.scaleX, spread * run.scaleY, op, alpha);
    }
    PrRect from = prRectFromIRect(region);
    PrIRect read = prIRectOutset(prIRectRoundOut(PrRect{
        from.left - d.x, from.top - d.y, from.right - d.x, from.bottom - d.y,
    }), 1);
    // What an inner shadow leaves empty extends past the box, as the edge's duplicates do.
    PrImageEdgeMode edge = s.inside ? PrImageEdgeMode_Duplicate : PrImageEdgeMode_None;
    PrVec2 scale{};
    uint32_t blurred = blurSteps(w, run, read, shade, s.sigma.x * run.scaleX, s.sigma.y * run.scaleY, edge, run.box,
        alpha, &scale);
    PrColor color = tintOf(s.color, (space & Intent_Linear) != 0);
    return shadowStep(w, run, region, color, d, scale, s.inside, s.alone, space, source, blurred);
}

// A ProgressiveBlur node: the brush's alpha selects a sigma, and mixing between levels of blur that double in sigma
// reaches that sigma. The levels blur one pyramid: the widest first, whose halvings the narrower ones share.
uint32_t progressiveNode(DrawStepsHost& w, FilterRun& run, const PrDrawFilterNode& node, PrIRect region, Intent space,
        uint32_t source) {
    PrRect area = prRectIsEmpty(node.region) ? run.graph : node.region;
    uint32_t alpha = drawnNode(w, run, run.box, node.progressive.brush, area);
    uint32_t levels[kProgressiveLevels] = {source};
    for (uint32_t i = kProgressiveLevels; i-- > 1;) {
        float sigma = node.progressive.sigma / float(1u << (kProgressiveLevels - 1 - i));
        levels[i] = blurSteps(w, run, run.box, source, sigma * run.scaleX, sigma * run.scaleY, PrImageEdgeMode_None,
            run.box, space);
    }
    uint32_t made = source;
    float low = 0;
    for (uint32_t i = 1; i < kProgressiveLevels; ++i) {
        float high = 1 / float(1u << (kProgressiveLevels - 1 - i));
        PrDrawPlanStep step = stepOf(PrDrawStepOp_Mix);
        step.values[0] = low;
        step.values[1] = high;
        made = stepOver(run, i + 1 == kProgressiveLevels ? region : run.box, step, space, made, levels[i], alpha);
        low = high;
    }
    return made;
}

// Evaluates one node as steps, and returns the value of its result.
uint32_t filterNode(DrawStepsHost& w, FilterRun& run, const PrDrawFilterNode& node, PrIRect region) {
    bool linear = node.space == PrColorSpace_SrgbLinear;
    Intent space = linear ? Intent_Linear : 0;
    auto in = [&](uint32_t i) { return filterInput(w, run, node.inputs[i]); };
    float sx = run.scaleX;
    float sy = run.scaleY;
    switch (node.kind) {
        case PrDrawFilterKind_Offset: {
            PrVec2 d = pixelOffset(run, node.offset);
            PrDrawPlanStep step = stepOf(PrDrawStepOp_Offset);
            step.values[0] = d.x;
            step.values[1] = d.y;
            return stepOver(run, region, step, space, in(0));
        }
        case PrDrawFilterKind_Flood: {
            PrColor c = tintOf(node.flood, linear);
            PrDrawPlanStep step = stepOf(PrDrawStepOp_Flood);
            step.values[0] = c.r * c.a;
            step.values[1] = c.g * c.a;
            step.values[2] = c.b * c.a;
            step.values[3] = c.a;
            return stepOver(run, region, step, space, 0);
        }
        case PrDrawFilterKind_ColorMatrix: {
            PrDrawPlanStep step = stepOf(PrDrawStepOp_ColorMatrix);
            step.data = stepDataAdd(w, &node.matrix.m[0][0], 20);
            step.dataCount = 20;
            return stepOver(run, region, step, space, in(0));
        }
        case PrDrawFilterKind_ComponentTransfer: {
            RawArray<float>& data = w.planner->kernel;
            data.clear();
            for (const PrDrawTransfer& t : node.transfer) {
                bool tabled = t.kind == PrDrawTransferKind_Table || t.kind == PrDrawTransferKind_Discrete;
                uint32_t count = tabled ? t.valueCount : 0;
                float head[7] = {float(t.kind), t.slope, t.intercept, t.amplitude, t.exponent, t.offset, float(count)};
                data.append(head, 7);
                if (count != 0)
                    data.append(t.values, count);
            }
            PrDrawPlanStep step = stepOf(PrDrawStepOp_Transfer);
            step.data = stepDataAdd(w, data.data, data.count);
            step.dataCount = data.count;
            return stepOver(run, region, step, space, in(0));
        }
        case PrDrawFilterKind_Composite:
            return compositeStep(run, region, node.composite, space, in(0), in(1));
        case PrDrawFilterKind_Blend: {
            // Normal blending is compositing source-over, which costs a pixel less.
            if (node.blend == PrDrawBlendMode_Normal)
                return compositeStep(run, region, PrDrawComposite_SourceOver, space, in(0), in(1));
            PrDrawPlanStep step = stepOf(PrDrawStepOp_Blend);
            step.values[0] = float(node.blend);
            return stepOver(run, region, step, space, in(0), in(1));
        }
        case PrDrawFilterKind_Arithmetic: {
            PrDrawPlanStep step = stepOf(PrDrawStepOp_Arithmetic);
            prMemCopy(step.values, node.k, sizeof(node.k));
            return stepOver(run, region, step, space, in(0), in(1));
        }
        case PrDrawFilterKind_Merge: {
            // Composites each input over the result of the inputs before it, in the node's space throughout. A merge of
            // one input composites it over nothing, which limits it to the node's region.
            uint32_t count = node.merge.inputCount;
            if (count == 0)
                return 0;
            uint32_t made = count > 1 ? filterInput(w, run, node.merge.inputs[0]) : 0;
            for (uint32_t k = count > 1 ? 1 : 0; k < count; ++k) {
                bool last = k + 1 == count;
                made = compositeStep(run, last ? region : run.box, PrDrawComposite_SourceOver, space,
                    filterInput(w, run, node.merge.inputs[k]), made);
            }
            return made;
        }
        case PrDrawFilterKind_Blur:
            return blurSteps(w, run, region, in(0), node.blur.sigma.x * sx, node.blur.sigma.y * sy, node.blur.edge,
                inputRegion(run, node.inputs[0]), space);
        case PrDrawFilterKind_ProgressiveBlur:
            return progressiveNode(w, run, node, region, space, in(0));
        case PrDrawFilterKind_Morphology:
            return morphologySteps(w, run, region, in(0), node.morphology.radius.x * sx,
                node.morphology.radius.y * sy, node.morphology.op, space);
        case PrDrawFilterKind_Convolution: {
            const PrDrawFilterConvolution& k = node.convolution;
            PrDrawPlanStep step = stepOf(PrDrawStepOp_Convolution);
            float values[7] = {
                float(k.extent.x), float(k.extent.y), k.divisor, k.bias, float(k.target.x), float(k.target.y),
                k.preserveAlpha ? 1.0f : 0.0f,
            };
            prMemCopy(step.values, values, sizeof(values));
            step.dataCount = k.extent.x * k.extent.y;
            if (step.dataCount == 0 || prIRectIsEmpty(region))
                return 0;
            step.data = stepDataAdd(w, k.kernel, step.dataCount);
            // The kernel reads from target pixels before each pixel to the rest of its extent after it.
            uint32_t input = in(0);
            PrIRect edges = inputRegion(run, node.inputs[0]);
            if (k.edge != PrImageEdgeMode_None) {
                PrIRect padded{
                    region.left - int32_t(k.target.x), region.top - int32_t(k.target.y),
                    region.right + int32_t(k.extent.x) - 1 - int32_t(k.target.x),
                    region.bottom + int32_t(k.extent.y) - 1 - int32_t(k.target.y),
                };
                input = padStep(run, padded, input, k.edge, edges, space);
                edges = padded;
            }
            rectValues(edges, step.values + 7);
            return stepOver(run, region, step, space, input);
        }
        case PrDrawFilterKind_Turbulence: {
            PrAffine2 fromPixels{};
            if (!prAffine2Invert(run.toPixels, &fromPixels))
                return 0;
            // A stitched tile is the node's region in the layer's space, or the graph's.
            PrRect tile = prRectIsEmpty(node.region) ? run.graph : node.region;
            const PrDrawFilterTurbulence& t = node.turbulence;
            float data[16] = {
                fromPixels.a, fromPixels.b, fromPixels.c, fromPixels.d, fromPixels.e, fromPixels.f,
                t.baseFrequency.x, t.baseFrequency.y, float(t.octaves), float(t.kind), t.stitch ? 1.0f : 0.0f,
                tile.left, tile.top, tile.right, tile.bottom, t.seed,
            };
            PrDrawPlanStep step = stepOf(PrDrawStepOp_Turbulence);
            step.data = stepDataAdd(w, data, 16);
            step.dataCount = 16;
            return stepOver(run, region, step, space, 0);
        }
        case PrDrawFilterKind_Image: {
            PrDrawBrush brush = prDrawBrushImage(node.image.source, node.image.rect, node.image.sampling);
            return drawnNode(w, run, region, brush, node.image.rect);
        }
        case PrDrawFilterKind_Tile: {
            PrIRect tile = prIRectIntersect(prIRectRoundOut(prAffine2MapRect(run.toPixels, node.tile)), run.box);
            PrDrawPlanStep step = stepOf(PrDrawStepOp_Pad);
            rectValues(tile, step.values);
            step.values[4] = float(PrImageEdgeMode_Wrap);
            return stepOver(run, region, step, Intent_RawFirst, in(0));
        }
        case PrDrawFilterKind_Shadow:
            return shadowNode(w, run, node, region, space, in(0));
        case PrDrawFilterKind_Feather: {
            // The input's alpha shrunk by half the radius and blurred by a sigma of half the radius masks the input.
            uint32_t source = in(0);
            float half = node.feather / 2;
            Intent alpha = alphaIntent(w);
            uint32_t edge = alphaStep(w, run, source, false);
            uint32_t shrunk = morphologySteps(w, run, run.box, edge, half * sx, half * sy, PrDrawMorphologyOp_Erode, alpha);
            uint32_t soft = blurSteps(w, run, region, shrunk, half * sx, half * sy, PrImageEdgeMode_None, run.box, alpha);
            return compositeStep(run, region, PrDrawComposite_SourceIn, space, source, alphaRead(run, soft));
        }
        case PrDrawFilterKind_DisplacementMap: {
            // The map is read in the node's space, and the first input's pixels move unconverted.
            PrDrawPlanStep step = stepOf(PrDrawStepOp_Displacement);
            step.values[0] = node.displacement.scale * sx;
            step.values[1] = node.displacement.scale * sy;
            step.values[2] = float(node.displacement.x);
            step.values[3] = float(node.displacement.y);
            return stepOver(run, region, step, space | Intent_RawFirst, in(0), in(1));
        }
        case PrDrawFilterKind_Lighting: {
            const PrDrawFilterLighting& l = node.lighting;
            PrVec2 at = prAffine2MapPoint(run.toPixels, PrVec2{l.light.position.x, l.light.position.y});
            PrVec2 target = prAffine2MapPoint(run.toPixels, PrVec2{l.light.pointsAt.x, l.light.pointsAt.y});
            PrColor color = tintOf(l.color, linear);
            float data[20] = {
                float(l.kind), l.surfaceScale, l.constant, l.specularExponent, color.r, color.g, color.b,
                float(l.light.kind), l.light.azimuth, l.light.elevation,
                at.x, at.y, l.light.position.z, target.x, target.y, l.light.pointsAt.z,
                l.light.spotExponent, l.light.coneAngle > 0 ? prF32Cos(l.light.coneAngle) : -1, sx, sy,
            };
            PrDrawPlanStep step = stepOf(PrDrawStepOp_Lighting);
            step.data = stepDataAdd(w, data, 20);
            step.dataCount = 20;
            return stepOver(run, region, step, space, in(0));
        }
        default:
            return 0;
    }
}

// Returns true if a step of the operation reads other pixels than its own, and so heads its pass (PrDrawPlanPass): a
// gather, which resamples an input, or a step whose cost for each pixel is its own.
bool heads(PrDrawStepOp op) {
    switch (op) {
        case PrDrawStepOp_Flood:
        case PrDrawStepOp_ColorMatrix:
        case PrDrawStepOp_Transfer:
        case PrDrawStepOp_Composite:
        case PrDrawStepOp_Arithmetic:
        case PrDrawStepOp_Blend:
        case PrDrawStepOp_Mix:
        case PrDrawStepOp_Convert:
        case PrDrawStepOp_Limit:
            return false;
        default:
            return true;
    }
}

// Gives the run's steps their passes and surfaces, and returns `result` as a view of the plan plus one. Steps that the
// result does not depend on are left out. A step whose result one step alone reads, at that step's own pixels, computes
// in that step's pass rather than into a surface of its own, as long as the pass has at most one head (heads), first,
// stays a chain, in which each step reads at most the result of the step before it, computes at most
// kPrDrawPassMaxSteps steps and reads at most kPrDrawPassMaxViews views: a chain of steps costs one pass, where each
// pass costs far more than its pixels. A step that reads two results of its own takes one into its pass. The Filters
// reference keeps a pass for each step.
uint32_t emitSteps(DrawStepsHost& w, FilterRun& run, uint32_t result) {
    const uint32_t n = run.steps.count;
    RawArray<uint32_t> readers;
    readers.resizeZeroed(n);
    auto read = [&](uint32_t value, int32_t by) {
        if (isStepValue(value))
            readers.data[value & ~kStepValue] += uint32_t(by);
    };
    for (const RunStep& s : run.steps) {
        for (uint32_t input : s.step.inputs)
            read(input, 1);
    }
    read(result, 1);
    // The steps that nothing reads, from the last back, which free what they read.
    RawArray<bool> live;
    live.resize(n);
    for (uint32_t i = n; i-- > 0;) {
        live.data[i] = readers.data[i] != 0;
        if (!live.data[i]) {
            for (uint32_t input : run.steps.data[i].step.inputs)
                read(input, -1);
        }
    }
    // The step whose pass computes each step, and whether each pass has a head.
    RawArray<uint32_t> pass;
    RawArray<bool> headed;
    for (uint32_t i = 0; i < n; ++i) {
        pass.push(i);
        headed.push(heads(run.steps.data[i].step.op));
    }
    RawArray<uint32_t> views;
    for (uint32_t c = 0; c < n && !referenceFilters(w); ++c) {
        const PrDrawPlanStep& reader = run.steps.data[c].step;
        if (!live.data[c] || heads(reader.op))
            continue;
        bool chained = false;
        for (uint32_t k = 0; k < 3 && !chained; ++k) {
            uint32_t input = reader.inputs[k];
            if (!isStepValue(input))
                continue;
            uint32_t p = input & ~kStepValue;
            uint32_t into = pass.data[c];
            if (readers.data[p] != 1 || pass.data[p] == into || !prDrawStepReadsAtPixel(reader.op, k) ||
                    (headed.data[pass.data[p]] && headed.data[into]))
                continue;
            uint32_t from = pass.data[p];
            // The steps of both passes, and the views that they would read together.
            uint32_t size = 0;
            views.clear();
            for (uint32_t m = 0; m <= c; ++m) {
                if (!live.data[m] || (pass.data[m] != into && pass.data[m] != from))
                    continue;
                ++size;
                for (uint32_t value : run.steps.data[m].step.inputs) {
                    bool within = isStepValue(value) &&
                        (pass.data[value & ~kStepValue] == into || pass.data[value & ~kStepValue] == from);
                    if (value != 0 && !within && views.find(value) == kArrayMissing)
                        views.push(value);
                }
            }
            if (size > kPrDrawPassMaxSteps || views.count > kPrDrawPassMaxViews)
                continue;
            for (uint32_t m = 0; m < c; ++m) {
                if (pass.data[m] == from)
                    pass.data[m] = into;
            }
            headed.data[into] = headed.data[into] || headed.data[from];
            chained = true;
        }
    }
    // Each pass, in the order of its last step, which follows every step that its steps read. Its head computes first,
    // since it reads no step of the pass.
    RawArray<uint32_t> placed;
    placed.resizeZeroed(n);
    RawArray<uint32_t> members;
    RawArray<PrDrawPlanStep> steps;
    for (uint32_t r = 0; r < n; ++r) {
        if (pass.data[r] != r || !live.data[r])
            continue;
        members.clear();
        steps.clear();
        for (uint32_t m = 0; m <= r; ++m) {
            if (pass.data[m] == r && live.data[m] && heads(run.steps.data[m].step.op))
                members.push(m);
        }
        for (uint32_t m = 0; m <= r; ++m) {
            if (pass.data[m] == r && live.data[m] && !heads(run.steps.data[m].step.op))
                members.push(m);
        }
        for (uint32_t m : members) {
            PrDrawPlanStep s = run.steps.data[m].step;
            for (uint32_t& input : s.inputs) {
                if (!isStepValue(input))
                    continue;
                uint32_t at = members.find(input & ~kStepValue);
                input = at != kArrayMissing ? uint32_t(kPrDrawStepInputEarlier) + at : placed.data[input & ~kStepValue];
            }
            steps.push(s);
        }
        const RunStep& last = run.steps.data[r];
        bool single = last.holds == Holds_Alpha && (w.planner->capabilities.flags & PrDrawExecutorFlag_AlphaSurfaces) != 0;
        PrDrawSurfaceFormat format = single ? PrDrawSurfaceFormat_AlphaF16 : PrDrawSurfaceFormat_ColorF16;
        uint32_t surface = surfaceAdd(w, last.step.box, format, run.cause);
        stepsAdd(w, surface, steps.data, steps.count);
        placed.data[r] = viewAdd(w, surface) + 1;
    }
    if (isStepValue(result))
        result = placed.data[result & ~kStepValue];
    readers.reset();
    live.reset();
    pass.reset();
    headed.reset();
    views.reset();
    placed.reset();
    members.reset();
    steps.reset();
    return result;
}

// Returns the sigma of the widest blur that a node computes, in the layer's space, or zero.
float nodeSigma(const PrDrawFilterNode& n) {
    switch (n.kind) {
        case PrDrawFilterKind_Blur: return prF32Max(n.blur.sigma.x, n.blur.sigma.y);
        case PrDrawFilterKind_ProgressiveBlur: return n.progressive.sigma;
        case PrDrawFilterKind_Shadow: return prF32Max(n.shadow.sigma.x, n.shadow.sigma.y);
        case PrDrawFilterKind_Feather: return n.feather / 2;
        default: return 0;
    }
}

} // namespace

PrIRect drawFilterReads(const PrDrawFilter* filter, PrAffine2 toPixels) {
    // The outset mapped into the pixels, around the origin.
    PrRect o = filter->outset;
    const PrAffine2& t = toPixels;
    float lowX = 0;
    float lowY = 0;
    float highX = 0;
    float highY = 0;
    const PrVec2 corners[4] = {{o.left, o.top}, {o.right, o.top}, {o.left, o.bottom}, {o.right, o.bottom}};
    for (const PrVec2& c : corners) {
        float x = t.a * c.x + t.c * c.y;
        float y = t.b * c.x + t.d * c.y;
        lowX = prF32Min(lowX, x);
        lowY = prF32Min(lowY, y);
        highX = prF32Max(highX, x);
        highY = prF32Max(highY, y);
    }
    // A reduced blur reads past its reach by what its levels read (blurReads), along each path of the graph.
    float scale = prAffine2MaxScale(toPixels);
    uint32_t count = prDrawFilterNodeCount(filter);
    const PrDrawFilterNode* nodes = prDrawFilterNodes(filter);
    RawArray<float> beyond;
    beyond.resizeZeroed(count);
    float most = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const PrDrawFilterNode& n = nodes[i];
        float inputs = 0;
        auto take = [&](PrDrawFilterInput in) {
            if (in >= 0 && uint32_t(in) < i)
                inputs = prF32Max(inputs, beyond.data[in]);
        };
        take(n.inputs[0]);
        take(n.inputs[1]);
        for (uint32_t k = 0; n.kind == PrDrawFilterKind_Merge && k < n.merge.inputCount; ++k)
            take(n.merge.inputs[k]);
        float s = prF32Min(nodeSigma(n) * scale, float(1 << 24));
        float own = s > 0 ? prF32Max(float(blurReads(s)) - prF32Floor(prDrawBlurReach(s)), 0) : 0;
        beyond.data[i] = inputs + own;
        most = beyond.data[i];
    }
    beyond.reset();
    auto side = [&](float reach) {
        float total = reach + most;
        if (!(total >= 0))
            total = 0;
        return int32_t(prF32Ceil(prF32Min(total, float(1 << 28)))) + 1;
    };
    return PrIRect{side(-lowX), side(-lowY), side(highX), side(highY)};
}

int32_t drawFilterReach(const PrDrawFilter* filter, PrAffine2 toPixels) {
    PrIRect r = drawFilterReads(filter, toPixels);
    int32_t most = r.left > r.top ? r.left : r.top;
    most = r.right > most ? r.right : most;
    return r.bottom > most ? r.bottom : most;
}

PrIRect drawFilterOutsetBox(PrIRect box, const PrDrawFilter* filter, PrAffine2 toPixels) {
    PrIRect r = drawFilterReads(filter, toPixels);
    return PrIRect{box.left - r.left, box.top - r.top, box.right + r.right, box.bottom + r.bottom};
}

uint32_t drawFilterRun(DrawStepsHost& w, const DrawFilterInputs& inputs, DrawFilterFold* PR_NULLABLE fold) {
    const PrDrawFilter* filter = inputs.filter;
    if (fold != nullptr)
        *fold = DrawFilterFold{};
    uint32_t count = prDrawFilterNodeCount(filter);
    if (count == 0)
        return inputs.source;
    FilterRun run{};
    run.cause = inputs.cause;
    run.box = inputs.box;
    run.toPixels = inputs.toPixels;
    const PrAffine2& t = inputs.toPixels;
    run.scaleX = prF32Sqrt(t.a * t.a + t.b * t.b);
    run.scaleY = prF32Sqrt(t.c * t.c + t.d * t.d);
    run.source = inputs.source;
    run.backdrop = inputs.backdrop;
    PrRect region = prDrawFilterRegion(filter);
    run.region = prRectIsEmpty(region) ? inputs.box : prIRectIntersect(inputs.box, prIRectRoundOut(prAffine2MapRect(t, region)));
    run.graph = region;
    PrAffine2 fromPixels{};
    if (prRectIsEmpty(region) && prAffine2Invert(t, &fromPixels))
        run.graph = prAffine2MapRect(fromPixels, prRectFromIRect(inputs.box));
    const PrDrawFilterNode* nodes = prDrawFilterNodes(filter);
    const PrDrawFilterNode& final = nodes[count - 1];
    bool folds = fold != nullptr && !referenceFilters(w) && final.space == PrColorSpace_Srgb &&
        final.kind == PrDrawFilterKind_ColorMatrix;
    for (uint32_t i = 0; i < count; ++i) {
        PrIRect nodeRegion = run.region;
        if (!prRectIsEmpty(nodes[i].region))
            nodeRegion = prIRectIntersect(run.region, prIRectRoundOut(prAffine2MapRect(t, nodes[i].region)));
        bool last = i + 1 == count;
        if (last && folds) {
            *fold = DrawFilterFold{
                .folded = true,
                .matrix = final.matrix,
                .region = prIRectIntersect(nodeRegion, inputs.shown),
            };
            run.results.push(filterInput(w, run, final.inputs[0]));
            break;
        }
        run.results.push(filterNode(w, run, nodes[i], last ? prIRectIntersect(nodeRegion, inputs.shown) : nodeRegion));
        run.regions.push(nodeRegion);
    }
    uint32_t result = run.results.last();
    // The result is encoded color. A result in linear light is converted back, which computes in the pass of the step
    // that made it where nothing else reads it.
    if (holdsOf(run, result) == Holds_Linear)
        result = convertedOf(run, result, false);
    result = emitSteps(w, run, result);
    run.results.reset();
    run.regions.reset();
    run.reductions.reset();
    run.conversions.reset();
    run.steps.reset();
    return result;
}

} // namespace pr_impl
