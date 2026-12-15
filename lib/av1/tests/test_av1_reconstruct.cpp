// AV1's prediction and reconstruction: the inverse transforms against the bases that they compute, the 2D transform's
// scaling and its lossless round trip, the intra prediction modes from edges, and the reconstruction of a transform
// block in a frame, with its flips and its quantizer matrix.

#include "pr/float.h"
#include "pr/min_max.h"
#include "pr/span.h"

#include "av1/src/av1_frame.h"
#include "av1/src/av1_intra.h"
#include "av1/src/av1_reconstruct.h"
#include "av1/src/av1_transform.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

constexpr double kPi = 3.14159265358979323846;

// The 1D inverse transforms that the tests compare with their bases.
enum {
    Transform_Dct,
    Transform_Adst,
};
typedef uint8_t Transform;

// Returns entry n of the inverse transform of length 2^log2Length whose only coefficient is entry k, of `value`: the
// basis that the transform computes in integers, at the scale that keeps a coefficient's magnitude (AV1 7.13.2).
double basis(Transform transform, uint32_t log2Length, uint32_t k, uint32_t n, double value) {
    const double length = double(1u << log2Length);
    if (transform == Transform_Dct) {
        const double weight = k == 0 ? 1 / prF64Sqrt(2) : 1;
        return value * weight * prF64Cos(kPi * double(2 * n + 1) * double(k) / (2 * length));
    }
    if (log2Length == 2)
        return value * 2 * prF64Sqrt(2) / 3 * prF64Sin(kPi * double(n + 1) * double(2 * k + 1) / 9);
    return value * prF64Sin(kPi * double(2 * n + 1) * double(2 * k + 1) / (4 * length));
}

// Checks each impulse's inverse transform against the basis, to within the rounding of the transform's steps.
void checkBases(Transform transform, uint32_t log2Length) {
    const uint32_t length = 1u << log2Length;
    const double value = 1024;
    for (uint32_t k = 0; k < length; ++k) {
        int32_t t[64] = {};
        t[k] = int32_t(value);
        if (transform == Transform_Dct)
            av1InverseDct(t, 1, log2Length, 16);
        else
            av1InverseAdst(t, 1, log2Length, 16);
        for (uint32_t n = 0; n < length; ++n) {
            CAPTURE(log2Length);
            CAPTURE(k);
            CAPTURE(n);
            CHECK(prF64Abs(double(t[n]) - basis(transform, log2Length, k, n, value)) <= double(log2Length));
        }
    }
}

// The forward Walsh-Hadamard transform of 4 entries: the inverse of each step of av1InverseWalshHadamard's lifting, in
// reverse order, with no shift.
void forwardWalshHadamard(int32_t* t, size_t stride) {
    int32_t a = t[0];
    int32_t b = t[stride];
    int32_t c = t[2 * stride];
    int32_t d = t[3 * stride];
    d -= c;
    a += b;
    const int32_t e = (a - d) >> 1;
    b = e - b;
    c = e - c;
    a -= c;
    d += b;
    t[0] = a;
    t[stride] = c;
    t[2 * stride] = d;
    t[3 * stride] = b;
}

// A frame of one 8-bit plane of 64x64 samples, all `value`.
struct TestFrame {
    Av1Budget budget = {.limit = 1u << 20};
    Av1FrameBuffer frame = {};
    PrAv1SequenceHeader sequence = {};
    PrAv1FrameHeader header = {};
    Av1Reconstructor reconstructor = {};

    explicit TestFrame(uint8_t value) {
        REQUIRE(av1FrameAllocate(frame, 64, 64, {.planeCount = 1, .sampleBytes = 1}, budget) == PrStatus_Ok);
        sequence.color.bitDepth = 8;
        sequence.color.planeCount = 1;
        sequence.color.monochrome = true;
        sequence.enableIntraEdgeFilter = true;
        header.frameWidth = 64;
        header.frameHeight = 64;
        header.upscaledWidth = 64;
        header.miCols = 16;
        header.miRows = 16;
        reconstructor = {.frame = &frame, .sequence = &sequence, .header = &header};
        for (uint32_t y = 0; y < 64; ++y) {
            for (uint32_t x = 0; x < 64; ++x)
                sample(x, y) = value;
        }
    }

    ~TestFrame() {
        av1FrameFree(frame, budget);
    }

    uint8_t& sample(uint32_t x, uint32_t y) {
        return frame.planes[0].bytes[size_t(y) * frame.planes[0].stride + x];
    }
};

// The coefficients of a 4x4 luma transform block, dequantized with steps of 8 and no quantizer matrix.
struct Dequantized {
    int32_t values[16];
};

Dequantized dequantize(const int32_t (&coefficients)[16], Av1TxType txType) {
    const Av1Dequantization dequantization = av1Dequantization(Av1TxSize_4x4, txType, 0, 8, 8, 15, 8);
    Dequantized out = {};
    for (uint32_t i = 0; i < 16; ++i) {
        const int32_t coefficient = coefficients[i];
        out.values[i] = av1Dequantize(dequantization, i, uint32_t(coefficient < 0 ? -coefficient : coefficient),
            coefficient < 0);
    }
    return out;
}

// A 4x4 luma transform block at the frame's origin with `coefficients`.
Av1TransformBlock blockOf(Av1TxType txType, const Dequantized& coefficients) {
    return Av1TransformBlock{.txSize = Av1TxSize_4x4, .txType = txType, .coefficients = coefficients.values, .eob = 1};
}

// The edges of a prediction whose samples above are `above`, whose samples to the left are `left`, and whose sample
// above and to the left is `corner`.
Av1IntraEdges edgesOf(uint16_t above, uint16_t left, uint16_t corner) {
    Av1IntraEdges edges = {};
    for (uint32_t i = 0; i < 2 * 64; ++i) {
        edges.above[kAv1IntraEdgeOrigin + i] = above;
        edges.left[kAv1IntraEdgeOrigin + i] = left;
    }
    edges.above[kAv1IntraEdgeOrigin - 1] = corner;
    edges.left[kAv1IntraEdgeOrigin - 1] = corner;
    return edges;
}

Av1IntraPredictor predictorOf(Av1PredictionMode mode, uint8_t log2Width, uint8_t log2Height) {
    return Av1IntraPredictor{
        .mode = mode,
        .log2Width = log2Width,
        .log2Height = log2Height,
        .bitDepth = 8,
        .haveLeft = true,
        .haveAbove = true,
        .edgeFilter = true,
        .aboveExtent = 64,
        .leftExtent = 64,
    };
}

// The 2D inverse transform process of a DCT_DCT block (AV1 7.13.3), one row and then one column at a time, through the
// 1D transforms: the reference that av1InverseTransform's shortcuts must match. The 1D transforms of a reference 2D
// transform, by how they are named in a transform type.
enum {
    ReferenceKind_Dct,
    ReferenceKind_Adst,
    ReferenceKind_Identity,
};
typedef uint8_t ReferenceKind;

// The 1D transform of `kind` on `t`, of 2^n entries, with the range `range`.
void referenceTransform1d(ReferenceKind kind, int32_t* t, uint32_t n, uint32_t range) {
    if (kind == ReferenceKind_Dct)
        av1InverseDct(t, 1, n, range);
    else if (kind == ReferenceKind_Adst)
        av1InverseAdst(t, 1, n, range);
    else
        av1InverseIdentity(t, 1, n, range);
}

// The 2D inverse transform process (AV1 7.13.3) of `coefficients`, with the 1D transforms `rows` of the rows and
// `columns` of the columns, a row and a column at a time through the 1D functions: the residual, before it saturates to
// 16 bits. A flipped ADST is its ADST, as av1InverseTransform's residual is, which the reconstruction flips.
void referenceTransform(const int32_t* coefficients, Av1TxSize txSize, ReferenceKind rows, ReferenceKind columns,
        uint32_t bitDepth, int32_t* residual) {
    const uint32_t log2W = kAv1TxWidthLog2[txSize];
    const uint32_t log2H = kAv1TxHeightLog2[txSize];
    const uint32_t w = 1u << log2W;
    const uint32_t h = 1u << log2H;
    const uint32_t tw = min(32u, w);
    const uint32_t rowRange = bitDepth + 8;
    const uint32_t colRange = max(bitDepth + 6, 16u);
    const auto round2 = [](int64_t value, uint32_t bits) {
        return bits == 0 ? int32_t(value) : int32_t((value + (int64_t(1) << (bits - 1))) >> bits);
    };
    const int64_t colLow = -(int64_t(1) << (colRange - 1));
    const int64_t colHigh = (int64_t(1) << (colRange - 1)) - 1;
    for (uint32_t i = 0; i < h; ++i) {
        int32_t t[64] = {};
        for (uint32_t j = 0; j < w; ++j) {
            t[j] = i < 32 && j < 32 ? coefficients[i * tw + j] : 0;
            if (log2W == log2H + 1 || log2H == log2W + 1)
                t[j] = round2(int64_t(t[j]) * 2896, 12);
        }
        referenceTransform1d(rows, t, log2W, rowRange);
        for (uint32_t j = 0; j < w; ++j)
            residual[i * w + j] = int32_t(clamp(int64_t(round2(t[j], kAv1TransformRowShift[txSize])), colLow, colHigh));
    }
    for (uint32_t j = 0; j < w; ++j) {
        int32_t t[64];
        for (uint32_t i = 0; i < h; ++i)
            t[i] = residual[i * w + j];
        referenceTransform1d(columns, t, log2H, colRange);
        for (uint32_t i = 0; i < h; ++i)
            residual[i * w + j] = round2(t[i], 4);
    }
}

void referenceDctDct(const int32_t* coefficients, Av1TxSize txSize, uint32_t bitDepth, int32_t* residual) {
    referenceTransform(coefficients, txSize, ReferenceKind_Dct, ReferenceKind_Dct, bitDepth, residual);
}

// Returns the reference's residual saturated to 16 bits, as av1InverseTransform writes it.
void saturate16(const int32_t* values, size_t count, int16_t* out) {
    for (size_t i = 0; i < count; ++i)
        out[i] = int16_t(clamp(values[i], int32_t(INT16_MIN), int32_t(INT16_MAX)));
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the inverse DCT and ADST compute their bases, to within their rounding") {
    for (uint32_t n = 2; n <= 6; ++n)
        checkBases(Transform_Dct, n);
    for (uint32_t n = 2; n <= 4; ++n)
        checkBases(Transform_Adst, n);
}

TEST_CASE("the inverse identity transforms scale by their length's factor") {
    const int32_t expected[4] = {1414, 2000, 2829, 4000};
    for (uint32_t n = 2; n <= 5; ++n) {
        int32_t t[32];
        for (int32_t& entry : t)
            entry = 1000;
        av1InverseIdentity(t, 1, n, 16);
        CHECK(t[0] == expected[n - 2]);
        CHECK(t[(1u << n) - 1] == expected[n - 2]);
    }
}

TEST_CASE("a Hadamard rotation clamps to the transform's range") {
    int32_t t[4] = {30000, 30000, 0, 0};
    av1InverseDct(t, 1, 2, 16);
    // The first Hadamard rotation adds 21211 and 27715, which clamps to 16 bits.
    CHECK(t[0] == 32767);
}

TEST_CASE("the 1D transforms run on each of several arrays stored by entry") {
    int32_t single[2][16] = {};
    int32_t interleaved[16 * 2] = {};
    for (uint32_t k = 0; k < 16; ++k) {
        single[0][k] = int32_t(k * 37 % 23) - 11;
        single[1][k] = int32_t(k * 53 % 31) - 15;
        interleaved[k * 2] = single[0][k];
        interleaved[k * 2 + 1] = single[1][k];
    }
    av1InverseAdst(single[0], 1, 4, 16);
    av1InverseAdst(single[1], 1, 4, 16);
    av1InverseAdst(interleaved, 2, 4, 16);
    for (uint32_t k = 0; k < 16; ++k) {
        CHECK(interleaved[k * 2] == single[0][k]);
        CHECK(interleaved[k * 2 + 1] == single[1][k]);
    }
}

TEST_CASE("a DC coefficient inverse transforms to a flat residual of its scaled value") {
    // A 4x4 DCT_DCT block: the rows and the columns each scale by cos(pi / 4), and the columns round off 4 bits.
    int32_t coefficients[16] = {1024};
    int16_t residual[16];
    av1InverseTransform(coefficients, 1, Av1TxSize_4x4, Av1TxType_DctDct, false, 8, residual);
    for (int32_t value : residual)
        CHECK(value == 32);

    // A 64x64 block reads only the top-left 32x32 coefficients, and rounds off 2 bits more in its rows.
    int32_t large[32 * 32] = {4096};
    int16_t wide[64 * 64];
    av1InverseTransform(large, 1, Av1TxSize_64x64, Av1TxType_DctDct, false, 8, wide);
    CHECK(wide[0] == 32);
    CHECK(wide[64 * 64 - 1] == 32);

    // A 2:1 rectangle scales its rows by 1 / sqrt(2) first.
    int32_t rectangle[32] = {1024};
    int16_t residual8x4[32];
    av1InverseTransform(rectangle, 1, Av1TxSize_8x4, Av1TxType_DctDct, false, 8, residual8x4);
    CHECK(residual8x4[0] == 23);
    CHECK(residual8x4[31] == 23);
}

TEST_CASE("a block of DC alone, or of rows of zeros past its last, transforms as the 2D process does") {
    for (uint32_t size = 0; size < kAv1TxSizesAll; ++size) {
        const Av1TxSize txSize = Av1TxSize(size);
        const uint32_t w = kAv1TxWidth[txSize];
        const uint32_t h = kAv1TxHeight[txSize];
        const uint32_t tw = min(32u, w);
        const uint32_t th = min(32u, h);
        const uint32_t depths[] = {8, 10, 12};
        for (const uint32_t bitDepth : depths) {
            // DC from the least to the most that dequantization gives, which the rows' and the columns' ranges clamp.
            const int32_t limit = 1 << (7 + bitDepth);
            const int32_t dcs[] = {-limit, -limit / 3, -1, 1, 77, limit / 5, limit - 1};
            for (const int32_t dc : dcs) {
                CAPTURE(size);
                CAPTURE(bitDepth);
                CAPTURE(dc);
                int32_t coefficients[32 * 32] = {dc};
                int32_t reference[64 * 64];
                int16_t expected[64 * 64];
                int16_t actual[64 * 64];
                referenceDctDct(coefficients, txSize, bitDepth, reference);
                saturate16(reference, w * h, expected);
                av1InverseTransform(coefficients, 1, txSize, Av1TxType_DctDct, false, bitDepth, actual);
                CHECK(Span(actual, w * h) == Span(expected, w * h));
                for (uint32_t i = 0; i < w * h; ++i)
                    CHECK(av1InverseDctOfDc(dc, txSize, bitDepth) == reference[i]);
            }
            // Coefficients in the first rows alone.
            for (uint32_t rows = 1; rows <= th; rows *= 2) {
                CAPTURE(size);
                CAPTURE(bitDepth);
                CAPTURE(rows);
                int32_t coefficients[32 * 32] = {};
                for (uint32_t i = 0; i < rows; ++i) {
                    for (uint32_t j = 0; j < tw; ++j)
                        coefficients[i * tw + j] = int32_t((i * 37 + j * 11) % 201) - 100;
                }
                int32_t reference[64 * 64];
                int16_t expected[64 * 64];
                int16_t actual[64 * 64];
                referenceDctDct(coefficients, txSize, bitDepth, reference);
                saturate16(reference, w * h, expected);
                av1InverseTransform(coefficients, rows, txSize, Av1TxType_DctDct, false, bitDepth, actual);
                CHECK(Span(actual, w * h) == Span(expected, w * h));
            }
        }
    }
}

TEST_CASE("every transform type of each size transforms as the 2D process does") {
    // Each type's column and row transforms, which a flip does not change here.
    struct Type {
        Av1TxType type;
        ReferenceKind columns;
        ReferenceKind rows;
    };
    const Type types[] = {
        {Av1TxType_DctDct, ReferenceKind_Dct, ReferenceKind_Dct},
        {Av1TxType_AdstDct, ReferenceKind_Adst, ReferenceKind_Dct},
        {Av1TxType_DctAdst, ReferenceKind_Dct, ReferenceKind_Adst},
        {Av1TxType_AdstAdst, ReferenceKind_Adst, ReferenceKind_Adst},
        {Av1TxType_FlipadstDct, ReferenceKind_Adst, ReferenceKind_Dct},
        {Av1TxType_DctFlipadst, ReferenceKind_Dct, ReferenceKind_Adst},
        {Av1TxType_Idtx, ReferenceKind_Identity, ReferenceKind_Identity},
        {Av1TxType_VDct, ReferenceKind_Dct, ReferenceKind_Identity},
        {Av1TxType_HDct, ReferenceKind_Identity, ReferenceKind_Dct},
        {Av1TxType_VAdst, ReferenceKind_Adst, ReferenceKind_Identity},
        {Av1TxType_HAdst, ReferenceKind_Identity, ReferenceKind_Adst},
    };
    // An ADST has up to 16 entries and an identity transform up to 32.
    const auto allows = [](ReferenceKind kind, uint32_t entries) {
        return kind == ReferenceKind_Dct || entries <= (kind == ReferenceKind_Adst ? 16u : 32u);
    };
    for (uint32_t size = 0; size < kAv1TxSizesAll; ++size) {
        const Av1TxSize txSize = Av1TxSize(size);
        const uint32_t w = kAv1TxWidth[txSize];
        const uint32_t h = kAv1TxHeight[txSize];
        const uint32_t tw = min(32u, w);
        const uint32_t th = min(32u, h);
        for (const Type& type : types) {
            if (!allows(type.rows, w) || !allows(type.columns, h))
                continue;
            const uint32_t depths[] = {8, 10, 12};
            for (const uint32_t bitDepth : depths) {
                for (uint32_t rows = 1; rows <= th; rows *= 2) {
                    CAPTURE(size);
                    CAPTURE(int(type.type));
                    CAPTURE(bitDepth);
                    CAPTURE(rows);
                    int32_t coefficients[32 * 32] = {};
                    for (uint32_t i = 0; i < rows; ++i) {
                        for (uint32_t j = 0; j < tw; ++j)
                            coefficients[i * tw + j] = int32_t((i * 37 + j * 11 + size * 5) % 201) - 100;
                    }
                    int32_t reference[64 * 64];
                    int16_t expected[64 * 64];
                    int16_t actual[64 * 64];
                    referenceTransform(coefficients, txSize, type.rows, type.columns, bitDepth, reference);
                    saturate16(reference, w * h, expected);
                    av1InverseTransform(coefficients, rows, txSize, type.type, false, bitDepth, actual);
                    CHECK(Span(actual, w * h) == Span(expected, w * h));
                }
            }
        }
    }
}

TEST_CASE("a lossless block's Walsh-Hadamard transform inverts the forward transform exactly") {
    int32_t original[16];
    for (uint32_t i = 0; i < 16; ++i)
        original[i] = int32_t(i * 29 % 17) - 8;
    // The forward transform of the columns, then of the rows, which the inverse's rows shift right by 2.
    int32_t coefficients[16];
    for (uint32_t i = 0; i < 16; ++i)
        coefficients[i] = original[i];
    for (uint32_t j = 0; j < 4; ++j)
        forwardWalshHadamard(coefficients + j, 4);
    for (uint32_t i = 0; i < 4; ++i)
        forwardWalshHadamard(coefficients + 4 * i, 1);
    for (int32_t& coefficient : coefficients)
        coefficient *= 4;
    int16_t residual[16];
    av1InverseTransform(coefficients, 4, Av1TxSize_4x4, Av1TxType_DctDct, true, 8, residual);
    for (uint32_t i = 0; i < 16; ++i)
        CHECK(residual[i] == original[i]);
}

TEST_CASE("flat edges predict a flat area in every mode") {
    for (uint32_t mode = Av1PredictionMode_Dc; mode <= Av1PredictionMode_Paeth; ++mode) {
        for (int8_t angleDelta = -3; angleDelta <= 3; ++angleDelta) {
            for (uint8_t log2W = 2; log2W <= 6; ++log2W) {
                const uint8_t log2H = log2W == 2 ? 3 : uint8_t(log2W - 1);
                Av1IntraEdges edges = edgesOf(77, 77, 77);
                Av1IntraPredictor predictor = predictorOf(Av1PredictionMode(mode), log2W, log2H);
                predictor.angleDelta = angleDelta;
                uint16_t out[64 * 64];
                av1IntraPredict(edges, predictor, out, 64);
                CAPTURE(mode);
                CAPTURE(int32_t(angleDelta));
                CAPTURE(log2W);
                for (uint32_t i = 0; i < (1u << log2H); ++i) {
                    for (uint32_t j = 0; j < (1u << log2W); ++j)
                        CHECK(out[i * 64 + j] == 77);
                }
            }
        }
    }
    for (uint32_t filterMode = 0; filterMode < uint32_t(kAv1IntraFilterModes); ++filterMode) {
        Av1IntraEdges edges = edgesOf(200, 200, 200);
        Av1IntraPredictor predictor = predictorOf(Av1PredictionMode_Dc, 4, 3);
        predictor.useFilterIntra = true;
        predictor.filterIntraMode = Av1FilterIntraMode(filterMode);
        uint16_t out[16 * 8];
        av1IntraPredict(edges, predictor, out, 16);
        for (uint16_t value : out)
            CHECK(value == 200);
    }
}

TEST_CASE("the non-directional modes predict from their edges as the specification weights them") {
    uint16_t out[8 * 8];

    // DC averages both edges, or the one that exists, or predicts the middle of the range.
    Av1IntraEdges edges = edgesOf(100, 50, 0);
    Av1IntraPredictor predictor = predictorOf(Av1PredictionMode_Dc, 3, 2);
    av1IntraPredict(edges, predictor, out, 8);
    CHECK(out[0] == 83);
    predictor.haveAbove = false;
    av1IntraPredict(edges, predictor, out, 8);
    CHECK(out[0] == 50);
    predictor.haveLeft = false;
    av1IntraPredict(edges, predictor, out, 8);
    CHECK(out[0] == 128);

    // Paeth picks the edge sample nearest the gradient's estimate.
    edges = edgesOf(100, 50, 100);
    av1IntraPredict(edges, predictorOf(Av1PredictionMode_Paeth, 2, 2), out, 8);
    CHECK(out[0] == 50);
    edges = edgesOf(100, 50, 50);
    av1IntraPredict(edges, predictorOf(Av1PredictionMode_Paeth, 2, 2), out, 8);
    CHECK(out[0] == 100);

    // SMOOTH_V blends from the row above to the bottom-left sample, by the weights 255 of 256 in the first row and 64
    // in the last.
    edges = edgesOf(200, 0, 0);
    edges.left[kAv1IntraEdgeOrigin + 3] = 100;
    av1IntraPredict(edges, predictorOf(Av1PredictionMode_SmoothV, 2, 2), out, 8);
    CHECK(out[0] == 200);
    CHECK(out[3 * 8] == 125);
}

TEST_CASE("V and H predict copies of the row above and the column to the left") {
    Av1IntraEdges edges = edgesOf(0, 0, 0);
    for (uint32_t i = 0; i < 8; ++i) {
        edges.above[kAv1IntraEdgeOrigin + i] = uint16_t(10 + i);
        edges.left[kAv1IntraEdgeOrigin + i] = uint16_t(100 + i);
    }
    uint16_t out[8 * 8];
    av1IntraPredict(edges, predictorOf(Av1PredictionMode_V, 3, 3), out, 8);
    CHECK(out[7 * 8 + 5] == 15);
    av1IntraPredict(edges, predictorOf(Av1PredictionMode_H, 3, 3), out, 8);
    CHECK(out[6 * 8 + 7] == 106);
}

TEST_CASE("a flipped ADST adds its residual mirrored") {
    const int32_t coefficients[16] = {40, -12, 7, 3, 0, 9};
    const Dequantized dequantized = dequantize(coefficients, Av1TxType_AdstAdst);
    TestFrame plain(128);
    av1Reconstruct(plain.reconstructor, blockOf(Av1TxType_AdstAdst, dequantized));
    TestFrame flipped(128);
    av1Reconstruct(flipped.reconstructor, blockOf(Av1TxType_FlipadstFlipadst, dequantized));
    TestFrame horizontal(128);
    av1Reconstruct(horizontal.reconstructor, blockOf(Av1TxType_HFlipadst, dequantized));
    TestFrame horizontalPlain(128);
    av1Reconstruct(horizontalPlain.reconstructor, blockOf(Av1TxType_HAdst, dequantized));
    for (uint32_t y = 0; y < 4; ++y) {
        for (uint32_t x = 0; x < 4; ++x) {
            CHECK(flipped.sample(x, y) == plain.sample(3 - x, 3 - y));
            CHECK(horizontal.sample(x, y) == horizontalPlain.sample(3 - x, y));
        }
    }
}

TEST_CASE("a coefficient dequantizes by its step, its quantizer matrix weight and its transform's size") {
    // The step that the matrix's weight gives, rounded off 5 bits.
    const Av1Dequantization weighted = av1Dequantization(Av1TxSize_4x4, Av1TxType_DctDct, 0, 8, 12, 0, 8);
    const uint8_t* weights = kAv1QuantizerMatrix[0][0] + kAv1QmOffset[Av1TxSize_4x4];
    CHECK(av1Dequantize(weighted, 0, 64, false) == 64 * ((8 * weights[0] + 16) >> 5));
    CHECK(av1Dequantize(weighted, 5, 3, true) == -3 * ((12 * weights[5] + 16) >> 5));
    // An identity transform is never weighted, and level 15 weights nothing.
    const Av1Dequantization identity = av1Dequantization(Av1TxSize_4x4, Av1TxType_Idtx, 0, 8, 12, 0, 8);
    CHECK(av1Dequantize(identity, 5, 3, false) == 36);
    const Av1Dequantization plain = av1Dequantization(Av1TxSize_4x4, Av1TxType_DctDct, 0, 8, 12, 15, 8);
    CHECK(av1Dequantize(plain, 5, 3, false) == 36);
    // A 32x32 transform halves its coefficients, and 64x64 quarters them, rounding toward zero.
    const Av1Dequantization half = av1Dequantization(Av1TxSize_32x32, Av1TxType_DctDct, 0, 8, 12, 15, 8);
    CHECK(av1Dequantize(half, 1, 3, true) == -18);
    const Av1Dequantization quarter = av1Dequantization(Av1TxSize_64x64, Av1TxType_DctDct, 0, 8, 13, 15, 8);
    CHECK(av1Dequantize(quarter, 1, 1, false) == 3);
    // Magnitudes keep 24 bits, and then lie within 1 << (7 + BitDepth), less one if positive.
    CHECK(av1Dequantize(plain, 1, 0xFFFFF, false) == (1 << 15) - 1);
    CHECK(av1Dequantize(plain, 1, 0xFFFFF, true) == -(1 << 15));
    CHECK(av1Dequantize(plain, 1, 0x155556, false) == int32_t((0x155556 * 12) & 0xFFFFFF));
}

TEST_CASE("intra prediction reads the row above from the frame") {
    TestFrame test(0);
    for (uint32_t x = 0; x < 64; ++x)
        test.sample(x, 7) = uint8_t(x);
    const Av1IntraPrediction prediction = {
        .x = 8,
        .y = 8,
        .log2Width = 2,
        .log2Height = 2,
        .mode = Av1PredictionMode_V,
        .haveLeft = true,
        .haveAbove = true,
    };
    av1PredictIntra(test.reconstructor, prediction);
    CHECK(test.sample(8, 8) == 8);
    CHECK(test.sample(11, 11) == 11);
}
