// The vectors of pr/simd.h: each operation of the scalar and the native instruction sets, for each lane type that it
// applies to, against its lanes computed one by one, over lanes at the edges of each type's range.

#include "pr/bit_cast.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/simd.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// Lanes at the edges of each type's range. The floats are finite and not NaN: an operation that would make a NaN, such
// as a square root of a negative lane, is checked on lanes for which it does not, since a NaN's bits differ among the
// instruction sets.
template <typename Lane>
struct Edges;
template <>
struct Edges<uint8_t> {
    static constexpr uint8_t kValues[] = {0, 1, 2, 3, 15, 16, 100, 0x7E, 0x7F, 0x80, 0x81, 200, 0xFE, 0xFF};
};
template <>
struct Edges<int8_t> {
    static constexpr int8_t kValues[] = {0, 1, 2, 3, 15, 16, 100, 126, 127, -128, -127, -56, -2, -1};
};
template <>
struct Edges<uint16_t> {
    static constexpr uint16_t kValues[] = {
        0, 1, 2, 3, 127, 128, 254, 255, 256, 4095, 0x7FFE, 0x7FFF, 0x8000, 0x8001,
        0xFFFE, 0xFFFF,
    };
};
template <>
struct Edges<int16_t> {
    static constexpr int16_t kValues[] = {
        0, 1, 2, 3, 127, 128, 254, 255, 256, 4095, 32766, 32767, -32768, -32767, -2,
        -1,
    };
};
template <>
struct Edges<uint32_t> {
    static constexpr uint32_t kValues[] = {
        0, 1, 2, 3, 255, 0x7FFF, 0x8000, 0xFFFF, 0x10000, 12345678, 0x7FFFFFFE,
        0x7FFFFFFF, 0x80000000u, 0x80000001u, 0xFFFFFFFEu, 0xFFFFFFFFu,
    };
};
template <>
struct Edges<int32_t> {
    static constexpr int32_t kValues[] = {
        0, 1, 2, 3, 255, 0x7FFF, 0x8000, 0xFFFF, 0x10000, 12345678, 0x7FFFFFFE,
        0x7FFFFFFF, INT32_MIN, INT32_MIN + 1, -2, -1,
    };
};
template <>
struct Edges<float> {
    static constexpr float kValues[] = {
        0.0f, -0.0f, 1.0f, -1.0f, 0.5f, -0.5f, 1.5f, 2.5f, -2.5f, 3.75f, 1e10f,
        -1e10f, 1e-10f, 123456.79f, 1e30f, -3.0f,
    };
};

template <typename Lane>
constexpr uint32_t kEdgeCount = countOf(Edges<Lane>::kValues);

// The lanes of a vector of `Lane`.
template <typename Lane>
struct Lanes {
    static constexpr uint32_t kCount = 16 / sizeof(Lane);
    Lane values[kCount];
};

// The lanes of a vector from the edges, starting at `first` and stepping by `step`.
template <typename Lane>
Lanes<Lane> edgesFrom(uint32_t first, uint32_t step) {
    Lanes<Lane> lanes = {};
    for (uint32_t i = 0; i < Lanes<Lane>::kCount; ++i)
        lanes.values[i] = Edges<Lane>::kValues[(first + i * step) % kEdgeCount<Lane>];
    return lanes;
}

template <typename Isa, typename Lane>
SimdVector<Isa, Lane> vectorOf(const Lanes<Lane>& lanes) {
    return SimdVector<Isa, Lane>::load(lanes.values);
}

template <typename Isa, typename Lane>
Lanes<Lane> lanesOf(SimdVector<Isa, Lane> v) {
    Lanes<Lane> lanes = {};
    v.store(lanes.values);
    return lanes;
}

// A lane's bits, which compare floats exactly.
template <typename Lane>
uint32_t bitsOf(Lane lane) {
    if constexpr (sizeof(Lane) == 1)
        return bitCast<uint8_t>(lane);
    else if constexpr (sizeof(Lane) == 2)
        return bitCast<uint16_t>(lane);
    else
        return bitCast<uint32_t>(lane);
}

// `value` clamped to the range of `Lane`, and the lane of a mask that holds where `holds`.
template <typename Lane>
Lane saturated(int64_t value) {
    constexpr bool kSigned = Lane(-1) < Lane(0);
    constexpr int64_t kLow = kSigned ? -(int64_t(1) << (8 * sizeof(Lane) - 1)) : 0;
    constexpr int64_t kHigh = kSigned ? (int64_t(1) << (8 * sizeof(Lane) - 1)) - 1 : (int64_t(1) << (8 * sizeof(Lane))) - 1;
    return Lane(value < kLow ? kLow : value > kHigh ? kHigh : value);
}

int64_t maskOf(bool holds) {
    return holds ? -1 : 0;
}

// Checks `op`, which takes one or two vectors of `Lane`, against `expected`, which takes their lanes, for the edges'
// lanes and pairs of them.
template <typename Isa, typename Lane, typename Op, typename Expected>
void checkUnary(Op op, Expected expected) {
    for (uint32_t a = 0; a < kEdgeCount<Lane>; ++a) {
        const Lanes<Lane> x = edgesFrom<Lane>(a, 1);
        using Result = typename decltype(op(vectorOf<Isa>(x)))::LaneType;
        const Lanes<Result> result = lanesOf(op(vectorOf<Isa>(x)));
        for (uint32_t i = 0; i < Lanes<Lane>::kCount; ++i) {
            CAPTURE(x.values[i]);
            CHECK(bitsOf(result.values[i]) == bitsOf(Result(expected(x.values[i]))));
        }
    }
}

template <typename Isa, typename Lane, typename Op, typename Expected>
void checkBinary(Op op, Expected expected) {
    for (uint32_t a = 0; a < kEdgeCount<Lane>; ++a) {
        for (uint32_t b = 0; b < kEdgeCount<Lane>; ++b) {
            const Lanes<Lane> x = edgesFrom<Lane>(a, 1);
            const Lanes<Lane> y = edgesFrom<Lane>(b, 3);
            using Result = typename decltype(op(vectorOf<Isa>(x), vectorOf<Isa>(y)))::LaneType;
            const Lanes<Result> result = lanesOf(op(vectorOf<Isa>(x), vectorOf<Isa>(y)));
            for (uint32_t i = 0; i < Lanes<Lane>::kCount; ++i) {
                CAPTURE(x.values[i]);
                CAPTURE(y.values[i]);
                CHECK(bitsOf(result.values[i]) == bitsOf(Result(expected(x.values[i], y.values[i]))));
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Vectors

template <typename Isa, typename Lane>
void checkMemory() {
    using V = SimdVector<Isa, Lane>;
    constexpr uint32_t kCount = Lanes<Lane>::kCount;
    const Lanes<Lane> x = edgesFrom<Lane>(1, 1);
    const Lanes<Lane> y = edgesFrom<Lane>(5, 1);
    CHECK(bitsOf(lanesOf(V::splat(x.values[2])).values[kCount - 1]) == bitsOf(x.values[2]));
    const Lanes<Lane> halves = lanesOf(V::splatHalves(x.values[0], x.values[1]));
    const Lanes<Lane> low = lanesOf(V::loadLow(x.values));
    const Lanes<Lane> rows = lanesOf(V::loadHalves(x.values, y.values));
    Lane storedLow[kCount] = {};
    Lane storedHigh[kCount] = {};
    vectorOf<Isa>(x).storeLow(storedLow);
    vectorOf<Isa>(x).storeHalves(storedLow + kCount / 2, storedHigh);
    for (uint32_t i = 0; i < kCount; ++i) {
        const bool first = i < kCount / 2;
        CHECK(bitsOf(halves.values[i]) == bitsOf(first ? x.values[0] : x.values[1]));
        CHECK(bitsOf(low.values[i]) == bitsOf(first ? x.values[i] : Lane(0)));
        CHECK(bitsOf(rows.values[i]) == bitsOf(first ? x.values[i] : y.values[i - kCount / 2]));
        if (first) {
            CHECK(bitsOf(storedLow[i]) == bitsOf(x.values[i]));
            CHECK(bitsOf(storedLow[kCount / 2 + i]) == bitsOf(x.values[i]));
            CHECK(bitsOf(storedHigh[i]) == bitsOf(x.values[kCount / 2 + i]));
        }
    }
}

template <typename Isa>
void checkQuarters() {
    using B = SimdU8x16<Isa>;
    uint8_t rows[4][6] = {};
    for (uint32_t r = 0; r < 4; ++r) {
        for (uint32_t j = 0; j < 4; ++j)
            rows[r][j + 1] = uint8_t(16 * r + j + 1);
    }
    const B quarters = B::loadQuarters(rows[0] + 1, rows[1] + 1, rows[2] + 1, rows[3] + 1);
    const Lanes<uint8_t> lanes = lanesOf(quarters);
    uint8_t out[4][4] = {};
    quarters.storeQuarters(out[0], out[1], out[2], out[3]);
    for (uint32_t r = 0; r < 4; ++r) {
        for (uint32_t j = 0; j < 4; ++j) {
            CHECK(lanes.values[4 * r + j] == rows[r][j + 1]);
            CHECK(out[r][j] == rows[r][j + 1]);
        }
    }
}

// Checks widenLow and widenHigh of vectors of `Lane`, and loadWidened and loadWidenedHalves of lanes of `Lane` to the
// vector of twice their width.
template <typename Isa, typename Lane>
void checkWiden() {
    using Wide = typename SimdLaneTraits<Lane>::Wider;
    constexpr uint32_t kHalf = Lanes<Lane>::kCount / 2;
    for (uint32_t a = 0; a < kEdgeCount<Lane>; ++a) {
        const Lanes<Lane> x = edgesFrom<Lane>(a, 1);
        const Lanes<Lane> y = edgesFrom<Lane>(a, 3);
        const Lanes<Wide> low = lanesOf(vectorOf<Isa>(x).widenLow());
        const Lanes<Wide> high = lanesOf(vectorOf<Isa>(x).widenHigh());
        const Lanes<Wide> loaded = lanesOf(SimdVector<Isa, Wide>::loadWidened(x.values));
        const Lanes<Wide> halves = lanesOf(SimdVector<Isa, Wide>::loadWidenedHalves(x.values, y.values));
        for (uint32_t i = 0; i < kHalf; ++i) {
            CHECK(low.values[i] == Wide(x.values[i]));
            CHECK(high.values[i] == Wide(x.values[kHalf + i]));
            CHECK(loaded.values[i] == Wide(x.values[i]));
            CHECK(halves.values[i] == Wide(i < kHalf / 2 ? x.values[i] : y.values[i - kHalf / 2]));
        }
    }
}

template <typename Isa>
void checkWidening() {
    checkWiden<Isa, uint8_t>();
    checkWiden<Isa, int8_t>();
    checkWiden<Isa, uint16_t>();
    checkWiden<Isa, int16_t>();
    // Four times the width, with the sign of the lanes loaded.
    const uint8_t bytes[4] = {0, 1, 0x80, 0xFF};
    const uint16_t words[4] = {0, 1, 0x8000, 0xFFFF};
    const int16_t signedWords[4] = {0, 1, -32768, -1};
    const Lanes<int32_t> fromBytes = lanesOf(SimdI32x4<Isa>::loadWidened(bytes));
    const Lanes<int32_t> fromWords = lanesOf(SimdI32x4<Isa>::loadWidened(words));
    const Lanes<int32_t> fromSigned = lanesOf(SimdI32x4<Isa>::loadWidened(signedWords));
    for (uint32_t i = 0; i < 4; ++i) {
        CHECK(fromBytes.values[i] == bytes[i]);
        CHECK(fromWords.values[i] == words[i]);
        CHECK(fromSigned.values[i] == signedWords[i]);
    }
}

// Checks `narrow` of pairs of vectors of `From` to a vector of `To` against `expected` of each lane.
template <typename Isa, typename To, typename From, typename Narrow, typename Expected>
void checkNarrow(Narrow narrow, Expected expected) {
    constexpr uint32_t kHalf = Lanes<From>::kCount;
    for (uint32_t a = 0; a < kEdgeCount<From>; ++a) {
        const Lanes<From> x = edgesFrom<From>(a, 1);
        const Lanes<From> y = edgesFrom<From>(a, 3);
        const Lanes<To> result = lanesOf(narrow(vectorOf<Isa>(x), vectorOf<Isa>(y)));
        for (uint32_t i = 0; i < kHalf; ++i) {
            CAPTURE(x.values[i]);
            CHECK(result.values[i] == To(expected(x.values[i])));
            CHECK(result.values[kHalf + i] == To(expected(y.values[i])));
        }
    }
}

template <typename Isa, int32_t N>
void checkNarrowRound() {
    const auto round = [](int64_t x) {
        if constexpr (N == 0)
            return x;
        else
            return (x + (int64_t(1) << (N - 1))) >> N;
    };
    checkNarrow<Isa, int16_t, int32_t>([](SimdI32x4<Isa> a, SimdI32x4<Isa> b) {
        return SimdI16x8<Isa>::template fromRounded<N>(a, b);
    }, [&](int32_t x) { return saturated<int16_t>(round(x)); });
    if constexpr (N >= 1) {
        // Lanes within the range of fromRoundedInRange: the edges at most its bound.
        constexpr int32_t kBound = INT32_MAX - (1 << (N - 1));
        checkNarrow<Isa, int16_t, int32_t>([](SimdI32x4<Isa> a, SimdI32x4<Isa> b) {
            const SimdI32x4<Isa> bound = SimdI32x4<Isa>::splat(kBound);
            return SimdI16x8<Isa>::template fromRoundedInRange<N>(min(a, bound), min(b, bound));
        }, [&](int32_t x) { return saturated<int16_t>(round(x < kBound ? x : kBound)); });
    }
    if constexpr (N < 16) {
        checkNarrow<Isa, uint8_t, int16_t>([](SimdI16x8<Isa> a, SimdI16x8<Isa> b) {
            return SimdU8x16<Isa>::template fromRounded<N>(a, b);
        }, [&](int16_t x) { return saturated<uint8_t>(round(x)); });
    }
}

template <typename Isa>
void checkNarrowing() {
    using U8 = SimdU8x16<Isa>;
    using I8 = SimdI8x16<Isa>;
    using U16 = SimdU16x8<Isa>;
    using I16 = SimdI16x8<Isa>;
    using I32 = SimdI32x4<Isa>;
    checkNarrow<Isa, uint8_t, int16_t>([](I16 a, I16 b) { return U8::fromSaturated(a, b); },
        [](int16_t x) { return saturated<uint8_t>(x); });
    checkNarrow<Isa, int8_t, int16_t>([](I16 a, I16 b) { return I8::fromSaturated(a, b); },
        [](int16_t x) { return saturated<int8_t>(x); });
    checkNarrow<Isa, int16_t, int32_t>([](I32 a, I32 b) { return I16::fromSaturated(a, b); },
        [](int32_t x) { return saturated<int16_t>(x); });
    checkNarrow<Isa, uint16_t, int32_t>([](I32 a, I32 b) { return U16::fromSaturated(a, b); },
        [](int32_t x) { return saturated<uint16_t>(x); });
    checkNarrow<Isa, uint8_t, uint16_t>([](U16 a, U16 b) { return U8::fromTruncated(a, b); },
        [](uint16_t x) { return uint8_t(x); });
    checkNarrow<Isa, int16_t, int32_t>([](I32 a, I32 b) { return I16::fromTruncated(a, b); },
        [](int32_t x) { return int16_t(x); });
    checkNarrowRound<Isa, 0>();
    checkNarrowRound<Isa, 1>();
    checkNarrowRound<Isa, 5>();
    checkNarrowRound<Isa, 8>();
    checkNarrowRound<Isa, 9>();
    checkNarrowRound<Isa, 12>();
    checkNarrowRound<Isa, 16>();
    checkNarrowRound<Isa, 20>();
}

template <typename Isa>
void checkFloatConversions() {
    using F = SimdF32x4<Isa>;
    using I = SimdI32x4<Isa>;
    const int32_t integers[4] = {0, -7, 16777217, INT32_MIN};
    const Lanes<float> converted = lanesOf(F::from(I::load(integers)));
    for (uint32_t i = 0; i < 4; ++i)
        CHECK(converted.values[i] == float(integers[i]));
    // Halves round to even, and other fractions to the nearest; truncation drops the fraction.
    const float floats[8] = {0.5f, 1.5f, -2.5f, 2.4999998f, -0.75f, 1e9f, -1e9f, 3.5f};
    const int32_t rounded[8] = {0, 2, -2, 2, -1, 1000000000, -1000000000, 4};
    const int32_t truncated[8] = {0, 1, -2, 2, 0, 1000000000, -1000000000, 3};
    for (uint32_t k = 0; k < 8; k += 4) {
        const Lanes<int32_t> nearest = lanesOf(I::fromRounded(F::load(floats + k)));
        const Lanes<int32_t> toward = lanesOf(I::fromTruncated(F::load(floats + k)));
        for (uint32_t i = 0; i < 4; ++i) {
            CHECK(nearest.values[i] == rounded[k + i]);
            CHECK(toward.values[i] == truncated[k + i]);
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Arithmetic

// The sum, the difference and the negation of lanes as the vectors compute them: integers wrap, as the unsigned
// integers of their width do, and floats round.
template <typename Lane>
Lane wrappedAdd(Lane x, Lane y) {
    using Unsigned = typename SimdLaneTraits<Lane>::Unsigned;
    if constexpr (isSame<Lane, float>)
        return x + y;
    else
        return Lane(Unsigned(Unsigned(x) + Unsigned(y)));
}
template <typename Lane>
Lane wrappedSub(Lane x, Lane y) {
    using Unsigned = typename SimdLaneTraits<Lane>::Unsigned;
    if constexpr (isSame<Lane, float>)
        return x - y;
    else
        return Lane(Unsigned(Unsigned(x) - Unsigned(y)));
}
template <typename Lane>
Lane wrappedNegate(Lane x) {
    if constexpr (isSame<Lane, float>)
        return -x;
    else
        return wrappedSub(Lane(0), x);
}

// Checks the operations of every lane type: sums, differences, negations, bounds, comparisons, selections and bits.
template <typename Isa, typename Lane>
void checkCommon() {
    using V = SimdVector<Isa, Lane>;
    checkBinary<Isa, Lane>([](V a, V b) { return a + b; }, [](Lane x, Lane y) { return wrappedAdd(x, y); });
    checkBinary<Isa, Lane>([](V a, V b) { return a - b; }, [](Lane x, Lane y) { return wrappedSub(x, y); });
    checkBinary<Isa, Lane>([](V a, V b) {
        V sum = a;
        sum += b;
        sum -= b;
        return sum;
    }, [](Lane x, Lane y) { return wrappedSub(wrappedAdd(x, y), y); });
    checkBinary<Isa, Lane>([](V a, V b) { return min(a, b); }, [](Lane x, Lane y) { return x < y ? x : y; });
    checkBinary<Isa, Lane>([](V a, V b) { return max(a, b); }, [](Lane x, Lane y) { return x > y ? x : y; });
    checkBinary<Isa, Lane>([](V a, V b) { return clamp(a, min(a, b), b); }, [](Lane x, Lane y) {
        const Lane low = x < y ? x : y;
        const Lane raised = x > low ? x : low;
        return raised < y ? raised : y;
    });
    checkBinary<Isa, Lane>([](V a, V b) { return equal(a, b); }, [](Lane x, Lane y) { return maskOf(x == y); });
    checkBinary<Isa, Lane>([](V a, V b) { return lessThan(a, b); }, [](Lane x, Lane y) { return maskOf(x < y); });
    checkBinary<Isa, Lane>([](V a, V b) { return greaterThan(a, b); }, [](Lane x, Lane y) { return maskOf(x > y); });
    checkBinary<Isa, Lane>([](V a, V b) { return select(lessThan(a, b), b, a); }, [](Lane x, Lane y) { return x < y ? y : x; });
    using Bits = typename SimdLaneTraits<Lane>::Unsigned;
    const auto bits = [](Lane x) { return bitCast<Bits>(x); };
    checkBinary<Isa, Lane>([](V a, V b) { return a & b; },
        [&](Lane x, Lane y) { return bitCast<Lane>(Bits(bits(x) & bits(y))); });
    checkBinary<Isa, Lane>([](V a, V b) { return a | b; },
        [&](Lane x, Lane y) { return bitCast<Lane>(Bits(bits(x) | bits(y))); });
    checkBinary<Isa, Lane>([](V a, V b) { return a ^ b; },
        [&](Lane x, Lane y) { return bitCast<Lane>(Bits(bits(x) ^ bits(y))); });
    checkBinary<Isa, Lane>([](V a, V b) { return andNot(a, b); },
        [&](Lane x, Lane y) { return bitCast<Lane>(Bits(bits(x) & ~bits(y))); });
    checkUnary<Isa, Lane>([](V a) { return ~a; }, [&](Lane x) { return bitCast<Lane>(Bits(~bits(x))); });
    checkUnary<Isa, Lane>([](V a) { return -a; }, [](Lane x) { return wrappedNegate(x); });
    checkMemory<Isa, Lane>();
}

// Checks the shifts of integer lanes by N, and the operations of integer lanes: negation by a mask, and the tests of
// whether any lane is set and every lane of a mask holds.
template <typename Isa, typename Lane, int32_t N>
void checkShift() {
    using V = SimdVector<Isa, Lane>;
    using Unsigned = typename SimdLaneTraits<Lane>::Unsigned;
    checkUnary<Isa, Lane>([](V a) { return shiftLeft<N>(a); }, [](Lane x) { return Lane(Unsigned(Unsigned(x) << N)); });
    checkUnary<Isa, Lane>([](V a) { return shiftRight<N>(a); }, [](Lane x) { return Lane(x >> N); });
}

template <typename Isa, typename Lane>
void checkInteger() {
    using V = SimdVector<Isa, Lane>;
    constexpr int32_t kBits = int32_t(8 * sizeof(Lane));
    checkShift<Isa, Lane, 0>();
    checkShift<Isa, Lane, 1>();
    checkShift<Isa, Lane, 3>();
    checkShift<Isa, Lane, kBits - 1>();
    checkBinary<Isa, Lane>([](V a, V b) { return negateIf(lessThan(a, b), a); },
        [](Lane x, Lane y) { return x < y ? wrappedNegate(x) : x; });
    for (uint32_t i = 0; i < Lanes<Lane>::kCount; ++i) {
        Lanes<Lane> lanes = {};
        CHECK(!any(vectorOf<Isa>(lanes)));
        lanes.values[i] = Lane(Lane(1) << (8 * sizeof(Lane) - 1));
        CHECK(any(vectorOf<Isa>(lanes)));
        lanes.values[i] = 1;
        CHECK(any(vectorOf<Isa>(lanes)));
        // A mask that holds in every lane but one, and then in that one too.
        Lanes<Lane> mask = {};
        for (uint32_t k = 0; k < Lanes<Lane>::kCount; ++k)
            mask.values[k] = k == i ? Lane(0) : Lane(-1);
        CHECK(!all(asSigned(vectorOf<Isa>(mask))));
        mask.values[i] = Lane(-1);
        CHECK(all(asSigned(vectorOf<Isa>(mask))));
    }
}

template <typename Isa, typename Lane>
void checkShiftByCount() {
    using V = SimdVector<Isa, Lane>;
    using Unsigned = typename SimdLaneTraits<Lane>::Unsigned;
    constexpr uint32_t kBits = 8 * sizeof(Lane);
    for (uint32_t count = 0; count <= kBits; ++count) {
        CAPTURE(count);
        checkUnary<Isa, Lane>([count](V a) { return shiftRight(a, count); }, [count](Lane x) {
            if (count < kBits)
                return Lane(x >> count);
            return Lane(x < Lane(0) ? -1 : 0);
        });
        if constexpr (sizeof(Lane) >= 2) {
            checkUnary<Isa, Lane>([count](V a) { return shiftLeft(a, count); },
                [count](Lane x) { return count < kBits ? Lane(Unsigned(Unsigned(x) << count)) : Lane(0); });
        }
    }
}

template <typename Isa, typename Lane, int32_t N>
void checkShiftRound() {
    using V = SimdVector<Isa, Lane>;
    checkUnary<Isa, Lane>([](V a) { return shiftRightRound<N>(a); }, [](Lane x) {
        if constexpr (N == 0)
            return x;
        else
            return Lane((int64_t(x) + (int64_t(1) << (N - 1))) >> N);
    });
}

template <typename Isa>
void checkShiftsRound() {
    checkShiftRound<Isa, int16_t, 0>();
    checkShiftRound<Isa, int16_t, 1>();
    checkShiftRound<Isa, int16_t, 4>();
    checkShiftRound<Isa, int16_t, 15>();
    checkShiftRound<Isa, uint16_t, 1>();
    checkShiftRound<Isa, uint16_t, 8>();
    checkShiftRound<Isa, uint16_t, 15>();
    checkShiftRound<Isa, int32_t, 1>();
    checkShiftRound<Isa, int32_t, 12>();
    checkShiftRound<Isa, int32_t, 31>();
    for (uint32_t count = 0; count < 16; ++count) {
        CAPTURE(count);
        checkUnary<Isa, int16_t>([count](SimdI16x8<Isa> a) { return shiftRightRound(a, count); },
            [count](int16_t x) { return count == 0 ? x : int16_t((int32_t(x) + (1 << (count - 1))) >> count); });
    }
    for (uint32_t count = 0; count < 32; ++count) {
        CAPTURE(count);
        checkUnary<Isa, int32_t>([count](SimdI32x4<Isa> a) { return shiftRightRound(a, count); }, [count](int32_t x) {
            return count == 0 ? x : int32_t((int64_t(x) + (int64_t(1) << (count - 1))) >> count);
        });
    }
}

template <typename Isa>
void checkMultiplication() {
    using I16 = SimdI16x8<Isa>;
    using U16 = SimdU16x8<Isa>;
    checkBinary<Isa, int16_t>([](I16 a, I16 b) { return a * b; }, [](int16_t x, int16_t y) { return int16_t(int32_t(x) * y); });
    checkBinary<Isa, uint16_t>([](U16 a, U16 b) { return a * b; },
        [](uint16_t x, uint16_t y) { return uint16_t(uint32_t(x) * y); });
    checkBinary<Isa, int32_t>([](SimdI32x4<Isa> a, SimdI32x4<Isa> b) { return a * b; },
        [](int32_t x, int32_t y) { return int32_t(uint32_t(x) * uint32_t(y)); });
    checkBinary<Isa, uint32_t>([](SimdU32x4<Isa> a, SimdU32x4<Isa> b) { return a * b; },
        [](uint32_t x, uint32_t y) { return x * y; });
    checkBinary<Isa, int16_t>([](I16 a, I16 b) { return multiplyHigh(a, b); },
        [](int16_t x, int16_t y) { return int16_t((int32_t(x) * y) >> 16); });
    checkBinary<Isa, uint16_t>([](U16 a, U16 b) { return multiplyHigh(a, b); },
        [](uint16_t x, uint16_t y) { return uint16_t((uint32_t(x) * y) >> 16); });
    checkBinary<Isa, int16_t>([](I16 a, I16 b) { return multiplyRoundHigh(a, b); },
        [](int16_t x, int16_t y) { return saturated<int16_t>((int32_t(x) * y + (1 << 14)) >> 15); });
}

template <typename Isa, typename Lane>
void checkSaturation() {
    using V = SimdVector<Isa, Lane>;
    checkBinary<Isa, Lane>([](V a, V b) { return addSaturate(a, b); },
        [](Lane x, Lane y) { return saturated<Lane>(int64_t(x) + y); });
    checkBinary<Isa, Lane>([](V a, V b) { return subSaturate(a, b); },
        [](Lane x, Lane y) { return saturated<Lane>(int64_t(x) - y); });
}

template <typename Isa, typename Lane>
void checkMagnitude() {
    using V = SimdVector<Isa, Lane>;
    checkUnary<Isa, Lane>([](V a) { return abs(a); }, [](Lane x) { return x < Lane(0) ? wrappedNegate(x) : x; });
}

template <typename Isa, typename Lane>
void checkUnsignedMeans() {
    using V = SimdVector<Isa, Lane>;
    checkBinary<Isa, Lane>([](V a, V b) { return absDiff(a, b); }, [](Lane x, Lane y) { return x > y ? x - y : y - x; });
    checkBinary<Isa, Lane>([](V a, V b) { return average(a, b); }, [](Lane x, Lane y) { return (uint32_t(x) + y + 1) >> 1; });
    checkBinary<Isa, Lane>([](V a, V b) { return halvingAdd(a, b); }, [](Lane x, Lane y) { return (uint32_t(x) + y) >> 1; });
}

template <typename Isa>
void checkFloats() {
    using F = SimdF32x4<Isa>;
    checkBinary<Isa, float>([](F a, F b) { return a * b; }, [](float x, float y) { return x * y; });
    checkBinary<Isa, float>([](F a, F b) { return a / (abs(b) + F::splat(1.0f)); },
        [](float x, float y) { return x / (prF32Abs(y) + 1.0f); });
    checkUnary<Isa, float>([](F a) { return abs(a); }, [](float x) { return prF32Abs(x); });
    checkUnary<Isa, float>([](F a) { return sqrt(abs(a)); }, [](float x) { return prF32Sqrt(prF32Abs(x)); });
    checkUnary<Isa, float>([](F a) { return floor(a); }, [](float x) { return prF32Floor(x); });
}

// ---------------------------------------------------------------------------------------------------------------------
// Widening arithmetic and sums

template <typename Isa>
void checkWideningArithmetic() {
    const auto wrapped = [](int64_t value) { return int32_t(uint32_t(uint64_t(value))); };
    for (uint32_t a = 0; a < kEdgeCount<int16_t>; ++a) {
        for (uint32_t b = 0; b < kEdgeCount<int16_t>; ++b) {
            const Lanes<int16_t> x = edgesFrom<int16_t>(a, 1);
            const Lanes<int16_t> y = edgesFrom<int16_t>(b, 3);
            const SimdI16x8<Isa> va = vectorOf<Isa>(x);
            const SimdI16x8<Isa> vb = vectorOf<Isa>(y);
            const SimdI32x4<Isa> start = SimdI32x4<Isa>::splat(7);
            const Lanes<int32_t> pairs = lanesOf(pairSums(va));
            const Lanes<int32_t> dots = lanesOf(dot(va, vb));
            const Lanes<int32_t> lowConstant = lanesOf(multiplyAddLow(va, int16_t(-3), vb, int16_t(181)));
            const Lanes<int32_t> highConstant = lanesOf(multiplyAddHigh(va, int16_t(-3), vb, int16_t(181)));
            const Lanes<int32_t> lowVector = lanesOf(multiplyAddLow(va, vb, vb, va));
            const Lanes<int32_t> highVector = lanesOf(multiplyAddHigh(va, vb, vb, va));
            const Lanes<int32_t> lowSum = lanesOf(multiplyAccumulateLow(start, va, vb));
            const Lanes<int32_t> highSum = lanesOf(multiplyAccumulateHigh(start, va, vb));
            for (uint32_t i = 0; i < 4; ++i) {
                const int64_t x0 = x.values[2 * i];
                const int64_t x1 = x.values[2 * i + 1];
                const int64_t y0 = y.values[2 * i];
                const int64_t y1 = y.values[2 * i + 1];
                const int64_t lowA = x.values[i];
                const int64_t lowB = y.values[i];
                const int64_t highA = x.values[4 + i];
                const int64_t highB = y.values[4 + i];
                CHECK(pairs.values[i] == x0 + x1);
                CHECK(dots.values[i] == wrapped(x0 * y0 + x1 * y1));
                CHECK(lowConstant.values[i] == wrapped(lowA * -3 + lowB * 181));
                CHECK(highConstant.values[i] == wrapped(highA * -3 + highB * 181));
                CHECK(lowVector.values[i] == wrapped(2 * lowA * lowB));
                CHECK(highVector.values[i] == wrapped(2 * highA * highB));
                CHECK(lowSum.values[i] == wrapped(7 + lowA * lowB));
                CHECK(highSum.values[i] == wrapped(7 + highA * highB));
            }
        }
    }
    for (uint32_t a = 0; a < kEdgeCount<uint8_t>; ++a) {
        const Lanes<uint8_t> x = edgesFrom<uint8_t>(a, 1);
        const Lanes<uint16_t> pairs = lanesOf(pairSums(vectorOf<Isa>(x)));
        for (uint32_t i = 0; i < 8; ++i)
            CHECK(pairs.values[i] == x.values[2 * i] + x.values[2 * i + 1]);
    }
}

template <typename Isa>
void checkSums() {
    for (uint32_t a = 0; a < kEdgeCount<int16_t>; ++a) {
        const Lanes<uint8_t> bytes = edgesFrom<uint8_t>(a % kEdgeCount<uint8_t>, 1);
        const Lanes<int16_t> words = edgesFrom<int16_t>(a, 1);
        const Lanes<int32_t> integers = edgesFrom<int32_t>(a, 1);
        const Lanes<uint32_t> unsignedIntegers = edgesFrom<uint32_t>(a, 1);
        const Lanes<float> floats = edgesFrom<float>(a, 1);
        uint32_t byteSum = 0;
        for (uint8_t lane : bytes.values)
            byteSum += lane;
        int32_t wordSum = 0;
        for (int16_t lane : words.values)
            wordSum += lane;
        uint32_t integerSum = 0;
        uint32_t unsignedSum = 0;
        for (uint32_t i = 0; i < 4; ++i) {
            integerSum += uint32_t(integers.values[i]);
            unsignedSum += unsignedIntegers.values[i];
        }
        const float floatSum = (floats.values[0] + floats.values[2]) + (floats.values[1] + floats.values[3]);
        CHECK(laneSum(vectorOf<Isa>(bytes)) == byteSum);
        CHECK(laneSum(vectorOf<Isa>(words)) == wordSum);
        CHECK(laneSum(vectorOf<Isa>(integers)) == int32_t(integerSum));
        CHECK(laneSum(vectorOf<Isa>(unsignedIntegers)) == unsignedSum);
        CHECK(bitsOf(laneSum(vectorOf<Isa>(floats))) == bitsOf(floatSum));
    }
}

template <typename Isa>
void checkBitMask() {
    for (uint32_t a = 0; a < kEdgeCount<uint8_t>; ++a) {
        const Lanes<uint8_t> x = edgesFrom<uint8_t>(a, 1);
        uint32_t expected = 0;
        for (uint32_t i = 0; i < 16; ++i)
            expected |= uint32_t(x.values[i] >> 7) << i;
        CHECK(bitMask(vectorOf<Isa>(x)) == expected);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Lane moves

template <typename Isa, typename Lane, int32_t N>
void checkLane() {
    constexpr uint32_t kCount = Lanes<Lane>::kCount;
    const Lanes<Lane> x = edgesFrom<Lane>(2, 1);
    const Lanes<Lane> y = edgesFrom<Lane>(7, 1);
    CHECK(bitsOf(extractLane<N>(vectorOf<Isa>(x))) == bitsOf(x.values[N]));
    const Lanes<Lane> splatted = lanesOf(splatLane<N>(vectorOf<Isa>(x)));
    const Lanes<Lane> aligned = lanesOf(alignLanes<N>(vectorOf<Isa>(x), vectorOf<Isa>(y)));
    for (uint32_t i = 0; i < kCount; ++i) {
        CHECK(bitsOf(splatted.values[i]) == bitsOf(x.values[N]));
        CHECK(bitsOf(aligned.values[i]) == bitsOf(N + i < kCount ? x.values[N + i] : y.values[N + i - kCount]));
    }
}

template <typename Isa, typename Lane>
void checkLaneMoves() {
    constexpr int32_t kCount = int32_t(Lanes<Lane>::kCount);
    constexpr uint32_t kHalf = uint32_t(kCount) / 2;
    checkLane<Isa, Lane, 0>();
    checkLane<Isa, Lane, 1>();
    checkLane<Isa, Lane, kCount / 2>();
    checkLane<Isa, Lane, kCount - 1>();
    const Lanes<Lane> x = edgesFrom<Lane>(0, 1);
    const Lanes<Lane> y = edgesFrom<Lane>(3, 1);
    const SimdVector<Isa, Lane> a = vectorOf<Isa>(x);
    const SimdVector<Isa, Lane> b = vectorOf<Isa>(y);
    const Lanes<Lane> all = lanesOf(alignLanes<kCount>(a, b));
    const Lanes<Lane> zippedLow = lanesOf(zipLow(a, b));
    const Lanes<Lane> zippedHigh = lanesOf(zipHigh(a, b));
    const Lanes<Lane> even = lanesOf(unzipEven(a, b));
    const Lanes<Lane> odd = lanesOf(unzipOdd(a, b));
    for (uint32_t i = 0; i < uint32_t(kCount); ++i) {
        const Lanes<Lane>& zipped = i % 2 == 0 ? x : y;
        const Lanes<Lane>& unzipped = i < kHalf ? x : y;
        CHECK(bitsOf(all.values[i]) == bitsOf(y.values[i]));
        CHECK(bitsOf(zippedLow.values[i]) == bitsOf(zipped.values[i / 2]));
        CHECK(bitsOf(zippedHigh.values[i]) == bitsOf(zipped.values[kHalf + i / 2]));
        CHECK(bitsOf(even.values[i]) == bitsOf(unzipped.values[2 * (i % kHalf)]));
        CHECK(bitsOf(odd.values[i]) == bitsOf(unzipped.values[2 * (i % kHalf) + 1]));
    }
}

template <typename Isa>
void checkLookups() {
    const Lanes<uint8_t> table = edgesFrom<uint8_t>(0, 1);
    const uint8_t indices[16] = {0, 15, 3, 3, 16, 17, 200, 255, 8, 1, 2, 9, 14, 13, 128, 7};
    const Lanes<uint8_t> looked = lanesOf(lookup(vectorOf<Isa>(table), SimdU8x16<Isa>::load(indices)));
    for (uint32_t i = 0; i < 16; ++i)
        CHECK(looked.values[i] == (indices[i] < 16 ? table.values[indices[i]] : 0));
    static int16_t entries[0x10000];
    for (uint32_t i = 0; i < 0x10000; ++i)
        entries[i] = int16_t(i * 7 - 1);
    const uint16_t at[8] = {0, 1, 0xFFFF, 0x8000, 5, 5, 4095, 300};
    const Lanes<int16_t> gathered = lanesOf(gather(entries, SimdU16x8<Isa>::load(at)));
    for (uint32_t i = 0; i < 8; ++i)
        CHECK(gathered.values[i] == entries[at[i]]);
    static int32_t wide[1000];
    for (uint32_t i = 0; i < 1000; ++i)
        wide[i] = int32_t(i * 0x10001 - 7);
    const int32_t wideAt[4] = {999, 0, 512, 512};
    const Lanes<int32_t> wideGathered = lanesOf(gather(wide, SimdI32x4<Isa>::load(wideAt)));
    for (uint32_t i = 0; i < 4; ++i)
        CHECK(wideGathered.values[i] == wide[wideAt[i]]);
}

template <typename Isa, typename Lane>
void checkTranspose() {
    constexpr uint32_t kCount = Lanes<Lane>::kCount;
    SimdVector<Isa, Lane> rows[kCount];
    for (uint32_t r = 0; r < kCount; ++r) {
        Lanes<Lane> row = {};
        for (uint32_t j = 0; j < kCount; ++j)
            row.values[j] = Lane(r * 10 + j);
        rows[r] = vectorOf<Isa>(row);
    }
    transpose(rows);
    for (uint32_t r = 0; r < kCount; ++r) {
        const Lanes<Lane> row = lanesOf(rows[r]);
        for (uint32_t j = 0; j < kCount; ++j)
            CHECK(bitsOf(row.values[j]) == bitsOf(Lane(j * 10 + r)));
    }
}

template <typename Isa>
void checkTransposes() {
    checkTranspose<Isa, int16_t>();
    checkTranspose<Isa, uint16_t>();
    checkTranspose<Isa, int32_t>();
    checkTranspose<Isa, float>();
    SimdU8x16<Isa> matrix[8];
    for (uint32_t r = 0; r < 8; ++r) {
        uint8_t row[16];
        for (uint32_t j = 0; j < 16; ++j)
            row[j] = uint8_t(r * 16 + j);
        matrix[r] = SimdU8x16<Isa>::load(row);
    }
    transposeHalves(matrix);
    for (uint32_t r = 0; r < 8; ++r) {
        const Lanes<uint8_t> row = lanesOf(matrix[r]);
        for (uint32_t j = 0; j < 8; ++j) {
            CHECK(row.values[j] == j * 16 + r);
            CHECK(row.values[j + 8] == j * 16 + r + 8);
        }
    }
}

template <typename Isa, uint32_t Count>
void checkInterleave() {
    uint8_t bytes[64];
    for (uint32_t i = 0; i < 16 * Count; ++i)
        bytes[i] = uint8_t(i * 3 + 1);
    SimdU8x16<Isa> channels[Count];
    loadInterleaved<Count>(bytes, channels);
    for (uint32_t k = 0; k < Count; ++k) {
        const Lanes<uint8_t> channel = lanesOf(channels[k]);
        for (uint32_t i = 0; i < 16; ++i)
            CHECK(channel.values[i] == bytes[Count * i + k]);
    }
    uint8_t out[64] = {};
    storeInterleaved<Count>(out, channels);
    for (uint32_t i = 0; i < 16 * Count; ++i)
        CHECK(out[i] == bytes[i]);
}

// ---------------------------------------------------------------------------------------------------------------------
// Pixels

template <typename Isa, typename Pixel>
void checkPixels() {
    Pixel row[16];
    Pixel other[4];
    for (uint32_t i = 0; i < 16; ++i)
        row[i] = Pixel(sizeof(Pixel) == 1 ? 240 + i : 4090 + i);
    for (uint32_t i = 0; i < 4; ++i)
        other[i] = Pixel(i * 50);
    const Lanes<uint16_t> eight = lanesOf(loadPixels<Pixel, Isa>(row));
    const Lanes<uint16_t> halves = lanesOf(loadPixelHalves<Pixel, Isa>(row, other));
    const SimdPair<SimdU16x8<Isa>> sixteen = loadPixels16<Pixel, Isa>(row);
    const Lanes<uint16_t> sixteenLow = lanesOf(sixteen.low);
    const Lanes<uint16_t> sixteenHigh = lanesOf(sixteen.high);
    const Lanes<int32_t> four = lanesOf(loadPixels4<Pixel, Isa>(row));
    for (uint32_t i = 0; i < 8; ++i) {
        CHECK(eight.values[i] == row[i]);
        CHECK(halves.values[i] == (i < 4 ? row[i] : other[i - 4]));
        CHECK(sixteenLow.values[i] == row[i]);
        CHECK(sixteenHigh.values[i] == row[8 + i]);
    }
    for (uint32_t i = 0; i < 4; ++i)
        CHECK(four.values[i] == row[i]);
    // Signed lanes saturate to the samples' range, and unsigned ones within it keep their values.
    const int16_t signedLanes[8] = {-5, 0, 7, 255, 256, 4095, 32767, -32768};
    const SimdI16x8<Isa> lanes = SimdI16x8<Isa>::load(signedLanes);
    const auto expected = [](int16_t lane) {
        if constexpr (sizeof(Pixel) == 1)
            return Pixel(saturated<uint8_t>(lane));
        else
            return Pixel(lane);
    };
    Pixel stored[16] = {};
    Pixel low[4] = {};
    Pixel high[4] = {};
    storePixels(stored, lanes);
    storePixelHalves(low, high, lanes);
    for (uint32_t i = 0; i < 8; ++i)
        CHECK(stored[i] == expected(signedLanes[i]));
    for (uint32_t i = 0; i < 4; ++i) {
        CHECK(low[i] == expected(signedLanes[i]));
        CHECK(high[i] == expected(signedLanes[4 + i]));
    }
    storePixels(stored, sixteen.high);
    storePixelHalves(low, high, sixteen.low);
    for (uint32_t i = 0; i < 8; ++i)
        CHECK(stored[i] == row[8 + i]);
    for (uint32_t i = 0; i < 4; ++i) {
        CHECK(low[i] == row[i]);
        CHECK(high[i] == row[4 + i]);
    }
    storePixels16(stored, sixteen.low, sixteen.high);
    for (uint32_t i = 0; i < 16; ++i)
        CHECK(stored[i] == row[i]);
    storePixels16(stored, lanes, lanes);
    for (uint32_t i = 0; i < 16; ++i)
        CHECK(stored[i] == expected(signedLanes[i % 8]));
    Pixel stored4[4] = {};
    storePixels4(stored4, loadPixels4<Pixel, Isa>(row));
    for (uint32_t i = 0; i < 4; ++i)
        CHECK(stored4[i] == row[i]);
}

// ---------------------------------------------------------------------------------------------------------------------
// Every operation of an instruction set

template <typename Isa>
void checkVectors() {
    checkCommon<Isa, uint8_t>();
    checkCommon<Isa, int8_t>();
    checkCommon<Isa, uint16_t>();
    checkCommon<Isa, int16_t>();
    checkCommon<Isa, uint32_t>();
    checkCommon<Isa, int32_t>();
    checkCommon<Isa, float>();
    checkQuarters<Isa>();
    checkWidening<Isa>();
    checkNarrowing<Isa>();
    checkFloatConversions<Isa>();
}

template <typename Isa>
void checkArithmetic() {
    checkInteger<Isa, uint8_t>();
    checkInteger<Isa, int8_t>();
    checkInteger<Isa, uint16_t>();
    checkInteger<Isa, int16_t>();
    checkInteger<Isa, uint32_t>();
    checkInteger<Isa, int32_t>();
    checkShiftByCount<Isa, uint8_t>();
    checkShiftByCount<Isa, uint16_t>();
    checkShiftByCount<Isa, int16_t>();
    checkShiftByCount<Isa, uint32_t>();
    checkShiftByCount<Isa, int32_t>();
    checkShiftsRound<Isa>();
    checkMultiplication<Isa>();
    checkSaturation<Isa, uint8_t>();
    checkSaturation<Isa, int8_t>();
    checkSaturation<Isa, uint16_t>();
    checkSaturation<Isa, int16_t>();
    checkMagnitude<Isa, int8_t>();
    checkMagnitude<Isa, int16_t>();
    checkMagnitude<Isa, int32_t>();
    checkUnsignedMeans<Isa, uint8_t>();
    checkUnsignedMeans<Isa, uint16_t>();
    checkFloats<Isa>();
    checkWideningArithmetic<Isa>();
    checkSums<Isa>();
    checkBitMask<Isa>();
}

template <typename Isa>
void checkMoves() {
    checkLaneMoves<Isa, uint8_t>();
    checkLaneMoves<Isa, int16_t>();
    checkLaneMoves<Isa, uint32_t>();
    checkLaneMoves<Isa, float>();
    checkLookups<Isa>();
    checkTransposes<Isa>();
    checkInterleave<Isa, 2>();
    checkInterleave<Isa, 3>();
    checkInterleave<Isa, 4>();
    checkPixels<Isa, uint8_t>();
    checkPixels<Isa, uint16_t>();
}

// ---------------------------------------------------------------------------------------------------------------------
// Vectors of two blocks

// The reference of the vectors of two blocks: two of SimdScalar's, which the checks above hold to the lanes' values.
using WideReference = SimdDouble<SimdScalar>;

// The lanes of a vector of two blocks of `Lane` from the edges, starting at `first` and stepping by `step`.
template <typename Lane>
struct WideLanes {
    static constexpr uint32_t kCount = 32 / sizeof(Lane);
    Lane values[kCount];
};

template <typename Lane>
WideLanes<Lane> wideFrom(uint32_t first, uint32_t step) {
    WideLanes<Lane> lanes = {};
    for (uint32_t i = 0; i < WideLanes<Lane>::kCount; ++i)
        lanes.values[i] = Edges<Lane>::kValues[(first + i * step) % kEdgeCount<Lane>];
    return lanes;
}

// The vector of `Lane` of the instruction set of the vector type `Vector`.
template <typename Vector, typename Lane>
using Of = SimdVector<typename Vector::IsaType, Lane>;

// The bytes of a result, a vector or a value, to compare.
template <typename Result>
WideLanes<uint8_t> bytesOfResult(Result result) {
    WideLanes<uint8_t> bytes = {};
    if constexpr (requires { result.v; }) {
        using Lane = typename Result::LaneType;
        Lane lanes[Result::kLanes];
        result.store(lanes);
        prMemCopy(bytes.values, lanes, sizeof(lanes));
    } else {
        prMemCopy(bytes.values, &result, sizeof(result));
    }
    return bytes;
}

// Checks that `op`, which takes vectors of two blocks of `Lane`, as many as it has parameters, gives on Isa's vectors
// the bytes that it gives on the reference's, for the edges' lanes and combinations of them.
template <typename Isa, typename Lane, uint32_t Arity, typename Op>
void checkWide(Op op) {
    for (uint32_t a = 0; a < kEdgeCount<Lane>; ++a) {
        for (uint32_t b = 0; b < (Arity >= 2 ? kEdgeCount<Lane> : 1); ++b) {
            const WideLanes<Lane> x = wideFrom<Lane>(a, 1);
            const WideLanes<Lane> y = wideFrom<Lane>(b, 3);
            const WideLanes<Lane> z = wideFrom<Lane>(a + b, 5);
            const auto run = [&]<typename On>() {
                using V = SimdVector<On, Lane>;
                if constexpr (Arity == 1)
                    return bytesOfResult(op(V::load(x.values)));
                else if constexpr (Arity == 2)
                    return bytesOfResult(op(V::load(x.values), V::load(y.values)));
                else
                    return bytesOfResult(op(V::load(x.values), V::load(y.values), V::load(z.values)));
            };
            const WideLanes<uint8_t> got = run.template operator()<Isa>();
            const WideLanes<uint8_t> expected = run.template operator()<WideReference>();
            for (uint32_t i = 0; i < 32; ++i) {
                CAPTURE(a);
                CAPTURE(b);
                CAPTURE(i);
                CHECK(got.values[i] == expected.values[i]);
            }
        }
    }
}

// The operations of every lane type.
template <typename Isa, typename Lane>
void checkWideLanes() {
    checkWide<Isa, Lane, 2>([](auto a, auto b) { return a + b; });
    checkWide<Isa, Lane, 2>([](auto a, auto b) { return a - b; });
    checkWide<Isa, Lane, 1>([](auto a) { return -a; });
    checkWide<Isa, Lane, 2>([](auto a, auto b) { return min(a, b); });
    checkWide<Isa, Lane, 2>([](auto a, auto b) { return max(a, b); });
    checkWide<Isa, Lane, 3>([](auto a, auto b, auto c) { return clamp(a, min(b, c), max(b, c)); });
    checkWide<Isa, Lane, 2>([](auto a, auto b) { return a & b; });
    checkWide<Isa, Lane, 2>([](auto a, auto b) { return a | b; });
    checkWide<Isa, Lane, 2>([](auto a, auto b) { return a ^ b; });
    checkWide<Isa, Lane, 1>([](auto a) { return ~a; });
    checkWide<Isa, Lane, 2>([](auto a, auto b) { return andNot(a, b); });
    checkWide<Isa, Lane, 2>([](auto a, auto b) { return equal(a, b); });
    checkWide<Isa, Lane, 2>([](auto a, auto b) { return lessThan(a, b); });
    checkWide<Isa, Lane, 2>([](auto a, auto b) { return greaterThan(a, b); });
    checkWide<Isa, Lane, 3>([](auto a, auto b, auto c) { return select(lessThan(a, b), b, c); });
    checkWide<Isa, Lane, 2>([](auto a, auto b) { return alignLanes<1>(a, b); });
    checkWide<Isa, Lane, 2>([](auto a, auto b) { return alignLanes<int32_t(decltype(a)::kBlockLanes) - 1>(a, b); });
    checkWide<Isa, Lane, 2>([](auto a, auto b) { return zipLow(a, b); });
    checkWide<Isa, Lane, 2>([](auto a, auto b) { return zipHigh(a, b); });
    checkWide<Isa, Lane, 2>([](auto a, auto b) { return unzipEven(a, b); });
    checkWide<Isa, Lane, 2>([](auto a, auto b) { return unzipOdd(a, b); });
    checkWide<Isa, Lane, 1>([](auto a) { return decltype(a)::splatHalves(Lane(3), Lane(-1)); });
    if constexpr (isSame<Lane, float>) {
        checkWide<Isa, Lane, 2>([](auto a, auto b) { return a * b; });
        checkWide<Isa, Lane, 2>([](auto a, auto b) { return a / b; });
        checkWide<Isa, Lane, 1>([](auto a) { return abs(a); });
        checkWide<Isa, Lane, 1>([](auto a) { return sqrt(abs(a)); });
        checkWide<Isa, Lane, 1>([](auto a) { return floor(a); });
        checkWide<Isa, Lane, 1>([](auto a) { return laneSum(a); });
    } else {
        checkWide<Isa, Lane, 1>([](auto a) { return any(a); });
        checkWide<Isa, Lane, 1>([](auto a) { return shiftLeft<1>(a); });
        checkWide<Isa, Lane, 1>([](auto a) { return shiftRight<1>(a); });
        checkWide<Isa, Lane, 1>([](auto a) { return shiftRight<int32_t(8 * sizeof(Lane)) - 1>(a); });
        checkWide<Isa, Lane, 2>([](auto a, auto b) { return all(equal(a, b)); });
        checkWide<Isa, Lane, 1>([](auto a) { return all(equal(a, a)); });
        checkWide<Isa, Lane, 2>([](auto a, auto b) { return negateIf(asSigned(b), a); });
        if constexpr (sizeof(Lane) >= 2) {
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return a * b; });
            const uint32_t kCounts1[] = {0u, 1u, 5u, uint32_t(8 * sizeof(Lane))};
            for (uint32_t count : kCounts1) {
                checkWide<Isa, Lane, 1>([count](auto a) { return shiftLeft(a, count); });
                checkWide<Isa, Lane, 1>([count](auto a) { return shiftRight(a, count); });
            }
        }
        if constexpr (sizeof(Lane) <= 2) {
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return addSaturate(a, b); });
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return subSaturate(a, b); });
            checkWide<Isa, Lane, 1>([](auto a) { return a.widenLow(); });
            checkWide<Isa, Lane, 1>([](auto a) { return a.widenHigh(); });
        }
        if constexpr (isSame<Lane, typename SimdLaneTraits<Lane>::Signed>)
            checkWide<Isa, Lane, 1>([](auto a) { return abs(a); });
        if constexpr (isSame<Lane, uint8_t> || isSame<Lane, uint16_t>) {
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return absDiff(a, b); });
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return average(a, b); });
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return halvingAdd(a, b); });
        }
        if constexpr (isSame<Lane, uint8_t> || isSame<Lane, int16_t> || sizeof(Lane) == 4)
            checkWide<Isa, Lane, 1>([](auto a) { return laneSum(a); });
        if constexpr (sizeof(Lane) == 1) {
            checkWide<Isa, Lane, 1>([](auto a) { return bitMask(a); });
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return lookup(a, asUnsigned(b)); });
            checkWide<Isa, Lane, 2>([](auto a, auto b) {
                return lookup(a, asUnsigned(b) & Of<decltype(b), uint8_t>::splat(15));
            });
        }
        if constexpr (isSame<Lane, uint8_t> || isSame<Lane, int16_t>)
            checkWide<Isa, Lane, 1>([](auto a) { return pairSums(a); });
        if constexpr (isSame<Lane, int16_t> || isSame<Lane, uint16_t>) {
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return multiplyHigh(a, b); });
            checkWide<Isa, Lane, 1>([](auto a) { return shiftRightRound<1>(a); });
            checkWide<Isa, Lane, 1>([](auto a) { return shiftRightRound<15>(a); });
        }
        if constexpr (isSame<Lane, int16_t>) {
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return multiplyRoundHigh(a, b); });
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return dot(a, b); });
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return multiplyAddLow(a, int16_t(-3), b, int16_t(4095)); });
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return multiplyAddHigh(a, int16_t(-3), b, int16_t(4095)); });
            checkWide<Isa, Lane, 3>([](auto a, auto b, auto c) { return multiplyAddLow(a, c, b, c); });
            checkWide<Isa, Lane, 3>([](auto a, auto b, auto c) { return multiplyAddHigh(a, c, b, c); });
            checkWide<Isa, Lane, 3>([](auto a, auto b, auto c) {
                return multiplyAccumulateLow(dot(c, c), a, b);
            });
            checkWide<Isa, Lane, 3>([](auto a, auto b, auto c) {
                return multiplyAccumulateHigh(dot(c, c), a, b);
            });
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return Of<decltype(a), uint8_t>::fromSaturated(a, b); });
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return Of<decltype(a), int8_t>::fromSaturated(a, b); });
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return Of<decltype(a), uint8_t>::fromTruncated(a, b); });
            checkWide<Isa, Lane, 2>([](auto a, auto b) {
                return Of<decltype(a), uint8_t>::template fromRounded<3>(a, b);
            });
            const uint32_t kCounts2[] = {0u, 1u, 7u, 15u};
            for (uint32_t count : kCounts2)
                checkWide<Isa, Lane, 1>([count](auto a) { return shiftRightRound(a, count); });
            checkWide<Isa, Lane, 1>([](auto a) {
                const Of<decltype(a), uint16_t> indices = asUnsigned(a) & Of<decltype(a), uint16_t>::splat(15);
                static constexpr int16_t kTable[16] = {9, -8, 7, -6, 5, -4, 3, -2, 1, 0, 32767, -32768, 100, 200, 300, 400};
                return gather(kTable, indices);
            });
        }
        if constexpr (isSame<Lane, int32_t>) {
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return Of<decltype(a), int16_t>::fromSaturated(a, b); });
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return Of<decltype(a), uint16_t>::fromSaturated(a, b); });
            checkWide<Isa, Lane, 2>([](auto a, auto b) { return Of<decltype(a), uint16_t>::fromTruncated(a, b); });
            checkWide<Isa, Lane, 2>([](auto a, auto b) {
                return Of<decltype(a), int16_t>::template fromRounded<12>(a, b);
            });
            checkWide<Isa, Lane, 2>([](auto a, auto b) {
                const decltype(a) bound = decltype(a)::splat(INT32_MAX - 2048);
                return Of<decltype(a), int16_t>::template fromRoundedInRange<12>(min(a, bound), min(b, bound));
            });
            checkWide<Isa, Lane, 1>([](auto a) { return shiftRightRound<1>(a); });
            checkWide<Isa, Lane, 1>([](auto a) { return shiftRightRound<12>(a); });
            const uint32_t kCounts3[] = {0u, 1u, 12u, 31u};
            for (uint32_t count : kCounts3)
                checkWide<Isa, Lane, 1>([count](auto a) { return shiftRightRound(a, count); });
            checkWide<Isa, Lane, 1>([](auto a) { return Of<decltype(a), float>::from(a); });
        }
    }
}

// The bytes of the transposes of vectors of two blocks: of eight of 16-bit lanes, and of four of 32-bit lanes and of
// the halves of eight of bytes.
struct WideMoves {
    WideLanes<uint8_t> rows[8];
    WideLanes<uint8_t> rest[12];
};

// The bytes of sixteen samples of each type that vectors of two blocks load and store.
struct WidePixels {
    WideLanes<uint8_t> loaded;
    WideLanes<uint8_t> loadedWide;
    uint8_t stored[16];
    uint16_t storedWide[16];
    WideLanes<uint8_t> widened;
    WideLanes<uint8_t> widenedSigned;
};

// The moves of whole vectors: loads and stores of two places, transposes, and the conversions of floats.
template <typename Isa>
void checkWideMoves() {
    const WideLanes<int16_t> x = wideFrom<int16_t>(0, 1);
    const WideLanes<int16_t> y = wideFrom<int16_t>(3, 1);
    using V = SimdVector<Isa, int16_t>;
    const V v = V::loadBlocks(x.values, y.values);
    // A vector of two blocks combines from the vectors of its blocks, and splits into them.
    using Narrow = SimdVector<typename Isa::Narrow, int16_t>;
    const V combined = V::fromBlocks(Narrow::load(x.values), Narrow::load(y.values));
    CHECK(prMemEquals(bytesOfResult(combined).values, bytesOfResult(v).values, 32));
    int16_t lowBlock[8] = {};
    int16_t highBlock[8] = {};
    v.lowBlock().store(lowBlock);
    v.highBlock().store(highBlock);
    CHECK(prMemEquals(lowBlock, x.values, 16));
    CHECK(prMemEquals(highBlock, y.values, 16));
    int16_t low[8] = {};
    int16_t high[8] = {};
    v.storeBlocks(low, high);
    for (uint32_t i = 0; i < 8; ++i) {
        CHECK(low[i] == x.values[i]);
        CHECK(high[i] == y.values[i]);
    }
    const auto transposed = [&]<typename On>() {
        SimdVector<On, int16_t> rows[8];
        for (uint32_t r = 0; r < 8; ++r)
            rows[r] = SimdVector<On, int16_t>::load(wideFrom<int16_t>(r, 1).values);
        transpose(rows);
        WideLanes<uint8_t> out[8];
        for (uint32_t r = 0; r < 8; ++r)
            out[r] = bytesOfResult(rows[r]);
        SimdVector<On, int32_t> quads[4];
        for (uint32_t r = 0; r < 4; ++r)
            quads[r] = SimdVector<On, int32_t>::load(wideFrom<int32_t>(r, 1).values);
        transpose(quads);
        SimdVector<On, uint8_t> bytes[8];
        for (uint32_t r = 0; r < 8; ++r)
            bytes[r] = SimdVector<On, uint8_t>::load(wideFrom<uint8_t>(r, 1).values);
        transposeHalves(bytes);
        WideLanes<uint8_t> rest[12];
        for (uint32_t r = 0; r < 4; ++r)
            rest[r] = bytesOfResult(quads[r]);
        for (uint32_t r = 0; r < 8; ++r)
            rest[4 + r] = bytesOfResult(bytes[r]);
        WideMoves all = {};
        prMemCopy(all.rows, out, sizeof(out));
        prMemCopy(all.rest, rest, sizeof(rest));
        return all;
    };
    // Sixteen samples of each type load and store in order, the bytes saturated from signed lanes.
    const auto pixels = [&]<typename On>() {
        WideLanes<uint8_t> bytes = wideFrom<uint8_t>(2, 1);
        const WideLanes<uint16_t> samples = wideFrom<uint16_t>(4, 1);
        const WideLanes<int16_t> lanes = wideFrom<int16_t>(1, 3);
        WidePixels out = {};
        out.loaded = bytesOfResult(loadPixels<uint8_t, On>(bytes.values));
        out.loadedWide = bytesOfResult(loadPixels<uint16_t, On>(samples.values));
        storePixels(out.stored, SimdVector<On, int16_t>::load(lanes.values));
        storePixels(out.storedWide, SimdVector<On, int16_t>::load(lanes.values));
        out.widened = bytesOfResult(SimdVector<On, int32_t>::loadWidened(samples.values));
        out.widenedSigned = bytesOfResult(SimdVector<On, int32_t>::loadWidened(lanes.values));
        return out;
    };
    const WidePixels pixelsGot = pixels.template operator()<Isa>();
    const WidePixels pixelsExpected = pixels.template operator()<WideReference>();
    CHECK(prMemEquals(&pixelsGot, &pixelsExpected, sizeof(pixelsGot)));
    for (uint32_t i = 0; i < 16; ++i)
        CHECK(pixelsGot.loaded.values[2 * i] == Edges<uint8_t>::kValues[(2 + i) % kEdgeCount<uint8_t>]);
    const WideMoves got = transposed.template operator()<Isa>();
    const WideMoves expected = transposed.template operator()<WideReference>();
    CHECK(prMemEquals(&got, &expected, sizeof(got)));
    // A float converts only within the integers' range: the edges clamped to -2^31 and the greatest float below 2^31.
    const auto within = [](auto a) {
        using F = decltype(a);
        return min(max(a, F::splat(-2147483648.0f)), F::splat(2147483520.0f));
    };
    checkWide<Isa, float, 1>([&](auto a) { return Of<decltype(a), int32_t>::fromRounded(within(a)); });
    checkWide<Isa, float, 1>([&](auto a) { return Of<decltype(a), int32_t>::fromTruncated(within(a)); });
}

template <typename Isa>
void checkWideVectors() {
    static_assert(SimdVector<Isa, uint8_t>::kLanes == 32 && SimdVector<Isa, float>::kLanes == 8);
    checkWideLanes<Isa, uint8_t>();
    checkWideLanes<Isa, int8_t>();
    checkWideLanes<Isa, uint16_t>();
    checkWideLanes<Isa, int16_t>();
    checkWideLanes<Isa, uint32_t>();
    checkWideLanes<Isa, int32_t>();
    checkWideLanes<Isa, float>();
    checkWideMoves<Isa>();
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("vectors of each lane type load, store, splat, widen and narrow, and floats convert to integers and back") {
    checkVectors<SimdScalar>();
    checkVectors<SimdNative>();
}

TEST_CASE("lanes add, subtract, multiply, saturate, shift, bound, compare, select, sum and combine their bits") {
    checkArithmetic<SimdScalar>();
    checkArithmetic<SimdNative>();
}

TEST_CASE("lanes extract, splat, align, zip and unzip, look up, transpose and interleave, and pixels load and store") {
    checkMoves<SimdScalar>();
    checkMoves<SimdNative>();
}

TEST_CASE("vectors of two blocks do in each block what vectors of one do") {
    checkWideVectors<SimdNativeWide>();
    checkWideVectors<SimdDouble<SimdNative>>();
}
