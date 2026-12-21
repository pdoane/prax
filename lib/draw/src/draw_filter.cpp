// Filters: immutable graphs of image operations, applied to a layer's contents or backdrop.

#include "draw/src/draw_filter.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/float.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/vec.h"

#include "draw/src/draw_bounds.h"
#include "draw/src/draw_picture.h"

namespace pr_impl {

namespace {

// The luminance coefficients of feColorMatrix's matrices.
constexpr float kRed = 0.2126f;
constexpr float kGreen = 0.7152f;
constexpr float kBlue = 0.0722f;

// Returns a matrix of straight color whose rows are `rows`, without an offset, and which keeps alpha.
PrAffine4 colorMatrix(const float rows[3][3]) {
    PrAffine4 m{};
    for (uint32_t r = 0; r < 3; ++r) {
        for (uint32_t c = 0; c < 3; ++c)
            m.m[r][c] = rows[r][c];
    }
    m.m[3][3] = 1;
    return m;
}

struct DrawFilterBuilder {
    DrawFilterGraph graph;
};

void releaseGraph(DrawFilterGraph& g) {
    drawResourcesRelease(g.resources.data, g.resources.count);
    g.nodes.reset();
    g.resources.reset();
}

void freeCopy(void* PR_NULLABLE copy) {
    prMemoryFree(copy);
}

// Returns a copy of `items` that the graph owns.
template <typename T>
T* copyOf(DrawFilterGraph& g, const T* items, uint32_t count) {
    T* copy = allocArray<T>(count != 0 ? count : 1);
    prMemCopy(copy, items, sizeof(T) * count);
    g.resources.push(DrawResource{.release = freeCopy, .context = copy});
    return copy;
}

// The number of entries of `inputs` that the kind reads.
uint32_t inputCount(PrDrawFilterKind kind) {
    switch (kind) {
        case PrDrawFilterKind_Flood:
        case PrDrawFilterKind_Turbulence:
        case PrDrawFilterKind_Image:
        case PrDrawFilterKind_Merge:
            return 0;
        case PrDrawFilterKind_Composite:
        case PrDrawFilterKind_Arithmetic:
        case PrDrawFilterKind_Blend:
        case PrDrawFilterKind_DisplacementMap:
            return 2;
        default:
            return 1;
    }
}

// Takes a reference to what the source draws.
void holdSource(DrawFilterGraph& g, const PrDrawSource& source) {
    drawSourceRetain(source, &g.resources);
}

bool validInput(PrDrawFilterInput input, uint32_t index) {
    return (input >= 0 && uint32_t(input) < index) || input == PrDrawFilterInput_Source ||
        input == PrDrawFilterInput_SourceAlpha || input == PrDrawFilterInput_Backdrop;
}

bool finite(float value) {
    return prF32IsFinite(value);
}

bool finite(PrVec2 value) {
    return prF32IsFinite(value.x) && prF32IsFinite(value.y);
}

// Clamps a negative size to zero, and returns true if the size is finite.
bool clampSize(float& value) {
    value = prF32Max(value, 0);
    return prF32IsFinite(value);
}

bool clampSize(PrVec2& value) {
    bool x = clampSize(value.x);
    bool y = clampSize(value.y);
    return x && y;
}

// Returns how far a node reads beyond each pixel of its result, from the inputs that it reads, in the layer's space.
PrRect nodeOutset(const PrDrawFilterNode& n) {
    auto blurReach = [](PrVec2 sigma) {
        return PrVec2{prDrawBlurReach(sigma.x), prDrawBlurReach(sigma.y)};
    };
    PrVec2 reach{0, 0};
    PrVec2 shift{0, 0};
    switch (n.kind) {
        case PrDrawFilterKind_Offset:
            shift = n.offset;
            break;
        case PrDrawFilterKind_Blur:
            reach = blurReach(n.blur.sigma);
            break;
        case PrDrawFilterKind_ProgressiveBlur:
            reach = blurReach(PrVec2{n.progressive.sigma, n.progressive.sigma});
            break;
        case PrDrawFilterKind_Morphology:
            reach = n.morphology.radius;
            break;
        case PrDrawFilterKind_Convolution:
            reach = PrVec2{float(n.convolution.extent.x), float(n.convolution.extent.y)};
            break;
        case PrDrawFilterKind_Shadow:
            // A shrunk alpha reads as far as a grown one.
            reach = blurReach(n.shadow.sigma);
            reach.x += prF32Abs(n.shadow.spread);
            reach.y += prF32Abs(n.shadow.spread);
            shift = n.shadow.offset;
            break;
        case PrDrawFilterKind_Feather: {
            // The alpha shrinks by half the radius and blurs by a sigma of half the radius.
            float half = prF32Max(n.feather, 0) / 2;
            reach = PrVec2{half + prDrawBlurReach(half), half + prDrawBlurReach(half)};
            break;
        }
        case PrDrawFilterKind_DisplacementMap:
            reach = PrVec2{prF32Abs(n.displacement.scale) / 2, prF32Abs(n.displacement.scale) / 2};
            break;
        default:
            break;
    }
    return PrRect{
        -reach.x - prF32Max(shift.x, 0), -reach.y - prF32Max(shift.y, 0),
        reach.x - prF32Min(shift.x, 0), reach.y - prF32Min(shift.y, 0),
    };
}

// Returns true if a component transfer maps zero to zero.
bool transferKeepsZero(const PrDrawTransfer& t) {
    switch (t.kind) {
        case PrDrawTransferKind_Table:
        case PrDrawTransferKind_Discrete:
            return t.values == nullptr || t.valueCount == 0 || t.values[0] == 0;
        case PrDrawTransferKind_Linear:
            return t.intercept == 0;
        case PrDrawTransferKind_Gamma:
            return t.exponent > 0 && t.offset == 0;
        default:
            return true;
    }
}

// Returns true if the graph's result keeps transparency (DrawFilter::keepsTransparency). A node is clear where the
// inputs that it needs to be transparent are: the contents and their alpha are, the backdrop and generators are not.
bool graphKeepsTransparency(const DrawFilterGraph& g) {
    RawArray<bool> clear;
    auto inputClear = [&](PrDrawFilterInput in) {
        if (in == PrDrawFilterInput_Source || in == PrDrawFilterInput_SourceAlpha)
            return true;
        return in >= 0 && uint32_t(in) < clear.count && clear.data[in];
    };
    for (uint32_t i = 0; i < g.nodes.count; ++i) {
        const PrDrawFilterNode& n = g.nodes.data[i];
        bool a = inputClear(n.inputs[0]);
        bool b = inputClear(n.inputs[1]);
        bool keeps = false;
        switch (n.kind) {
            case PrDrawFilterKind_Offset:
            case PrDrawFilterKind_ProgressiveBlur:
            case PrDrawFilterKind_Morphology:
            case PrDrawFilterKind_Shadow:
            case PrDrawFilterKind_Feather:
            case PrDrawFilterKind_DisplacementMap:
                keeps = a;
                break;
            case PrDrawFilterKind_Blur:
                keeps = a && n.blur.edge == PrImageEdgeMode_None;
                break;
            case PrDrawFilterKind_Convolution:
                keeps = a && n.convolution.edge == PrImageEdgeMode_None &&
                    (n.convolution.preserveAlpha || n.convolution.bias == 0);
                break;
            case PrDrawFilterKind_Flood:
                keeps = !(prFloat16ToFloat(n.flood.a) > 0);
                break;
            case PrDrawFilterKind_ColorMatrix:
                // Transparency is straight zero, which the alpha row maps to its constant.
                keeps = a && n.matrix.m[3][4] == 0;
                break;
            case PrDrawFilterKind_ComponentTransfer:
                keeps = a && transferKeepsZero(n.transfer[PrDrawChannel_A]);
                break;
            case PrDrawFilterKind_Composite:
                switch (n.composite) {
                    case PrDrawComposite_Clear:
                        keeps = true;
                        break;
                    case PrDrawComposite_Copy:
                    case PrDrawComposite_SourceOut:
                    case PrDrawComposite_DestinationAtop:
                        keeps = a;
                        break;
                    case PrDrawComposite_DestinationOut:
                    case PrDrawComposite_SourceAtop:
                        keeps = b;
                        break;
                    case PrDrawComposite_SourceIn:
                    case PrDrawComposite_DestinationIn:
                        keeps = a || b;
                        break;
                    case PrDrawComposite_SourceOver:
                    case PrDrawComposite_DestinationOver:
                    case PrDrawComposite_Xor:
                    case PrDrawComposite_Lighter:
                    case PrDrawComposite_PlusLighter:
                        keeps = a && b;
                        break;
                    default:
                        keeps = false;
                        break;
                }
                break;
            case PrDrawFilterKind_Arithmetic:
                keeps = n.k[3] == 0 && (n.k[0] == 0 || a || b) && (n.k[1] == 0 || a) && (n.k[2] == 0 || b);
                break;
            case PrDrawFilterKind_Blend:
                keeps = a && b;
                break;
            case PrDrawFilterKind_Merge:
                keeps = true;
                for (uint32_t k = 0; k < n.merge.inputCount; ++k)
                    keeps = keeps && inputClear(n.merge.inputs[k]);
                break;
            default:
                // Turbulence, Image, Tile and Lighting produce color where their inputs are transparent.
                keeps = false;
                break;
        }
        clear.push(keeps);
    }
    // A graph of no nodes is the contents.
    bool keeps = clear.count == 0 || clear.last();
    clear.reset();
    return keeps;
}

bool affineColor(const PrDrawFilterNode& n, PrAffine4* out) {
    if (n.kind == PrDrawFilterKind_ColorMatrix) {
        *out = n.matrix;
        return true;
    }
    if (n.kind != PrDrawFilterKind_ComponentTransfer)
        return false;
    *out = PrAffine4{};
    for (uint32_t c = 0; c < PrDrawChannel_Count; ++c) {
        const PrDrawTransfer& t = n.transfer[c];
        if (t.kind == PrDrawTransferKind_Identity) {
            out->m[c][c] = 1;
        } else if (t.kind == PrDrawTransferKind_Linear) {
            out->m[c][c] = t.slope;
            out->m[c][4] = t.intercept;
        } else {
            return false;
        }
    }
    return true;
}

// Returns true if the matrix maps every straight color within [0, 1] into [0, 1], so that the clamp of each result to
// that range changes nothing.
bool keepsUnitRange(const PrAffine4& m) {
    for (uint32_t r = 0; r < 4; ++r) {
        float lowest = m.m[r][4];
        float highest = m.m[r][4];
        for (uint32_t c = 0; c < 4; ++c) {
            lowest += prF32Min(m.m[r][c], 0);
            highest += prF32Max(m.m[r][c], 0);
        }
        if (!(lowest >= 0) || !(highest <= 1))
            return false;
    }
    return true;
}

// Returns true if the matrix makes a color of zero alpha transparent: its alpha reads alpha alone, with no offset.
bool keepsTransparent(const PrAffine4& m) {
    return m.m[3][0] == 0 && m.m[3][1] == 0 && m.m[3][2] == 0 && m.m[3][4] == 0;
}

// Returns `second` applied after `first`.
PrAffine4 composed(const PrAffine4& second, const PrAffine4& first) {
    PrAffine4 out{};
    for (uint32_t r = 0; r < 4; ++r) {
        for (uint32_t c = 0; c < 5; ++c) {
            double sum = c == 4 ? double(second.m[r][4]) : 0;
            for (uint32_t k = 0; k < 4; ++k)
                sum += double(second.m[r][k]) * double(first.m[k][c]);
            out.m[r][c] = float(sum);
        }
    }
    return out;
}

// Calls `fn(input)` for a reference to each input that the node reads.
template <typename Fn>
void eachInput(PrDrawFilterNode& n, Fn fn) {
    for (uint32_t k = 0; k < inputCount(n.kind); ++k)
        fn(n.inputs[k]);
    // The merge's inputs are the graph's own copy.
    PrDrawFilterInput* merged = const_cast<PrDrawFilterInput*>(n.merge.inputs);
    for (uint32_t k = 0; n.kind == PrDrawFilterKind_Merge && k < n.merge.inputCount; ++k)
        fn(merged[k]);
}

// Returns true if the node's region is no narrower than its input's: empty, which is the graph's, or holding the region
// of the node that made the input.
bool regionHolds(const DrawFilterGraph& g, const PrDrawFilterNode& n, PrDrawFilterInput input) {
    if (prRectIsEmpty(n.region))
        return true;
    if (input < 0)
        return false;
    const PrRect& r = g.nodes.data[input].region;
    return !prRectIsEmpty(r) && r.left >= n.region.left && r.top >= n.region.top && r.right <= n.region.right &&
        r.bottom <= n.region.bottom;
}

bool isIdentity(const PrAffine4& m) {
    for (uint32_t r = 0; r < 4; ++r) {
        for (uint32_t c = 0; c < 5; ++c) {
            if (m.m[r][c] != (r == c ? 1.0f : 0.0f))
                return false;
        }
    }
    return true;
}

// Returns the input that the node passes through unchanged, or `index`, the node's own, if it changes what it reads.
PrDrawFilterInput passedThrough(const DrawFilterGraph& g, const PrDrawFilterNode& n, PrDrawFilterInput index) {
    bool passes = false;
    PrDrawFilterInput input = n.inputs[0];
    switch (n.kind) {
        case PrDrawFilterKind_Offset:
            passes = n.offset.x == 0 && n.offset.y == 0;
            break;
        case PrDrawFilterKind_Blur:
            passes = n.blur.sigma.x == 0 && n.blur.sigma.y == 0;
            break;
        case PrDrawFilterKind_ProgressiveBlur:
            passes = n.progressive.sigma == 0;
            break;
        case PrDrawFilterKind_Morphology:
            passes = n.morphology.radius.x < 1 && n.morphology.radius.y < 1;
            break;
        case PrDrawFilterKind_ColorMatrix:
            passes = isIdentity(n.matrix);
            break;
        case PrDrawFilterKind_Merge:
            passes = n.merge.inputCount == 1;
            input = passes ? n.merge.inputs[0] : input;
            break;
        default:
            break;
    }
    return passes && regionHolds(g, n, input) ? input : index;
}

// Composes the node, a color matrix, with the one that it reads into one ColorMatrix, where that changes no pixel. Each
// node clamps its straight result to [0, 1] and premultiplies it, and the next unpremultiplies it again, which loses
// the color of a transparent pixel. So the two compose exactly, up to rounding, if the first keeps every color within
// [0, 1] and the second keeps a transparent color transparent. The two must compute in the same space, over the same
// region, and nothing else may read the first, which `readers` counts.
void composeColor(DrawFilterGraph& g, PrDrawFilterNode& second, const RawArray<uint32_t>& readers) {
    if (second.kind != PrDrawFilterKind_ColorMatrix || second.inputs[0] < 0)
        return;
    const PrDrawFilterNode& first = g.nodes.data[second.inputs[0]];
    if (first.kind != PrDrawFilterKind_ColorMatrix || first.space != second.space ||
            !prMemEquals(&first.region, &second.region, sizeof first.region) || !keepsUnitRange(first.matrix) ||
            !keepsTransparent(second.matrix) || readers.data[second.inputs[0]] != 1)
        return;
    second.matrix = composed(second.matrix, first.matrix);
    second.inputs[0] = first.inputs[0];
}

// Normalizes the graph, as prDrawFilterCreate says: transfers of linear functions become matrices, matrices compose,
// nodes that change nothing pass their input to their readers, and the nodes that the result does not depend on go.
void normalize(DrawFilterGraph& g) {
    const uint32_t n = g.nodes.count;
    for (PrDrawFilterNode& node : g.nodes) {
        PrAffine4 matrix{};
        if (node.kind == PrDrawFilterKind_ComponentTransfer && affineColor(node, &matrix)) {
            node.kind = PrDrawFilterKind_ColorMatrix;
            node.matrix = matrix;
        }
    }
    // What each node reads, once the nodes that pass their input through are left out.
    RawArray<PrDrawFilterInput> through;
    through.resize(n);
    for (uint32_t i = 0; i < n; ++i) {
        PrDrawFilterNode& node = g.nodes.data[i];
        eachInput(node, [&](PrDrawFilterInput& in) {
            if (in >= 0)
                in = through.data[in];
        });
        through.data[i] = passedThrough(g, node, PrDrawFilterInput(i));
    }
    RawArray<uint32_t> readers;
    readers.resizeZeroed(n);
    for (PrDrawFilterNode& node : g.nodes) {
        eachInput(node, [&](PrDrawFilterInput& in) {
            if (in >= 0)
                ++readers.data[in];
        });
    }
    for (PrDrawFilterNode& node : g.nodes) {
        PrDrawFilterInput first = node.inputs[0];
        composeColor(g, node, readers);
        if (node.inputs[0] != first) {
            --readers.data[first];
            if (node.inputs[0] >= 0)
                ++readers.data[node.inputs[0]];
        }
    }
    // The result, which the layer's contents are when every node passes them through. A node that passes through
    // another input than a node's, such as the contents' alpha, stays.
    PrDrawFilterInput result = through.data[n - 1];
    if (result < 0 && result != PrDrawFilterInput_Source)
        result = PrDrawFilterInput(n - 1);
    // The nodes that the result depends on, from the last back, and their new indices.
    RawArray<uint32_t> index;
    index.resize(n);
    for (uint32_t i = 0; i < n; ++i)
        index.data[i] = kArrayMissing;
    if (result >= 0)
        index.data[result] = 0;
    for (uint32_t i = n; i-- > 0;) {
        if (index.data[i] == kArrayMissing)
            continue;
        eachInput(g.nodes.data[i], [&](PrDrawFilterInput& in) {
            if (in >= 0)
                index.data[in] = 0;
        });
    }
    uint32_t kept = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (index.data[i] == kArrayMissing)
            continue;
        index.data[i] = kept;
        PrDrawFilterNode node = g.nodes.data[i];
        eachInput(node, [&](PrDrawFilterInput& in) {
            if (in >= 0)
                in = PrDrawFilterInput(index.data[in]);
        });
        g.nodes.data[kept++] = node;
    }
    g.nodes.resize(kept);
    through.reset();
    readers.reset();
    index.reset();
}

// Returns the graph's outset (DrawFilter::outset): for each node, the reach of its own beyond the union of what its
// inputs read, along the longest path.
PrRect graphOutset(DrawFilterGraph& g) {
    RawArray<PrRect> reads;
    for (PrDrawFilterNode& node : g.nodes) {
        PrRect inputs{0, 0, 0, 0};
        eachInput(node, [&](PrDrawFilterInput& in) {
            if (in < 0)
                return;
            const PrRect& r = reads.data[in];
            inputs = PrRect{
                prF32Min(inputs.left, r.left), prF32Min(inputs.top, r.top), prF32Max(inputs.right, r.right),
                prF32Max(inputs.bottom, r.bottom),
            };
        });
        PrRect own = nodeOutset(node);
        reads.push(PrRect{
            inputs.left + own.left, inputs.top + own.top, inputs.right + own.right, inputs.bottom + own.bottom,
        });
    }
    PrRect outset = reads.count != 0 ? reads.last() : PrRect{0, 0, 0, 0};
    reads.reset();
    return outset;
}

bool graphReadsBackdrop(DrawFilterGraph& g) {
    bool reads = false;
    for (PrDrawFilterNode& node : g.nodes)
        eachInput(node, [&](PrDrawFilterInput& in) { reads = reads || in == PrDrawFilterInput_Backdrop; });
    return reads;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrDrawFilterBuilder : DrawFilterBuilder {};

PrDrawFilterBuilder* prDrawFilterBuilderCreate(void) {
    return allocZeroed<PrDrawFilterBuilder>();
}

void prDrawFilterBuilderDestroy(PrDrawFilterBuilder* PR_NULLABLE builder) {
    if (builder == nullptr)
        return;
    releaseGraph(builder->graph);
    prMemoryFree(builder);
}

void prDrawFilterBuilderSetRegion(PrDrawFilterBuilder* builder, PrRect region) {
    builder->graph.region = region;
}

PrDrawFilterInput prDrawFilterBuilderAdd(PrDrawFilterBuilder* builder, const PrDrawFilterNode* node) {
    DrawFilterGraph& g = builder->graph;
    uint32_t index = g.nodes.count;
    PR_ASSERT(node->kind < PrDrawFilterKind_Count);
    PR_ASSERT(node->space == PrColorSpace_Srgb || node->space == PrColorSpace_SrgbLinear);
    for (uint32_t i = 0; i < inputCount(node->kind); ++i)
        PR_ASSERT(validInput(node->inputs[i], index));
    PrDrawFilterNode copy = *node;
    bool produces = true;
    switch (copy.kind) {
        case PrDrawFilterKind_ComponentTransfer:
            for (PrDrawTransfer& t : copy.transfer) {
                PR_ASSERT(t.kind <= PrDrawTransferKind_Gamma);
                bool table = t.kind == PrDrawTransferKind_Table || t.kind == PrDrawTransferKind_Discrete;
                if (table && (t.values == nullptr || t.valueCount == 0))
                    t.kind = PrDrawTransferKind_Identity;
            }
            for (PrDrawTransfer& t : copy.transfer) {
                if (t.kind == PrDrawTransferKind_Table || t.kind == PrDrawTransferKind_Discrete) {
                    t.values = copyOf(g, t.values, t.valueCount);
                } else {
                    t.values = nullptr;
                    t.valueCount = 0;
                }
            }
            break;
        case PrDrawFilterKind_Composite:
            PR_ASSERT(copy.composite < PrDrawComposite_Count);
            break;
        case PrDrawFilterKind_Blend:
            PR_ASSERT(copy.blend < PrDrawBlendMode_Count);
            break;
        case PrDrawFilterKind_Merge: {
            PR_ASSERT(copy.merge.inputCount == 0 || copy.merge.inputs != nullptr);
            for (uint32_t i = 0; i < copy.merge.inputCount; ++i)
                PR_ASSERT(validInput(copy.merge.inputs[i], index));
            copy.merge.inputs = copyOf(g, copy.merge.inputs, copy.merge.inputCount);
            break;
        }
        case PrDrawFilterKind_Offset:
            produces = finite(copy.offset);
            break;
        case PrDrawFilterKind_Blur:
            produces = clampSize(copy.blur.sigma);
            break;
        case PrDrawFilterKind_ProgressiveBlur: {
            PrDrawBrush& brush = copy.progressive.brush;
            produces = clampSize(copy.progressive.sigma);
            for (uint32_t i = 0; brush.stops != nullptr && i < brush.stopCount; ++i)
                PR_ASSERT(brush.stops[i].hint >= 0 && brush.stops[i].hint < 1);
            if (!produces)
                break;
            if (brush.stops != nullptr && brush.stopCount != 0) {
                brush.stops = copyOf(g, brush.stops, brush.stopCount);
            } else {
                brush.stops = nullptr;
                brush.stopCount = 0;
            }
            if (brush.kind == PrDrawBrushKind_Image)
                holdSource(g, brush.image.source);
            break;
        }
        case PrDrawFilterKind_Morphology:
            produces = clampSize(copy.morphology.radius);
            break;
        case PrDrawFilterKind_Convolution: {
            PrUVec2 extent = copy.convolution.extent;
            PR_ASSERT(copy.convolution.kernel != nullptr && extent.x != 0 && extent.y != 0);
            PR_ASSERT(copy.convolution.target.x < extent.x && copy.convolution.target.y < extent.y);
            produces = extent.x <= kPrDrawConvolutionMaxExtent && extent.y <= kPrDrawConvolutionMaxExtent;
            if (!produces)
                break;
            float* kernel = copyOf(g, copy.convolution.kernel, extent.x * extent.y);
            copy.convolution.kernel = kernel;
            // The default divisor is the kernel's sum, and 1 for a sum of zero. Kernels written to sum to zero, as an
            // edge detector's do, sum to a rounding error in floats, which counts as zero.
            if (copy.convolution.divisor == 0) {
                double sum = 0;
                double magnitude = 0;
                for (uint32_t i = 0; i < extent.x * extent.y; ++i) {
                    sum += double(kernel[i]);
                    magnitude += double(prF32Abs(kernel[i]));
                }
                copy.convolution.divisor = prF64Abs(sum) <= magnitude * 1e-6 ? 1.0f : float(sum);
            }
            break;
        }
        case PrDrawFilterKind_Turbulence:
            produces = clampSize(copy.turbulence.baseFrequency) && finite(copy.turbulence.seed);
            if (copy.turbulence.octaves > kPrDrawTurbulenceMaxOctaves)
                copy.turbulence.octaves = kPrDrawTurbulenceMaxOctaves;
            break;
        case PrDrawFilterKind_Tile:
            produces = !prRectIsEmpty(copy.tile);
            break;
        case PrDrawFilterKind_Image:
            produces = prDrawSourceIsValid(copy.image.source);
            if (produces)
                holdSource(g, copy.image.source);
            break;
        case PrDrawFilterKind_Shadow:
            produces = clampSize(copy.shadow.sigma) && finite(copy.shadow.offset) && finite(copy.shadow.spread);
            break;
        case PrDrawFilterKind_Feather:
            produces = clampSize(copy.feather);
            break;
        case PrDrawFilterKind_DisplacementMap:
            PR_ASSERT(copy.displacement.x <= PrDrawChannel_A && copy.displacement.y <= PrDrawChannel_A);
            produces = finite(copy.displacement.scale);
            break;
        case PrDrawFilterKind_Lighting:
            PR_ASSERT(copy.lighting.light.kind <= PrDrawLightKind_Spot);
            break;
        default:
            break;
    }
    if (!produces) {
        PrRect region = copy.region;
        copy = PrDrawFilterNode{};
        copy.kind = PrDrawFilterKind_Flood;
        copy.space = node->space;
        copy.region = region;
    }
    g.nodes.push(copy);
    return PrDrawFilterInput(index);
}

const PrDrawFilter* prDrawFilterCreate(PrDrawFilterBuilder* builder) {
    DrawFilterBuilder* b = builder;
    PR_ASSERT(b->graph.nodes.count != 0);
    PrDrawFilter* filter = allocZeroed<PrDrawFilter>();
    filter->references.storeRelaxed(1);
    filter->graph = b->graph;
    prMemZero(&b->graph, sizeof(DrawFilterGraph));
    normalize(filter->graph);
    filter->outset = graphOutset(filter->graph);
    filter->keepsTransparency = graphKeepsTransparency(filter->graph);
    filter->readsBackdrop = graphReadsBackdrop(filter->graph);
    return filter;
}

void prDrawFilterRetain(const PrDrawFilter* filter) {
    filter->references.fetchAdd(1);
}

void prDrawFilterRelease(const PrDrawFilter* PR_NULLABLE filter) {
    if (filter == nullptr || filter->references.fetchSub(1) != 1)
        return;
    PrDrawFilter* last = const_cast<PrDrawFilter*>(filter);
    releaseGraph(last->graph);
    prMemoryFree(last);
}

uint32_t prDrawFilterNodeCount(const PrDrawFilter* filter) {
    return filter->graph.nodes.count;
}

const PrDrawFilterNode* prDrawFilterNodes(const PrDrawFilter* filter) {
    return filter->graph.nodes.data;
}

PrRect prDrawFilterRegion(const PrDrawFilter* filter) {
    return filter->graph.region;
}

bool prDrawFilterResultArea(const PrDrawFilter* filter, PrRect contents, PrRect* area) {
    PrRect region = filter->graph.region;
    *area = PrRect{0, 0, 0, 0};
    if (!prRectIsEmpty(contents) && filter->keepsTransparency) {
        // The outset is how far the result reads from its inputs, so the result spreads from the contents the other
        // way: a shadow moved right reads to its left.
        PrRect reach = filter->outset;
        PrRect result{
            contents.left - reach.right, contents.top - reach.bottom, contents.right - reach.left,
            contents.bottom - reach.top,
        };
        *area = prRectIsEmpty(region) ? result : prRectIntersect(result, region);
        return true;
    }
    // A graph that produces color from nothing covers its region, the contents' bounds without one.
    PrRect result = prRectIsEmpty(region) ? contents : region;
    if (prRectIsEmpty(result))
        return false;
    *area = result;
    return true;
}

bool prDrawFilterReadsBackdrop(const PrDrawFilter* filter) {
    return filter->readsBackdrop;
}

PrAffine4 prDrawColorMatrixSaturate(float amount) {
    float s = amount;
    const float rows[3][3] = {
        {kRed + (1 - kRed) * s, kGreen - kGreen * s, kBlue - kBlue * s},
        {kRed - kRed * s, kGreen + (1 - kGreen) * s, kBlue - kBlue * s},
        {kRed - kRed * s, kGreen - kGreen * s, kBlue + (1 - kBlue) * s},
    };
    return colorMatrix(rows);
}

PrAffine4 prDrawColorMatrixHueRotate(float radians) {
    float c = prF32Cos(radians);
    float s = prF32Sin(radians);
    const float rows[3][3] = {
        {kRed + c * (1 - kRed) - s * kRed, kGreen - c * kGreen - s * kGreen, kBlue - c * kBlue + s * (1 - kBlue)},
        {kRed - c * kRed + s * 0.143f, kGreen + c * (1 - kGreen) + s * 0.140f, kBlue - c * kBlue - s * 0.283f},
        {kRed - c * kRed - s * (1 - kRed), kGreen - c * kGreen + s * kGreen, kBlue + c * (1 - kBlue) + s * kBlue},
    };
    return colorMatrix(rows);
}

PrAffine4 prDrawColorMatrixLuminanceToAlpha(void) {
    PrAffine4 m{};
    m.m[3][0] = kRed;
    m.m[3][1] = kGreen;
    m.m[3][2] = kBlue;
    return m;
}
