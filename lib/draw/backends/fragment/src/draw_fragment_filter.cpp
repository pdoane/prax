// Filters in the fragment builder: a group's filter graph, evaluated as steps that each draw into a precise layer over
// the group's box. A wide blur halves its input to lower resolutions and expands its result back.

#include "draw/backends/fragment/src/draw_fragment_filter.h"

#include "pr/alloc.h"
#include "pr/color_space.h"
#include "pr/draw_commands.h"
#include "pr/draw_filter.h"
#include "pr/draw_lower.h"
#include "pr/float.h"
#include "pr/mem.h"
#include "pr/raw_array.h"

namespace pr_impl {

namespace {

// The number of blurred levels, including the unblurred input, that a progressive blur mixes between.
constexpr uint32_t kProgressiveLevels = 5;

// ---------------------------------------------------------------------------------------------------------------------
// Filters

// The layer that a filter run made for a wide blur by halving `input` along each axis that `halveX` and `halveY` name,
// reading past `edges` by `edge` with the step flags `flags`. Other blurs of the same input in the run share it.
struct Reduction {
    uint32_t input;
    bool halveX;
    bool halveY;
    PrImageEdgeMode edge;
    PrIRect edges;
    uint32_t flags;
    PrIRect box;                // the pixels of the halved side that the layer holds
    uint32_t texture;
};

// A layer that a filter run converted from another, for the steps that read it many times (stepOver).
struct Conversion {
    uint32_t input;
    bool toLinear;              // to color premultiplied in linear light, or else to encoded color
    uint32_t texture;
};

// A filter graph being evaluated into layers over a group's box.
struct FilterRun {
    PrIRect box;                // the area that every step's layer covers
    PrIRect region;             // the area where the graph produces output
    PrDrawTransform transform;  // the group's space to target pixels
    float scaleX;               // target pixels per unit of the group's space along each axis
    float scaleY;
    uint32_t source;            // the layers of the inputs
    uint32_t sourceAlpha;       // created on first use
    uint32_t backdrop;          // zero if there is none
    uint32_t empty;             // a transparent layer, created on first use
    RawArray<uint32_t> results;
    RawArray<PrIRect> regions;  // the region of each result
    PrRect graph;               // the area where the graph produces output, in the group's space
    PrDrawLayerCause cause;     // what made the step's layers: the group's filter or its backdrop
    RawArray<Reduction> reductions;
    uint32_t nodes;             // the graph's nodes

    // The layers of the run that hold color premultiplied in linear light (stepOver), and for each, the step that wrote
    // it, as its index plus one, or zero; the layers that a step has read; and the layers converted from others for
    // steps that read an input many times, by their inputs.
    RawArray<uint32_t> linear;
    RawArray<uint32_t> producers;
    RawArray<uint32_t> read;
    RawArray<Conversion> conversions;
};

// What a step computes in, which its builder passes as the step's flags, and which stepOver turns into the conversions
// of its inputs and its result (FragmentFilterFlags).
enum : uint32_t {
    StepIntent_Linear = 1u << 0,        // computes in linear light, and writes color premultiplied in linear light
    StepIntent_RawFirst = 1u << 1,      // reads its first input as stored, and writes what that input holds
    StepIntent_Alpha = 1u << 2,         // reads its first input's alpha, and writes alpha (FragmentFilterFlag_Alpha)
};
typedef uint32_t StepIntent;

FragmentFilter stepOf(FragmentFilterOp op, uint32_t flags = 0) {
    FragmentFilter step{};
    step.op = op;
    step.flags = flags;
    return step;
}

// What a layer of a filter run holds.
enum : uint8_t {
    RunHolds_Encoded,           // color premultiplied in sRGB's encoding, as every layer of the frame
    RunHolds_Linear,            // color premultiplied in linear light
    RunHolds_Alpha,             // alpha alone, or no color, which no conversion changes
};
typedef uint8_t RunHolds;

RunHolds holdsOf(const FragmentWalk& w, const FilterRun& run, uint32_t texture) {
    // The source's alpha and the empty layer hold no color, which reads alike in either form.
    if (texture != 0 && (texture == run.sourceAlpha || texture == run.empty))
        return RunHolds_Alpha;
    for (uint32_t t : run.linear.span()) {
        if (t == texture)
            return RunHolds_Linear;
    }
    uint32_t at = fragmentLayerIndex(w, texture);
    return at != kHashMissing && w.b->layers.data[at].single ? RunHolds_Alpha : RunHolds_Encoded;
}

// Returns true if a step of the operation reads its first input at many places for each pixel, so that a conversion of
// the input pays as a step of its own. An offset reads at most four, which convert as it reads them.
bool readsMany(uint32_t op) {
    switch (op) {
        case FragmentFilterOp_BlurX:
        case FragmentFilterOp_BlurY:
        case FragmentFilterOp_Reduce:
        case FragmentFilterOp_Expand:
        case FragmentFilterOp_MorphologyX:
        case FragmentFilterOp_MorphologyY:
        case FragmentFilterOp_Convolution:
            return true;
        default:
            return false;
    }
}

uint32_t stepOver(FragmentWalk& w, FilterRun& run, PrIRect box, PrIRect region, FragmentFilter step, uint32_t a,
    uint32_t b = 0, uint32_t c = 0);

// Returns the layer of the run converted from `input` to color premultiplied in linear light, or to encoded color, over
// the run's box. The run converts a layer once in each direction.
uint32_t convertedOf(FragmentWalk& w, FilterRun& run, uint32_t input, bool toLinear) {
    for (const Conversion& k : run.conversions.span()) {
        if (k.input == input && k.toLinear == toLinear)
            return k.texture;
    }
    uint32_t texture =
        stepOver(w, run, run.box, run.box, stepOf(FragmentFilterOp_Convert, toLinear ? StepIntent_Linear : 0), input);
    run.conversions.push(Conversion{input, toLinear, texture});
    return texture;
}

// Draws the step over `region` within `box` into a new precise layer, and returns the layer's texture. The step leaves
// the rest of the box transparent, so the layer covers only the region: a layer reads as transparent outside itself.
//
// The step's flags are its intent (StepIntent_Linear), which become its conversions: an input that holds the other kind
// of color than the step computes in converts as the step reads it, or, for a step that reads it at many places, in a
// step of its own before it. The step writes what it computes in, and the run converts its result to encoded color at
// its end (fragmentRunFilter). So a graph in linear light converts each input once and its result once, and its steps
// read their inputs as stored, in pairs through the sampler where they blur.
uint32_t stepOver(FragmentWalk& w, FilterRun& run, PrIRect box, PrIRect region, FragmentFilter step, uint32_t a,
        uint32_t b, uint32_t c) {
    uint32_t intent = step.flags;
    step.flags = 0;
    bool linear = (intent & StepIntent_Linear) != 0;
    bool alpha = (intent & StepIntent_Alpha) != 0;
    bool raw = alpha || (intent & StepIntent_RawFirst) != 0;
    uint32_t in[2] = {a, b};
    for (uint32_t k = 0; k < 2; ++k) {
        if (in[k] == 0 || (k == 0 && raw))
            continue;
        RunHolds holds = holdsOf(w, run, in[k]);
        if (holds == RunHolds_Alpha || (holds == RunHolds_Linear) == linear)
            continue;
        if (readsMany(step.op)) {
            in[k] = convertedOf(w, run, in[k], linear);
        } else if (linear) {
            step.flags |= k == 0 ? FragmentFilterFlag_DecodeFirst : FragmentFilterFlag_DecodeSecond;
        } else {
            step.flags |= k == 0 ? FragmentFilterFlag_EncodeFirst : FragmentFilterFlag_EncodeSecond;
        }
    }
    if (linear)
        step.flags |= FragmentFilterFlag_LinearSpace;
    if (alpha)
        step.flags |= FragmentFilterFlag_Alpha;
    RunHolds writes = linear ? RunHolds_Linear : RunHolds_Encoded;
    if (raw && a != 0)
        writes = holdsOf(w, run, a);
    if (alpha)
        writes = RunHolds_Alpha;
    region = prIRectIntersect(region, box);
    uint32_t texture = fragmentEnterLayer(w, prIRectIsEmpty(region) ? box : region, run.cause, false, true);
    if (!prIRectIsEmpty(region)) {
        const uint32_t reads[3] = {in[0], in[1], c};
        for (uint32_t r : reads) {
            if (r != 0)
                run.read.push(r);
        }
        step.inputs[0] = fragmentTableOf(w, in[0]);
        step.inputs[1] = fragmentTableOf(w, in[1]);
        step.inputs[2] = fragmentTableOf(w, c);
        fragmentOpenPass(w).filter = w.b->filters.count + 1;
        w.b->filters.push(step);
        FragmentInstance i = fragmentBoxInstance(region, FragmentCoverage_Solid);
        i.color = PrColor{1, 1, 1, 1};
        fragmentAddInstance(w, i);
        if (writes == RunHolds_Linear && !w.single) {
            run.linear.push(texture);
            run.producers.push(w.b->filters.count);
        }
    }
    fragmentLeaveLayer(w);
    return texture;
}

// Appends values to the frame's filter data and records their position in the step.
void addData(FragmentWalk& w, FragmentFilter& step, const float* values, uint32_t count) {
    step.data = w.b->filterData.count;
    step.dataCount = count;
    w.b->filterData.append(values, count);
}

// How far a blur's kernel reaches, in sigmas, within the reach that bounds every blur (prDrawBlurReach). The Gaussian's
// tail past it holds 0.05% of the weight, which the kernel gives to the taps within it. A step edge blurred by the cut
// kernel lies within 0.03% of the range of the edge blurred by the whole Gaussian, which a blur in linear light keeps
// within a fraction of an 8-bit level once encoded. A cut at three sigmas leaves a tail that encoding magnifies to most
// of a level.
constexpr float kBlurSupport = 3.5f;

// Returns the radius in pixels of the kernel of a blur of `sigma`: the taps that it reads on each side of a pixel along
// an axis. It lies within the blur's reach (prDrawBlurReach), which bounds what the blur can move.
int32_t kernelRadius(float sigma) {
    return sigma > 0 ? int32_t(prF32Ceil(sigma * kBlurSupport)) : 0;
}

// Sets the step's data to the kernel of a blur of `sigma` pixels (FragmentFilterOp_BlurX), which the frame holds once
// for each sigma that its blurs take.
void blurKernel(FragmentWalk& w, FragmentFilter& step, float sigma) {
    if (!(sigma > 0))
        return;
    for (const FragmentBlurKernel& k : w.kernels.span()) {
        if (k.sigma == sigma) {
            step.data = k.data;
            step.dataCount = k.count;
            return;
        }
    }
    int32_t radius = kernelRadius(sigma);
    RawArray<float>& data = w.b->filterData;
    uint32_t first = data.count;
    data.push(float(radius));
    uint32_t weights = data.count;
    double total = 0;
    for (int32_t k = 0; k <= radius; ++k) {
        double weight = prF64Exp(-double(k * k) / (2 * double(sigma) * double(sigma)));
        total += k == 0 ? weight : 2 * weight;
        data.push(float(weight));
    }
    for (int32_t k = 0; k <= radius; ++k)
        data.data[weights + uint32_t(k)] = float(double(data.data[weights + uint32_t(k)]) / total);
    // Each pair of taps, 2k + 1 and 2k + 2, as their summed weight and the point between them that weighs them so.
    for (int32_t k = 1; k <= radius; k += 2) {
        float a = data.data[weights + uint32_t(k)];
        float b = k + 1 <= radius ? data.data[weights + uint32_t(k + 1)] : 0;
        data.push(a + b);
        data.push(float(k) + (a + b > 0 ? b / (a + b) : 0));
    }
    step.data = first;
    step.dataCount = data.count - first;
    w.kernels.push(FragmentBlurKernel{sigma, step.data, step.dataCount});
}

// Returns the intent of a step that computes in the node's space (StepIntent_Linear).
uint32_t spaceFlags(const PrDrawFilterNode& node) {
    return node.space == PrColorSpace_SrgbLinear ? uint32_t(StepIntent_Linear) : 0;
}

// Writes the rectangle beyond which an area step reads by its edge mode: the region of its input.
void edgeRect(PrIRect edges, float* out) {
    out[0] = float(edges.left);
    out[1] = float(edges.top);
    out[2] = float(edges.right);
    out[3] = float(edges.bottom);
}

// Returns the region of an input: the graph's for the group's inputs, and the region of the node that made a result.
PrIRect inputRegion(const FilterRun& run, int32_t which) {
    return which >= 0 && uint32_t(which) < run.regions.count ? run.regions.data[which] : run.region;
}

// The least sigma, in the pixels of a halved input, that a blur halves its input down to. A blur of a sigma at least
// twice as wide halves its input along that axis (FragmentFilterOp_Reduce), blurs at the lower resolution and expands
// the result back (FragmentFilterOp_Expand), one halving at a time, so that its cost stays near that of this sigma
// however wide the blur is. A blurred input holds no detail finer than its sigma, so the halved pixels resolve what the
// blur keeps, and a sigma of two of them keeps an edge that moves by a pixel from moving by a halved pixel.
//
// Halving costs passes and layers of its own. In a steady stream of frames, a pass that follows the pass it reads costs
// the device about twenty microseconds more than its pixels do, while a step of a blur at full resolution costs the
// latency of its kernel's reads at every pixel, whose count grows with the sigma: a pass over few pixels cannot fill
// the device, so the next pass waits for its slowest pixels. Shared layers (FragmentAtlas) take the halvings of many
// small groups in the same passes. So from a sigma of twice this, halving costs less, over a whole target as over
// twenty groups of 64 by 64 pixels, and a lone group of 64 by 64 pixels at a sigma of 8 costs about as much either way.
// Only in layers of their own do twenty such groups at a sigma of 8 or less blur faster at full resolution.
constexpr float kReducedSigma = 2;

// The most halvings of an input along an axis, which bounds the frame's layers for any sigma.
constexpr uint32_t kMaxReductions = 12;

// Returns the number of times that a blur of `sigma` pixels halves its input along an axis.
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

// Returns how many pixels a blur of `sigma` pixels (blurSteps) reads on each side of a pixel along an axis. Each
// halving reads a pixel past the pixels that it fills, and each expansion one more of the halved side, so a reduced
// blur reads past its kernel by a few pixels of each level, which can lie beyond the blur's reach (prDrawBlurReach).
int32_t blurReads(float sigma) {
    uint32_t n = reductionsOf(sigma);
    int32_t radius = kernelRadius(reducedSigma(sigma, n));
    return n == 0 ? radius : int32_t(1u << n) * (radius + 3) - 3;
}

// Returns the box outset by `x` pixels along x and `y` along y.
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

// Returns the pixels of the halved side that an expansion (FragmentFilterOp_Expand) reads to fill the box: the two
// nearest centers of each of its pixels, along each axis that doubles.
PrIRect expansionReads(PrIRect box, bool x, bool y) {
    auto first = [](int32_t v) { return int32_t(prF32Floor((float(v) + 0.5f) * 0.5f - 0.5f)); };
    auto end = [](int32_t v) { return int32_t(prF32Floor((float(v) - 0.5f) * 0.5f - 0.5f)) + 2; };
    return PrIRect{
        x ? first(box.left) : box.left, y ? first(box.top) : box.top, x ? end(box.right) : box.right,
        y ? end(box.bottom) : box.bottom,
    };
}

// Returns the pixels of the input that a halving (FragmentFilterOp_Reduce) reads to fill the box: 2p - 1 to 2p + 2 for
// each pixel p, along each axis that halves.
PrIRect reductionReads(PrIRect box, bool x, bool y) {
    return PrIRect{
        x ? box.left * 2 - 1 : box.left, y ? box.top * 2 - 1 : box.top, x ? box.right * 2 + 1 : box.right,
        y ? box.bottom * 2 + 1 : box.bottom,
    };
}

// Returns true if `outer` holds every pixel of `inner`.
bool holds(PrIRect outer, PrIRect inner) {
    return inner.left >= outer.left && inner.top >= outer.top && inner.right <= outer.right &&
        inner.bottom <= outer.bottom;
}

// Returns the layer of `in` halved along each axis that `halveX` and `halveY` name, over `box`, in the pixels of the
// halved side, reading past `edges` by `edge`. The run makes a halving once and shares it with the blurs that need it
// over a box that it holds.
uint32_t reduceStep(FragmentWalk& w, FilterRun& run, PrIRect box, uint32_t in, bool halveX, bool halveY,
        PrImageEdgeMode edge, PrIRect edges, uint32_t flags) {
    for (const Reduction& r : run.reductions.span()) {
        if (r.input == in && r.halveX == halveX && r.halveY == halveY && r.edge == edge && r.flags == flags &&
                prMemEquals(&r.edges, &edges, sizeof edges) && holds(r.box, box))
            return r.texture;
    }
    FragmentFilter step = stepOf(FragmentFilterOp_Reduce, flags);
    step.values[0] = halveX ? 1 : 0;
    step.values[1] = halveY ? 1 : 0;
    step.values[2] = float(edge);
    edgeRect(edges, step.values + 3);
    uint32_t texture = stepOver(w, run, box, box, step, in);
    run.reductions.push(Reduction{in, halveX, halveY, edge, edges, flags, box, texture});
    return texture;
}

// Blurs the layer by a Gaussian with sigmas in target pixels, reading beyond `edges` by the edge mode, into `region`.
// `first` holds the flags for the first step's reading, and `last` the flags for the last step's writing. Along an axis
// whose sigma is wide (kReducedSigma), the blur halves the input until it is not, blurs at that resolution and expands
// the result back.
//
// Each level of a reduced blur holds exactly the pixels that the step after it reads. The first halving reads past
// `edges` by the edge mode, at the input's resolution, and so carries the input's extension past its edges into every
// level, where the steps read nothing past the layers.
uint32_t blurSteps(FragmentWalk& w, FilterRun& run, PrIRect region, uint32_t in, float sigmaX, float sigmaY,
        PrImageEdgeMode edge, PrIRect edges, uint32_t first, uint32_t last) {
    sigmaX = prF32Max(sigmaX, 0);
    sigmaY = prF32Max(sigmaY, 0);
    uint32_t alongX = reductionsOf(sigmaX);
    uint32_t alongY = reductionsOf(sigmaY);
    uint32_t levels = alongX > alongY ? alongX : alongY;
    float reducedX = reducedSigma(sigmaX, alongX);
    float reducedY = reducedSigma(sigmaY, alongY);
    // Every step of a blur in linear light computes in linear light.
    uint32_t intent = (first | last) & StepIntent_Linear;
    FragmentFilter x = stepOf(FragmentFilterOp_BlurX, intent);
    x.values[0] = reducedX;
    blurKernel(w, x, reducedX);
    x.values[1] = float(edge);
    FragmentFilter y = stepOf(FragmentFilterOp_BlurY, intent);
    y.values[0] = reducedY;
    blurKernel(w, y, reducedY);
    y.values[1] = float(edge);
    if (levels == 0) {
        edgeRect(edges, x.values + 2);
        edgeRect(edges, y.values + 2);
        uint32_t across = stepOver(w, run, run.box, run.box, x, in);
        return stepOver(w, run, run.box, region, y, across);
    }
    // The pixels that each level fills: from the region down for the expansions, and from what the blur reads back up
    // for the halvings. Without an edge mode, nothing lies past the input's box, nor past its halvings.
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
    bool empty = prIRectIsEmpty(fills[0]);
    for (uint32_t i = 1; i <= levels; ++i)
        empty = empty || prIRectIsEmpty(reads[i]);
    if (empty)
        return stepOver(w, run, run.box, PrIRect{}, stepOf(FragmentFilterOp_Flood), 0);
    for (uint32_t i = 0; i < levels; ++i) {
        PrIRect from = i == 0 ? edges : reads[i];
        PrImageEdgeMode mode = i == 0 ? edge : PrImageEdgeMode_None;
        in = reduceStep(w, run, reads[i + 1], in, i < alongX, i < alongY, mode, from, intent);
    }
    x.values[1] = float(PrImageEdgeMode_None);
    edgeRect(reads[levels], x.values + 2);
    uint32_t across = stepOver(w, run, blurred, blurred, x, in);
    y.values[1] = float(PrImageEdgeMode_None);
    edgeRect(blurred, y.values + 2);
    uint32_t made = stepOver(w, run, fills[levels], fills[levels], y, across);
    for (uint32_t i = levels; i-- > 0;) {
        FragmentFilter expand = stepOf(FragmentFilterOp_Expand, intent);
        expand.values[0] = i < alongX ? 2 : 1;
        expand.values[1] = i < alongY ? 2 : 1;
        made = stepOver(w, run, fills[i], fills[i], expand, made);
    }
    return made;
}

// Takes each channel's largest or smallest value within radii in target pixels, as two steps.
uint32_t morphologySteps(FragmentWalk& w, FilterRun& run, PrIRect region, uint32_t in, float radiusX, float radiusY,
        PrDrawMorphologyOp op) {
    FragmentFilter x = stepOf(FragmentFilterOp_MorphologyX);
    x.values[0] = prF32Min(prF32Floor(prF32Max(radiusX, 0)), 256);
    x.values[1] = float(op);
    uint32_t across = stepOver(w, run, run.box, run.box, x, in);
    FragmentFilter y = stepOf(FragmentFilterOp_MorphologyY);
    y.values[0] = prF32Min(prF32Floor(prF32Max(radiusY, 0)), 256);
    y.values[1] = float(op);
    return stepOver(w, run, run.box, region, y, across);
}

// Writes the step's color values, which are a straight color's channels, in the range that the frame holds.
void colorValues(const FragmentWalk& w, PrColor c, float* out) {
    out[0] = w.extended ? c.r : prF32Clamp(c.r, 0, 1);
    out[1] = w.extended ? c.g : prF32Clamp(c.g, 0, 1);
    out[2] = w.extended ? c.b : prF32Clamp(c.b, 0, 1);
    out[3] = prF32Clamp(c.a, 0, 1);
}

// Returns a channel of a color, which is encoded, in the node's space.
float lightValue(const PrDrawFilterNode& node, PrFloat16 channel) {
    float c = prFloat16ToFloat(channel);
    return node.space == PrColorSpace_SrgbLinear ? prColorTransferDecode(PrColorTransfer_Srgb, c) : c;
}

// Returns an offset in the group's space, converted to target pixels.
PrVec2 deviceOffset(const FilterRun& run, PrVec2 offset) {
    const PrAffine2& t = run.transform.affine;
    return PrVec2{t.a * offset.x + t.c * offset.y, t.b * offset.x + t.d * offset.y};
}

uint32_t filterInput(FragmentWalk& w, FilterRun& run, int32_t which) {
    switch (which) {
        case PrDrawFilterInput_Source:
            return run.source;
        case PrDrawFilterInput_SourceAlpha:
            if (run.sourceAlpha == 0)
                run.sourceAlpha = stepOver(w, run, run.box, run.box, stepOf(FragmentFilterOp_Alpha), run.source);
            return run.sourceAlpha;
        case PrDrawFilterInput_Backdrop:
            if (run.backdrop != 0)
                return run.backdrop;
            [[fallthrough]];
        default:
            if (which >= 0 && uint32_t(which) < run.results.count)
                return run.results.data[which];
            if (run.empty == 0)
                run.empty = stepOver(w, run, run.box, PrIRect{0, 0, 0, 0}, stepOf(FragmentFilterOp_Flood), 0);
            return run.empty;
    }
}

// Draws an image node's source into a layer over its rect, within the region.
uint32_t imageNode(FragmentWalk& w, const FilterRun& run, const PrDrawFilterNode& node, PrIRect region) {
    uint32_t texture = fragmentEnterLayer(w, run.box, run.cause, false, true);
    w.transforms.push(run.transform);
    PrDrawCommand clip{};
    clip.kind = PrDrawCommandKind_PushClipTargetRect;
    clip.rect = PrRect{float(region.left), float(region.top), float(region.right), float(region.bottom)};
    fragmentPushClip(w, clip);
    PrDrawBrush brush = prDrawBrushImage(node.image.source, node.image.rect, node.image.sampling);
    PrDrawCommand image{};
    image.kind = PrDrawCommandKind_Rect;
    image.antialias = true;
    image.color = PrColor{1, 1, 1, 1};
    image.brush = &brush;
    image.rect = node.image.rect;
    fragmentDrawShape(w, image);
    fragmentPopClip(w);
    w.transforms.pop();
    fragmentLeaveLayer(w);
    return texture;
}

// Evaluates one node into a layer, as steps.
uint32_t filterNode(FragmentWalk& w, FilterRun& run, const PrDrawFilterNode& node, PrIRect region) {
    uint32_t flags = spaceFlags(node);
    bool linear = node.space == PrColorSpace_SrgbLinear;
    uint32_t firstIn = linear ? uint32_t(StepIntent_Linear) : 0;
    uint32_t lastOut = firstIn;
    auto in = [&](uint32_t i) { return filterInput(w, run, node.inputs[i]); };
    float sx = run.scaleX;
    float sy = run.scaleY;
    switch (node.kind) {
        case PrDrawFilterKind_Offset: {
            PrVec2 d = deviceOffset(run, node.offset);
            // A move by whole pixels of a layer is the layer read from another place, which the nodes after it read
            // without a step, if the node's region holds all of the moved layer, so that nothing of it is cut. The
            // group composites the last node's result as a layer at its own place, so that node takes the step.
            uint32_t input = in(0);
            uint32_t at = fragmentLayerIndex(w, input);
            bool whole = d.x == prF32Floor(d.x) && d.y == prF32Floor(d.y) && prF32Abs(d.x) < 1e6f && prF32Abs(d.y) < 1e6f;
            if (whole && at != kHashMissing && uint32_t(run.results.count + 1) < run.nodes) {
                const FragmentLayer& l = w.b->layers.data[at];
                PrIVec2 shift{int32_t(d.x), int32_t(d.y)};
                PrIRect moved = prIRectAt(PrIVec2{l.origin.x + shift.x, l.origin.y + shift.y}, l.extent);
                if (prIRectIsEmpty(moved) || holds(region, moved)) {
                    uint32_t texture = ++w.f->nextTexture;
                    w.stacked.push(FragmentStacked{texture, input, 0, PrColor16{}, shift});
                    if (holdsOf(w, run, input) == RunHolds_Linear) {
                        run.linear.push(texture);
                        run.producers.push(0);
                    }
                    return texture;
                }
            }
            FragmentFilter step = stepOf(FragmentFilterOp_Offset, flags);
            step.values[0] = d.x;
            step.values[1] = d.y;
            return stepOver(w, run, run.box, region, step, input);
        }
        case PrDrawFilterKind_Flood: {
            // The color in the node's space, which the result is converted back from.
            FragmentFilter step = stepOf(FragmentFilterOp_Flood, lastOut);
            float straight[4];
            colorValues(w, node.flood, straight);
            float a = straight[3];
            for (uint32_t c = 0; c < 3; ++c)
                step.values[c] = (linear ? prColorTransferDecode(PrColorTransfer_Srgb, straight[c]) : straight[c]) * a;
            step.values[3] = a;
            return stepOver(w, run, run.box, region, step, 0);
        }
        case PrDrawFilterKind_ColorMatrix: {
            FragmentFilter step = stepOf(FragmentFilterOp_ColorMatrix, flags);
            addData(w, step, &node.matrix.m[0][0], 20);
            return stepOver(w, run, run.box, region, step, in(0));
        }
        case PrDrawFilterKind_ComponentTransfer: {
            FragmentFilter step = stepOf(FragmentFilterOp_Transfer, flags);
            RawArray<float> data;
            for (const PrDrawTransfer& t : node.transfer) {
                bool tabled = t.kind == PrDrawTransferKind_Table || t.kind == PrDrawTransferKind_Discrete;
                uint32_t count = tabled ? t.valueCount : 0;
                float head[7] = {
                    float(t.kind), t.slope,  t.intercept, t.amplitude,
                    t.exponent,    t.offset, float(count),
                };
                data.append(head, 7);
                if (count != 0)
                    data.append(t.values, count);
            }
            addData(w, step, data.data, data.count);
            data.reset();
            return stepOver(w, run, run.box, region, step, in(0));
        }
        case PrDrawFilterKind_Composite:
        case PrDrawFilterKind_Blend: {
            FragmentFilter step = stepOf(FragmentFilterOp_Composite, flags);
            PrDrawComposite composite;
            composite = node.kind == PrDrawFilterKind_Composite ? node.composite : PrDrawComposite_SourceOver;
            step.values[0] = float(composite);
            step.values[1] = float(node.kind == PrDrawFilterKind_Blend ? node.blend : PrDrawBlendMode_Normal);
            return stepOver(w, run, run.box, region, step, in(0), in(1));
        }
        case PrDrawFilterKind_Arithmetic: {
            FragmentFilter step = stepOf(FragmentFilterOp_Arithmetic, flags);
            prMemCopy(step.values, node.k, sizeof(node.k));
            return stepOver(w, run, run.box, region, step, in(0), in(1));
        }
        case PrDrawFilterKind_Merge: {
            // Composites each input over the result of the inputs before it, in the node's space throughout.
            uint32_t made = filterInput(w, run, -1000);
            for (uint32_t k = 0; k < node.merge.inputCount; ++k) {
                uint32_t stepFlags = firstIn | (k + 1 == node.merge.inputCount ? lastOut : 0);
                FragmentFilter step = stepOf(FragmentFilterOp_Over, stepFlags);
                made = stepOver(w, run, run.box, k + 1 == node.merge.inputCount ? region : run.box, step,
                    filterInput(w, run, node.merge.inputs[k]), made);
            }
            if (node.merge.inputCount == 0)
                return stepOver(w, run, run.box, region, stepOf(FragmentFilterOp_Flood), 0);
            return made;
        }
        case PrDrawFilterKind_Blur:
            return blurSteps(w, run, region, in(0), node.blur.sigma.x * sx, node.blur.sigma.y * sy, node.blur.edge,
                inputRegion(run, node.inputs[0]), firstIn, lastOut);
        case PrDrawFilterKind_ProgressiveBlur: {
            // The brush's alpha selects a sigma. Mixing between levels of blur that double in sigma reaches that sigma.
            uint32_t source = in(0);
            uint32_t alpha = fragmentEnterLayer(w, run.box, run.cause, false, true);
            w.transforms.push(run.transform);
            FragmentPaint r{};
            float color[4];
            PrRect area = prRectIsEmpty(node.region) ? PrRect{} : node.region;
            if (fragmentMakePaint(w, &node.progressive.brush, PrColor{1, 1, 1, 1}, area, &r, color))
                fragmentDrawSolid(w, run.box, fragmentInkOf(w, r, color));
            w.transforms.pop();
            fragmentLeaveLayer(w);
            uint32_t made = source;
            float low = 0;
            for (uint32_t i = 1; i < kProgressiveLevels; ++i) {
                float high = 1 / float(1u << (kProgressiveLevels - 1 - i));
                float sigma = node.progressive.sigma * high;
                uint32_t level = blurSteps(w, run, run.box, source, sigma * sx, sigma * sy, PrImageEdgeMode_None,
                    run.box, firstIn, lastOut);
                FragmentFilter step = stepOf(FragmentFilterOp_Mix, flags);
                step.values[0] = low;
                step.values[1] = high;
                made = stepOver(w, run, run.box, i + 1 == kProgressiveLevels ? region : run.box, step, made, level, alpha);
                low = high;
            }
            return made;
        }
        case PrDrawFilterKind_Morphology: {
            uint32_t made = morphologySteps(w, run, run.box, in(0), node.morphology.radius.x * sx,
                node.morphology.radius.y * sy, node.morphology.op);
            return stepOver(w, run, run.box, region, stepOf(FragmentFilterOp_Offset), made);
        }
        case PrDrawFilterKind_Convolution: {
            const PrDrawFilterConvolution& k = node.convolution;
            FragmentFilter step = stepOf(FragmentFilterOp_Convolution, flags);
            float values[12] = {
                float(k.extent.x), float(k.extent.y),     k.divisor,
                k.bias,           float(k.target.x),  float(k.target.y),
                float(k.edge),    k.preserveAlpha ? 1.0f : 0.0f,
            };
            edgeRect(inputRegion(run, node.inputs[0]), values + 8);
            prMemCopy(step.values, values, sizeof(values));
            addData(w, step, k.kernel, k.extent.x * k.extent.y);
            return stepOver(w, run, run.box, region, step, in(0));
        }
        case PrDrawFilterKind_Turbulence: {
            FragmentFilter step = stepOf(FragmentFilterOp_Turbulence, lastOut);
            PrAffine2 fromDevice{};
            if (!prAffine2Invert(run.transform.affine, &fromDevice))
                return filterInput(w, run, -1000);
            // A stitched tile is the node's region in the group's space, or the graph's.
            PrRect tile = prRectIsEmpty(node.region) ? run.graph : node.region;
            const PrDrawFilterTurbulence& t = node.turbulence;
            float head[15] = {
                fromDevice.a,
                fromDevice.b,
                fromDevice.c,
                fromDevice.d,
                fromDevice.e,
                fromDevice.f,
                t.baseFrequency.x,
                t.baseFrequency.y,
                float(t.octaves),
                float(t.kind),
                t.stitch ? 1.0f : 0.0f,
                tile.left,
                tile.top,
                tile.right,
                tile.bottom,
            };
            PrImageNoise* noise = alloc<PrImageNoise>();
            prImageNoise(t.seed, noise);
            RawArray<float> data;
            data.append(head, 15);
            for (int32_t v : noise->lattice)
                data.push(float(v));
            data.append(&noise->gradients[0][0][0], uint32_t(sizeof(noise->gradients) / sizeof(float)));
            prMemoryFree(noise);
            addData(w, step, data.data, data.count);
            data.reset();
            return stepOver(w, run, run.box, region, step, 0);
        }
        case PrDrawFilterKind_Image:
            return imageNode(w, run, node, region);
        case PrDrawFilterKind_Tile: {
            FragmentFilter step = stepOf(FragmentFilterOp_Tile);
            PrIRect tile = prIRectIntersect(prIRectRoundOut(prAffine2MapRect(run.transform.affine, node.tile)), run.box);
            float values[4] = {float(tile.left), float(tile.top), float(tile.right), float(tile.bottom)};
            prMemCopy(step.values, values, sizeof(values));
            return stepOver(w, run, run.box, region, step, in(0));
        }
        case PrDrawFilterKind_DropShadow: {
            uint32_t source = in(0);
            PrVec2 d = deviceOffset(run, node.shadow.offset);
            float sigmaX = prF32Max(node.shadow.sigma.x * sx, 0);
            float sigmaY = prF32Max(node.shadow.sigma.y * sy, 0);
            // A blur that does not halve its input (kReducedSigma) is two steps: the source's alpha blurred along x
            // into a layer of one channel, and a step that blurs it along y, tints it and composites the source over
            // it. Each moves the shadow by its offset along its axis. The two steps read every tap of the kernel,
            // without pairs, and leave out the steps that extract the alpha and composite it.
            if (reductionsOf(sigmaX) == 0 && reductionsOf(sigmaY) == 0) {
                PrIRect rows = outsetAxes(prIRectRoundOut(PrRect{
                    float(region.left), float(region.top) - d.y, float(region.right), float(region.bottom) - d.y,
                }), 0, kernelRadius(sigmaY) + 1);
                FragmentFilter x = stepOf(FragmentFilterOp_BlurX, StepIntent_Alpha);
                x.values[0] = sigmaX;
                blurKernel(w, x, sigmaX);
                x.values[1] = float(PrImageEdgeMode_None);
                edgeRect(run.box, x.values + 2);
                x.values[6] = d.x;
                w.single = true;
                uint32_t across = stepOver(w, run, run.box, rows, x, source);
                w.single = false;
                FragmentFilter y = stepOf(FragmentFilterOp_BlurShadow, firstIn | lastOut);
                y.values[0] = sigmaY;
                blurKernel(w, y, sigmaY);
                y.values[1] = float(PrImageEdgeMode_None);
                edgeRect(run.box, y.values + 2);
                y.values[6] = d.y;
                colorValues(w, node.shadow.color, y.values + 8);
                return stepOver(w, run, run.box, region, y, across, source);
            }
            // A wide blur: the source's alpha blurred in layers of one channel, then one step that reads it at the
            // offset, tints it and composites the source over it. The shadow shows only within the region, which reads
            // the blur moved back, and a pixel beyond for the interpolation.
            PrRect from = prRectFromIRect(region);
            PrIRect read = prIRectOutset(prIRectRoundOut(PrRect{
                from.left - d.x, from.top - d.y, from.right - d.x,
                from.bottom - d.y,
            }), 1);
            w.single = true;
            uint32_t alpha = stepOver(w, run, run.box, run.box, stepOf(FragmentFilterOp_AlphaRed), source);
            uint32_t blurred = blurSteps(w, run, read, alpha, node.shadow.sigma.x * sx, node.shadow.sigma.y * sy,
                PrImageEdgeMode_None, run.box, 0, 0);
            w.single = false;
            FragmentFilter shadow = stepOf(FragmentFilterOp_DropShadow, firstIn | lastOut);
            shadow.values[0] = d.x;
            shadow.values[1] = d.y;
            colorValues(w, node.shadow.color, shadow.values + 2);
            return stepOver(w, run, run.box, region, shadow, source, blurred);
        }
        case PrDrawFilterKind_InnerShadow: {
            uint32_t source = in(0);
            uint32_t empty = stepOver(w, run, run.box, run.box, stepOf(FragmentFilterOp_InverseAlpha), source);
            FragmentFilter move = stepOf(FragmentFilterOp_Offset);
            PrVec2 d = deviceOffset(run, node.shadow.offset);
            move.values[0] = d.x;
            move.values[1] = d.y;
            uint32_t moved = stepOver(w, run, run.box, run.box, move, empty);
            uint32_t blurred = blurSteps(w, run, run.box, moved, node.shadow.sigma.x * sx, node.shadow.sigma.y * sy,
                PrImageEdgeMode_Duplicate, run.box, 0, 0);
            FragmentFilter color = stepOf(FragmentFilterOp_Colorize);
            colorValues(w, node.shadow.color, color.values);
            uint32_t shadow = stepOver(w, run, run.box, run.box, color, blurred);
            return stepOver(w, run, run.box, region, stepOf(FragmentFilterOp_Atop, firstIn | lastOut), shadow, source);
        }
        case PrDrawFilterKind_OuterGlow:
        case PrDrawFilterKind_InnerGlow: {
            bool outer = node.kind == PrDrawFilterKind_OuterGlow;
            uint32_t source = in(0);
            uint32_t alpha = stepOver(
                w, run, run.box, run.box, stepOf(outer ? FragmentFilterOp_Alpha : FragmentFilterOp_InverseAlpha), source);
            uint32_t grown = morphologySteps(w, run, run.box, alpha, node.glow.spread * sx, node.glow.spread * sy, true);
            uint32_t blurred = blurSteps(w, run, run.box, grown, node.glow.sigma * sx, node.glow.sigma * sy,
                outer ? PrImageEdgeMode_None : PrImageEdgeMode_Duplicate, run.box, 0, 0);
            FragmentFilter color = stepOf(FragmentFilterOp_Colorize);
            colorValues(w, node.glow.color, color.values);
            uint32_t glow = stepOver(w, run, run.box, run.box, color, blurred);
            if (outer)
                return stepOver(w, run, run.box, region, stepOf(FragmentFilterOp_Over, firstIn | lastOut), source, glow);
            return stepOver(w, run, run.box, region, stepOf(FragmentFilterOp_Atop, firstIn | lastOut), glow, source);
        }
        case PrDrawFilterKind_Feather: {
            uint32_t source = in(0);
            float half = node.feather / 2;
            uint32_t alpha = stepOver(w, run, run.box, run.box, stepOf(FragmentFilterOp_Alpha), source);
            uint32_t shrunk = morphologySteps(w, run, run.box, alpha, half * sx, half * sy, false);
            uint32_t soft = blurSteps(w, run, run.box, shrunk, half * sx, half * sy, PrImageEdgeMode_None, run.box, 0, 0);
            return stepOver(w, run, run.box, region, stepOf(FragmentFilterOp_Mask, firstIn | lastOut), source, soft);
        }
        case PrDrawFilterKind_DisplacementMap: {
            // The map is read in the node's space, and the first input's pixels move unconverted.
            FragmentFilter step = stepOf(FragmentFilterOp_Displacement, firstIn | StepIntent_RawFirst);
            step.values[0] = node.displacement.scale * sx;
            step.values[1] = node.displacement.scale * sy;
            step.values[2] = float(node.displacement.x);
            step.values[3] = float(node.displacement.y);
            return stepOver(w, run, run.box, region, step, in(0), in(1));
        }
        case PrDrawFilterKind_Lighting: {
            const PrDrawFilterLighting& l = node.lighting;
            FragmentFilter step = stepOf(FragmentFilterOp_Lighting, flags);
            PrVec2 at = prAffine2MapPoint(run.transform.affine, PrVec2{l.light.position.x, l.light.position.y});
            PrVec2 target = prAffine2MapPoint(run.transform.affine, PrVec2{l.light.pointsAt.x, l.light.pointsAt.y});
            // The last two are the pixels per unit of the group's space on each axis, by which the surface's slope and
            // the light's vectors are per unit, as the CPU backend takes them.
            float values[20] = {
                float(l.kind),
                l.surfaceScale,
                l.constant,
                l.specularExponent,
                lightValue(node, l.color.r),
                lightValue(node, l.color.g),
                lightValue(node, l.color.b),
                float(l.light.kind),
                l.light.azimuth,
                l.light.elevation,
                at.x,
                at.y,
                l.light.position.z,
                target.x,
                target.y,
                l.light.pointsAt.z,
                l.light.spotExponent,
                l.light.coneAngle > 0 ? prF32Cos(l.light.coneAngle) : -1,
                sx,
                sy,
            };
            addData(w, step, values, 20);
            return stepOver(w, run, run.box, region, step, in(0));
        }
        default:
            return filterInput(w, run, -1000);
    }
}

} // namespace

uint32_t fragmentRunFilter(FragmentWalk& w, const PrDrawFilter* filter, uint32_t source, uint32_t backdrop, PrIRect box,
        const PrDrawTransform& transform, PrDrawLayerCause cause, PrIRect shown, FragmentFilterFold* PR_NULLABLE fold) {
    FilterRun run{};
    run.cause = cause;
    run.box = box;
    run.transform = transform;
    const PrAffine2& toDevice = transform.affine;
    run.scaleX = prF32Sqrt(toDevice.a * toDevice.a + toDevice.b * toDevice.b);
    run.scaleY = prF32Sqrt(toDevice.c * toDevice.c + toDevice.d * toDevice.d);
    run.source = source;
    run.backdrop = backdrop;
    PrRect region = prDrawFilterRegion(filter);
    if (prRectIsEmpty(region))
        run.region = box;
    else
        run.region = prIRectIntersect(box, prIRectRoundOut(prAffine2MapRect(run.transform.affine, region)));
    run.graph = region;
    PrAffine2 fromDevice{};
    if (prRectIsEmpty(region) && prAffine2Invert(run.transform.affine, &fromDevice))
        run.graph = prAffine2MapRect(fromDevice, prRectFromIRect(box));
    const PrDrawFilterNode* nodes = prDrawFilterNodes(filter);
    run.nodes = prDrawFilterNodeCount(filter);
    const PrDrawFilterNode& final = nodes[run.nodes - 1];
    PrAffine4 matrix{};
    bool folds = fold != nullptr && final.space == PrColorSpace_Srgb && prDrawFilterNodeColorMatrix(&final, &matrix);
    for (uint32_t i = 0; i < prDrawFilterNodeCount(filter); ++i) {
        PrIRect nodeRegion = run.region;
        if (!prRectIsEmpty(nodes[i].region))
            nodeRegion = prIRectIntersect(run.region,
                prIRectRoundOut(prAffine2MapRect(run.transform.affine, nodes[i].region)));
        bool last = i + 1 == prDrawFilterNodeCount(filter);
        if (last && folds) {
            *fold = FragmentFilterFold{.folded = true, .matrix = matrix, .region = prIRectIntersect(nodeRegion, shown)};
            run.results.push(filterInput(w, run, final.inputs[0]));
            break;
        }
        run.results.push(filterNode(w, run, nodes[i], last ? prIRectIntersect(nodeRegion, shown) : nodeRegion));
        run.regions.push(nodeRegion);
    }
    uint32_t result = run.results.count != 0 ? run.results.last() : source;
    // The result is encoded color. A result in linear light is written encoded by the step that wrote it, unless
    // another step reads it in linear light, or else by a conversion of its own.
    if (holdsOf(w, run, result) == RunHolds_Linear) {
        uint32_t producer = 0;
        for (uint32_t i = 0; i < run.linear.count; ++i) {
            if (run.linear.data[i] == result)
                producer = run.producers.data[i];
        }
        bool read = false;
        for (uint32_t r : run.read.span())
            read = read || r == result;
        if (producer != 0 && !read)
            w.b->filters.data[producer - 1].flags |= FragmentFilterFlag_EncodeResult;
        else
            result = convertedOf(w, run, result, false);
    }
    run.results.reset();
    run.regions.reset();
    run.reductions.reset();
    run.linear.reset();
    run.producers.reset();
    run.read.reset();
    run.conversions.reset();
    return result;
}

int32_t fragmentFilterReach(const PrDrawFilter* filter, const PrDrawTransform& transform) {
    PrRect outset = prDrawFilterOutset(filter);
    float reach = prF32Max(prF32Max(-outset.left, -outset.top), prF32Max(outset.right, outset.bottom));
    float scale = prAffine2MaxScale(transform.affine);
    // The outset holds each blur's reach, and the layer holds as much more as a reduced blur reads past it.
    float beyond = 0;
    auto add = [&](float sigma) {
        float s = prF32Min(prF32Max(sigma, 0) * scale, float(1 << 24));
        beyond += prF32Max(float(blurReads(s)) - prF32Floor(prDrawBlurReach(s)), 0);
    };
    const PrDrawFilterNode* nodes = prDrawFilterNodes(filter);
    for (uint32_t i = 0; i < prDrawFilterNodeCount(filter); ++i) {
        const PrDrawFilterNode& n = nodes[i];
        switch (n.kind) {
            case PrDrawFilterKind_Blur:
                add(prF32Max(n.blur.sigma.x, n.blur.sigma.y));
                break;
            case PrDrawFilterKind_ProgressiveBlur:
                add(n.progressive.sigma);
                break;
            case PrDrawFilterKind_DropShadow:
            case PrDrawFilterKind_InnerShadow:
                add(prF32Max(n.shadow.sigma.x, n.shadow.sigma.y));
                break;
            case PrDrawFilterKind_OuterGlow:
            case PrDrawFilterKind_InnerGlow:
                add(n.glow.sigma);
                break;
            case PrDrawFilterKind_Feather:
                add(n.feather / 2);
                break;
            default:
                break;
        }
    }
    return int32_t(prF32Ceil(prF32Min(reach * scale + beyond, 1 << 28))) + 1;
}

} // namespace pr_impl
