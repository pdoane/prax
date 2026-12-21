#include "pr/draw_filter.h"
#include "pr/draw_picture.h"
#include "pr/float.h"
#include "pr/float16.h"
#include "pr/span.h"
#include "pr/texture.h"
#include "pr/vec.h"

#include "draw/src/draw_bounds.h"
#include "draw/src/draw_filter.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// Maps the straight color `in` by `matrix` into `out`.
void apply(const PrAffine4& matrix, const float in[4], float out[4]) {
    for (int row = 0; row < 4; ++row) {
        out[row] = matrix.m[row][4];
        for (int column = 0; column < 4; ++column)
            out[row] += matrix.m[row][column] * in[column];
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a filter builder numbers its nodes in order") {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode blur{};
    blur.kind = PrDrawFilterKind_Blur;
    blur.inputs[0] = PrDrawFilterInput_SourceAlpha;
    blur.blur.sigma = PrVec2{2, 2};
    CHECK(prDrawFilterBuilderAdd(builder, &blur) == 0);
    PrDrawFilterNode offset{};
    offset.kind = PrDrawFilterKind_Offset;
    offset.inputs[0] = 0;
    offset.offset = PrVec2{3, 4};
    CHECK(prDrawFilterBuilderAdd(builder, &offset) == 1);
    const PrDrawFilter* filter = nullptr;
    filter = prDrawFilterCreate(builder);
    CHECK(prDrawFilterNodeCount(filter) == 2);
    // The blur reads on every side, and the offset moves what it reads to the left and up.
    PrRect outset = filter->outset;
    float reach = prDrawBlurReach(2);
    CHECK(outset.left == doctest::Approx(-reach - 3));
    CHECK(outset.top == doctest::Approx(-reach - 4));
    CHECK(outset.right == doctest::Approx(reach));
    CHECK(outset.bottom == doctest::Approx(reach));
    prDrawFilterRelease(filter);
    // Octaves beyond those that add anything visible are dropped.
    PrDrawFilterNode noise{};
    noise.kind = PrDrawFilterKind_Turbulence;
    noise.turbulence.baseFrequency = PrVec2{0.1f, 0.1f};
    noise.turbulence.octaves = 1000;
    prDrawFilterBuilderAdd(builder, &noise);
    filter = prDrawFilterCreate(builder);
    CHECK(prDrawFilterNodes(filter)[0].turbulence.octaves == 16);
    prDrawFilterRelease(filter);
    prDrawFilterBuilderDestroy(builder);
}

TEST_CASE("a filter composes a chain of color transforms where that changes no result") {
    auto matrixNode = [](PrDrawFilterInput input, PrAffine4 m, PrColorSpace space = PrColorSpace_Srgb) {
        PrDrawFilterNode n{};
        n.kind = PrDrawFilterKind_ColorMatrix;
        n.space = space;
        n.inputs[0] = input;
        n.matrix = m;
        return n;
    };
    auto opacityNode = [](PrDrawFilterInput input, float amount) {
        PrDrawFilterNode n{};
        n.kind = PrDrawFilterKind_ComponentTransfer;
        n.inputs[0] = input;
        n.transfer[PrDrawChannel_A] = PrDrawTransfer{.kind = PrDrawTransferKind_Linear, .slope = amount};
        return n;
    };
    // Grayscale at half strength keeps every color within [0, 1], and opacity keeps transparency.
    PrAffine4 gray{};
    for (uint32_t r = 0; r < 3; ++r) {
        for (uint32_t c = 0; c < 3; ++c)
            gray.m[r][c] = 0.5f * (c == 0 ? 0.2126f : c == 1 ? 0.7152f : 0.0722f) + (r == c ? 0.5f : 0);
    }
    gray.m[3][3] = 1;
    auto build = [](Span<const PrDrawFilterNode> nodes) {
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        for (const PrDrawFilterNode& n : nodes)
            prDrawFilterBuilderAdd(builder, &n);
        const PrDrawFilter* filter = prDrawFilterCreate(builder);
        prDrawFilterBuilderDestroy(builder);
        return filter;
    };
    const PrDrawFilterNode chain[] = {matrixNode(PrDrawFilterInput_Source, gray), opacityNode(0, 0.25f)};
    const PrDrawFilter* filter = build(chain);
    REQUIRE(prDrawFilterNodeCount(filter) == 1);
    const PrDrawFilterNode& one = prDrawFilterNodes(filter)[0];
    CHECK(one.kind == PrDrawFilterKind_ColorMatrix);
    CHECK(one.inputs[0] == PrDrawFilterInput_Source);
    CHECK(one.matrix.m[0][0] == doctest::Approx(gray.m[0][0]));
    CHECK(one.matrix.m[3][3] == doctest::Approx(0.25f));
    prDrawFilterRelease(filter);
    // Saturation past 1 takes colors out of [0, 1], whose clamp the composition would skip.
    const PrDrawFilterNode saturated[] = {
        matrixNode(PrDrawFilterInput_Source, prDrawColorMatrixSaturate(2)), matrixNode(0, gray),
    };
    filter = build(saturated);
    CHECK(prDrawFilterNodeCount(filter) == 2);
    prDrawFilterRelease(filter);
    // An alpha that a color sets would show the color that the first node's transparent result loses.
    PrAffine4 opaque = gray;
    opaque.m[3][4] = 0.5f;
    const PrDrawFilterNode revealing[] = {matrixNode(PrDrawFilterInput_Source, gray), matrixNode(0, opaque)};
    filter = build(revealing);
    CHECK(prDrawFilterNodeCount(filter) == 2);
    prDrawFilterRelease(filter);
    // Nodes in different spaces, and a node that another also reads, stay apart.
    const PrDrawFilterNode spaces[] = {
        matrixNode(PrDrawFilterInput_Source, gray), matrixNode(0, gray, PrColorSpace_SrgbLinear),
    };
    filter = build(spaces);
    CHECK(prDrawFilterNodeCount(filter) == 2);
    prDrawFilterRelease(filter);
    PrDrawFilterNode merge{};
    merge.kind = PrDrawFilterKind_Composite;
    merge.inputs[0] = 1;
    merge.inputs[1] = 0;
    const PrDrawFilterNode shared[] = {matrixNode(PrDrawFilterInput_Source, gray), opacityNode(0, 0.5f), merge};
    filter = build(shared);
    CHECK(prDrawFilterNodeCount(filter) == 3);
    prDrawFilterRelease(filter);
}

TEST_CASE("a filter keeps transparency where each node's result is transparent where the inputs it needs are") {
    auto node = [](PrDrawFilterKind kind, PrDrawFilterInput a = PrDrawFilterInput_Source,
            PrDrawFilterInput b = PrDrawFilterInput_Source) {
        PrDrawFilterNode n{};
        n.kind = kind;
        n.inputs[0] = a;
        n.inputs[1] = b;
        return n;
    };
    auto keeps = [](Span<const PrDrawFilterNode> nodes) {
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        for (const PrDrawFilterNode& n : nodes)
            prDrawFilterBuilderAdd(builder, &n);
        const PrDrawFilter* filter = prDrawFilterCreate(builder);
        prDrawFilterBuilderDestroy(builder);
        bool answer = filter->keepsTransparency;
        prDrawFilterRelease(filter);
        return answer;
    };
    PrDrawFilterNode shadow = node(PrDrawFilterKind_Shadow);
    shadow.shadow = PrDrawFilterShadow{.offset = {3, 4}, .sigma = {2, 2}, .color = PR_COLOR16(0, 0, 0, 0.5f)};
    CHECK(keeps(Span<const PrDrawFilterNode>(&shadow, 1)));
    PrDrawFilterNode blur = node(PrDrawFilterKind_Blur);
    blur.blur.sigma = PrVec2{2, 2};
    CHECK(keeps(Span<const PrDrawFilterNode>(&blur, 1)));
    // A blur that wraps reads the far side of its input's region.
    blur.blur.edge = PrImageEdgeMode_Wrap;
    CHECK(!keeps(Span<const PrDrawFilterNode>(&blur, 1)));
    // Opacity keeps it, and an alpha that a matrix or a transfer sets from nothing does not.
    PrDrawFilterNode matrix = node(PrDrawFilterKind_ColorMatrix);
    matrix.matrix.m[3][3] = 0.5f;
    CHECK(keeps(Span<const PrDrawFilterNode>(&matrix, 1)));
    matrix.matrix.m[3][4] = 0.1f;
    CHECK(!keeps(Span<const PrDrawFilterNode>(&matrix, 1)));
    PrDrawFilterNode transfer = node(PrDrawFilterKind_ComponentTransfer);
    transfer.transfer[PrDrawChannel_A] = PrDrawTransfer{.kind = PrDrawTransferKind_Gamma, .amplitude = 1, .exponent = 2};
    CHECK(keeps(Span<const PrDrawFilterNode>(&transfer, 1)));
    transfer.transfer[PrDrawChannel_A].exponent = 0;
    CHECK(!keeps(Span<const PrDrawFilterNode>(&transfer, 1)));
    // A flood is clear only without alpha, and source-in of the contents over a flood is clear where they are.
    PrDrawFilterNode flood = node(PrDrawFilterKind_Flood);
    flood.flood = PR_COLOR16(1, 0, 0, 1);
    CHECK(!keeps(Span<const PrDrawFilterNode>(&flood, 1)));
    PrDrawFilterNode in = node(PrDrawFilterKind_Composite, 0, PrDrawFilterInput_Source);
    in.composite = PrDrawComposite_SourceIn;
    const PrDrawFilterNode floodIn[] = {flood, in};
    CHECK(keeps(floodIn));
    PrDrawFilterNode over = in;
    over.composite = PrDrawComposite_SourceOver;
    const PrDrawFilterNode floodOver[] = {flood, over};
    CHECK(!keeps(floodOver));
    // Arithmetic with a constant term, the backdrop, and generators do not keep it.
    PrDrawFilterNode arithmetic = node(PrDrawFilterKind_Arithmetic);
    arithmetic.k[1] = 1;
    CHECK(keeps(Span<const PrDrawFilterNode>(&arithmetic, 1)));
    arithmetic.k[3] = 0.1f;
    CHECK(!keeps(Span<const PrDrawFilterNode>(&arithmetic, 1)));
    PrDrawFilterNode backdrop = node(PrDrawFilterKind_Offset, PrDrawFilterInput_Backdrop);
    CHECK(!keeps(Span<const PrDrawFilterNode>(&backdrop, 1)));
    PrDrawFilterNode noise = node(PrDrawFilterKind_Turbulence);
    noise.turbulence.baseFrequency = PrVec2{0.1f, 0.1f};
    noise.turbulence.octaves = 1;
    CHECK(!keeps(Span<const PrDrawFilterNode>(&noise, 1)));
}

TEST_CASE("a filter node clamps negative sizes and produces nothing for parameters that are not finite") {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode blur{};
    blur.kind = PrDrawFilterKind_Blur;
    blur.inputs[0] = PrDrawFilterInput_Source;
    blur.blur.sigma = PrVec2{-1, 2};
    prDrawFilterBuilderAdd(builder, &blur);
    PrDrawFilterNode shadow{};
    shadow.kind = PrDrawFilterKind_Shadow;
    shadow.inputs[0] = PrDrawFilterInput_Source;
    shadow.region = PrRect{0, 0, 10, 10};
    shadow.shadow.sigma = PrVec2{kPrF32Infinity, 1};
    prDrawFilterBuilderAdd(builder, &shadow);
    PrDrawFilterNode morphology{};
    morphology.kind = PrDrawFilterKind_Morphology;
    morphology.inputs[0] = PrDrawFilterInput_Source;
    morphology.morphology.radius = PrVec2{1, kPrF32Nan};
    prDrawFilterBuilderAdd(builder, &morphology);
    PrDrawFilterNode offset{};
    offset.kind = PrDrawFilterKind_Offset;
    offset.inputs[0] = PrDrawFilterInput_Source;
    offset.offset = PrVec2{kPrF32Infinity, 0};
    prDrawFilterBuilderAdd(builder, &offset);
    // A merge of every node keeps them in the graph.
    const PrDrawFilterInput all[4] = {0, 1, 2, 3};
    PrDrawFilterNode merge{};
    merge.kind = PrDrawFilterKind_Merge;
    merge.merge = PrDrawFilterMerge{all, 4};
    prDrawFilterBuilderAdd(builder, &merge);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    const PrDrawFilterNode* nodes = prDrawFilterNodes(filter);
    CHECK(nodes[0].kind == PrDrawFilterKind_Blur);
    CHECK(nodes[0].blur.sigma.x == 0.0f);
    CHECK(nodes[0].blur.sigma.y == 2.0f);
    for (uint32_t i = 1; i < 4; ++i) {
        CHECK(nodes[i].kind == PrDrawFilterKind_Flood);
        CHECK(prFloat16ToFloat(nodes[i].flood.a) == 0.0f);
    }
    CHECK(nodes[1].region.right == 10.0f);
    PrRect outset = filter->outset;
    CHECK(prF32IsFinite(outset.left));
    CHECK(prF32IsFinite(outset.right));
    prDrawFilterRelease(filter);
    prDrawFilterBuilderDestroy(builder);
}

TEST_CASE("a convolution's default divisor is its kernel's sum, and 1 for a kernel that sums to zero within rounding") {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    const float blur[3] = {0.1f, 0.1f, 0.1f};
    const float edges[9] = {0.1f, 0.1f, 0.1f, 0.1f, 0.1f, 0.1f, 0.1f, 0.1f, -0.8f};
    PrDrawFilterNode convolve{};
    convolve.kind = PrDrawFilterKind_Convolution;
    convolve.inputs[0] = PrDrawFilterInput_Source;
    convolve.convolution = PrDrawFilterConvolution{.kernel = blur, .extent = PrUVec2{3, 1}};
    prDrawFilterBuilderAdd(builder, &convolve);
    convolve.convolution = PrDrawFilterConvolution{.kernel = edges, .extent = PrUVec2{3, 3}};
    prDrawFilterBuilderAdd(builder, &convolve);
    convolve.convolution.divisor = 2;
    prDrawFilterBuilderAdd(builder, &convolve);
    const PrDrawFilterInput all[3] = {0, 1, 2};
    PrDrawFilterNode merge{.kind = PrDrawFilterKind_Merge};
    merge.merge = PrDrawFilterMerge{all, 3};
    prDrawFilterBuilderAdd(builder, &merge);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    const PrDrawFilterNode* nodes = prDrawFilterNodes(filter);
    CHECK(nodes[0].convolution.divisor == doctest::Approx(0.3f));
    CHECK(nodes[1].convolution.divisor == 1.0f);
    CHECK(nodes[2].convolution.divisor == 2.0f);
    prDrawFilterRelease(filter);
    prDrawFilterBuilderDestroy(builder);
}

TEST_CASE("a filter leaves out the nodes that change nothing, and a filter of no change has no nodes") {
    auto build = [](Span<const PrDrawFilterNode> nodes) {
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        for (const PrDrawFilterNode& n : nodes)
            prDrawFilterBuilderAdd(builder, &n);
        const PrDrawFilter* filter = prDrawFilterCreate(builder);
        prDrawFilterBuilderDestroy(builder);
        return filter;
    };
    PrDrawFilterNode still{.kind = PrDrawFilterKind_Offset, .inputs = {PrDrawFilterInput_Source}};
    PrDrawFilterNode sharp{.kind = PrDrawFilterKind_Blur, .inputs = {0}};
    PrDrawFilterNode same{.kind = PrDrawFilterKind_ComponentTransfer, .inputs = {1}};
    same.transfer[PrDrawChannel_A] = PrDrawTransfer{.kind = PrDrawTransferKind_Linear, .slope = 1};
    const PrDrawFilterNode nothing[] = {still, sharp, same};
    const PrDrawFilter* filter = build(nothing);
    CHECK(prDrawFilterNodeCount(filter) == 0);
    CHECK(filter->keepsTransparency);
    CHECK(filter->outset.right == 0.0f);
    prDrawFilterRelease(filter);
    // A blur after the nodes that change nothing reads the contents, and a transfer of a linear function is a matrix.
    PrDrawFilterNode blur{.kind = PrDrawFilterKind_Blur, .inputs = {2}};
    blur.blur.sigma = PrVec2{2, 2};
    PrDrawFilterNode half = same;
    half.inputs[0] = 3;
    half.transfer[PrDrawChannel_A].slope = 0.5f;
    const PrDrawFilterNode blurred[] = {still, sharp, same, blur, half};
    filter = build(blurred);
    REQUIRE(prDrawFilterNodeCount(filter) == 2);
    CHECK(prDrawFilterNodes(filter)[0].kind == PrDrawFilterKind_Blur);
    CHECK(prDrawFilterNodes(filter)[0].inputs[0] == PrDrawFilterInput_Source);
    CHECK(prDrawFilterNodes(filter)[1].kind == PrDrawFilterKind_ColorMatrix);
    CHECK(prDrawFilterNodes(filter)[1].matrix.m[3][3] == 0.5f);
    prDrawFilterRelease(filter);
    // An offset of zero that crops to a region narrower than its input's stays, and so does one of the contents' alpha.
    PrDrawFilterNode cropped = still;
    cropped.region = PrRect{0, 0, 10, 10};
    filter = build(Span<const PrDrawFilterNode>(&cropped, 1));
    CHECK(prDrawFilterNodeCount(filter) == 1);
    prDrawFilterRelease(filter);
    PrDrawFilterNode alpha = still;
    alpha.inputs[0] = PrDrawFilterInput_SourceAlpha;
    filter = build(Span<const PrDrawFilterNode>(&alpha, 1));
    CHECK(prDrawFilterNodeCount(filter) == 1);
    prDrawFilterRelease(filter);
}

TEST_CASE("a filter's outset is its longest path, on each side") {
    // Two shadows that move apart, merged: each side reads as far as the one that moves away from it.
    PrDrawFilterNode right{.kind = PrDrawFilterKind_Shadow, .inputs = {PrDrawFilterInput_Source}};
    right.shadow = PrDrawFilterShadow{.offset = {20, 0}, .spread = 2, .color = PR_COLOR16(0, 0, 0, 1)};
    PrDrawFilterNode left = right;
    left.shadow.offset = PrVec2{-5, 0};
    const PrDrawFilterInput both[2] = {0, 1};
    PrDrawFilterNode merge{.kind = PrDrawFilterKind_Merge};
    merge.merge = PrDrawFilterMerge{both, 2};
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    prDrawFilterBuilderAdd(builder, &right);
    prDrawFilterBuilderAdd(builder, &left);
    prDrawFilterBuilderAdd(builder, &merge);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    PrRect outset = filter->outset;
    CHECK(outset.left == doctest::Approx(-22));
    CHECK(outset.right == doctest::Approx(7));
    CHECK(outset.top == doctest::Approx(-2));
    CHECK(outset.bottom == doctest::Approx(2));
    prDrawFilterRelease(filter);
}

TEST_CASE("color matrices saturate, rotate hues and move luminance to alpha, keeping gray and alpha as they are") {
    const float gray[4] = {0.5f, 0.5f, 0.5f, 0.75f};
    const float red[4] = {1, 0, 0, 1};
    float out[4];
    const PrAffine4 matrices[] = {prDrawColorMatrixSaturate(0.3f), prDrawColorMatrixHueRotate(1)};
    for (const PrAffine4& matrix : matrices) {
        apply(matrix, gray, out);
        for (int channel = 0; channel < 3; ++channel)
            CHECK(out[channel] == doctest::Approx(0.5f));
        CHECK(out[3] == doctest::Approx(0.75f));
    }
    apply(prDrawColorMatrixSaturate(0), red, out);
    CHECK(out[0] == doctest::Approx(0.2126f));
    CHECK(out[1] == doctest::Approx(0.2126f));
    apply(prDrawColorMatrixSaturate(1), red, out);
    CHECK(out[0] == doctest::Approx(1));
    CHECK(out[1] == doctest::Approx(0).epsilon(0.0001));
    apply(prDrawColorMatrixHueRotate(0), red, out);
    CHECK(out[0] == doctest::Approx(1));
    CHECK(out[2] == doctest::Approx(0).epsilon(0.0001));
    apply(prDrawColorMatrixLuminanceToAlpha(), red, out);
    CHECK(out[0] == 0);
    CHECK(out[3] == doctest::Approx(0.2126f));
}

TEST_CASE("a filter holds the textures that its images draw") {
    PrTextureView view{.texture = PrGpuTexture{7}, .extent = {1, 1}};
    PrTexture* texture = prTextureCreate(nullptr, &view, 0);
    PrDrawFilterNode node{.kind = PrDrawFilterKind_Image};
    node.image = PrDrawFilterImage{.source = prDrawSourceTexture(texture, PrRect{0, 0, 1, 1}, 0), .rect = {0, 0, 4, 4}};
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    prDrawFilterBuilderAdd(builder, &node);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    CHECK(prTextureReferences(texture) == 2);
    prDrawFilterRelease(filter);
    CHECK(prTextureReferences(texture) == 1);
    prTextureRelease(texture);
}

TEST_CASE("a backdrop or a flood without a region produces output over the layer's bounds") {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode blur{};
    blur.kind = PrDrawFilterKind_Blur;
    blur.inputs[0] = PrDrawFilterInput_Source;
    blur.blur.sigma = PrVec2{1, 1};
    prDrawFilterBuilderAdd(builder, &blur);
    const PrDrawFilter* backdrop = prDrawFilterCreate(builder);
    PrDrawFilterNode flood{};
    flood.kind = PrDrawFilterKind_Flood;
    flood.flood = prColor16FromColor(PrColor{1, 0, 0, 1});
    prDrawFilterBuilderAdd(builder, &flood);
    const PrDrawFilter* filled = prDrawFilterCreate(builder);
    PrDrawLayer layer = prDrawLayerDefault();
    layer.bounds = PrRect{10, 20, 30, 40};
    layer.backdrop = backdrop;
    PrRect area{};
    REQUIRE(prDrawLayerResultArea(&layer, &area));
    // The backdrop reads past the bounds, but draws within them.
    CHECK(area.left == 10);
    CHECK(area.bottom == 40);
    layer.backdrop = nullptr;
    layer.filter = filled;
    REQUIRE(prDrawLayerResultArea(&layer, &area));
    CHECK(area.left == 10);
    CHECK(area.right == 30);
    // Without bounds, the result may draw anywhere.
    layer.bounds = PrRect{};
    CHECK(!prDrawLayerResultArea(&layer, &area));
    prDrawFilterRelease(backdrop);
    prDrawFilterRelease(filled);
    prDrawFilterBuilderDestroy(builder);
}

TEST_CASE("a filter's result area is its contents spread the way it moves them, or its region if it makes color") {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode offset{};
    offset.kind = PrDrawFilterKind_Offset;
    offset.inputs[0] = PrDrawFilterInput_Source;
    offset.offset = PrVec2{5, -3};
    prDrawFilterBuilderAdd(builder, &offset);
    const PrDrawFilter* moved = prDrawFilterCreate(builder);
    PrRect area{};
    // Moved right and up, the result reaches right and up of the contents, though the graph reads left and down.
    REQUIRE(prDrawFilterResultArea(moved, PrRect{0, 0, 10, 10}, &area));
    CHECK(area.left == 0);
    CHECK(area.top == -3);
    CHECK(area.right == 15);
    CHECK(area.bottom == 10);
    // Contents whose bounds are not known leave the result anywhere.
    CHECK(!prDrawFilterResultArea(moved, PrRect{}, &area));
    CHECK(!prDrawFilterReadsBackdrop(moved));

    prDrawFilterBuilderSetRegion(builder, PrRect{0, 0, 12, 12});
    prDrawFilterBuilderAdd(builder, &offset);
    const PrDrawFilter* cut = prDrawFilterCreate(builder);
    REQUIRE(prDrawFilterResultArea(cut, PrRect{0, 0, 10, 10}, &area));
    CHECK(area.top == 0);
    CHECK(area.right == 12);

    // A flood makes color from nothing: it covers its region, or the contents' bounds without one.
    PrDrawFilterNode flood{};
    flood.kind = PrDrawFilterKind_Flood;
    flood.flood = prColor16FromColor(PrColor{1, 0, 0, 1});
    prDrawFilterBuilderAdd(builder, &flood);
    const PrDrawFilter* filled = prDrawFilterCreate(builder);
    REQUIRE(prDrawFilterResultArea(filled, PrRect{0, 0, 10, 10}, &area));
    CHECK(area.right == 10);
    CHECK(!prDrawFilterResultArea(filled, PrRect{}, &area));
    prDrawFilterBuilderSetRegion(builder, PrRect{-20, -20, 40, 40});
    prDrawFilterBuilderAdd(builder, &flood);
    const PrDrawFilter* regioned = prDrawFilterCreate(builder);
    REQUIRE(prDrawFilterResultArea(regioned, PrRect{}, &area));
    CHECK(area.left == -20);
    CHECK(area.right == 40);

    // A graph that reads the backdrop says so.
    PrDrawFilterNode beneath = offset;
    beneath.inputs[0] = PrDrawFilterInput_Backdrop;
    prDrawFilterBuilderAdd(builder, &beneath);
    const PrDrawFilter* backdrop = prDrawFilterCreate(builder);
    CHECK(prDrawFilterReadsBackdrop(backdrop));

    prDrawFilterRelease(moved);
    prDrawFilterRelease(cut);
    prDrawFilterRelease(filled);
    prDrawFilterRelease(regioned);
    prDrawFilterRelease(backdrop);
    prDrawFilterBuilderDestroy(builder);
}
