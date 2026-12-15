// AV1's inverse transforms.

#include "av1/src/av1_transform.h"

#include "pr/align.h"
#include "pr/assert.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/simd.h"

namespace pr_impl {

namespace {

// The most entries of the arrays that a block's 1D transforms run on at once.
constexpr uint32_t kMaxEntries = 64 * 64;

// The widest range, in bits, whose transforms compute exactly in 32 bits. Every rotation reads entries of a transform's
// input or outputs of a Hadamard rotation, which are within the range r, of magnitude at most 2^(r - 1). A rotation's
// sum is at most that times 4096 * sqrt(2); ADST4's largest sum, of its four inputs, times 1321 + 2482 + 3344 + 3803 =
// 10950; and the largest scaling, of IDTX16, times 11586. For a range of up to 18 bits, they and the half that rounds
// them stay below 2^31, and wider ranges compute in 64.
constexpr uint32_t kNarrowRange = 18;

// The least N whose DCT of 2^N entries is a function of its own for each type of registers or arrays
// (dctLevelsOutOfLine).
constexpr uint32_t kDctOutOfLine = 5;

template <typename Acc>
int32_t round2(Acc value, uint32_t bits) {
    if (bits == 0)
        return int32_t(value);
    return int32_t((value + (Acc(1) << (bits - 1))) >> bits);
}

// brev (AV1 7.13.2.1): the low `bits` bits of `x` in reverse order.
PR_FORCE_INLINE constexpr uint32_t bitReverse(uint32_t bits, uint32_t x) {
    uint32_t result = 0;
    for (uint32_t i = 0; i < bits; ++i)
        result |= ((x >> i) & 1) << (bits - 1 - i);
    return result;
}

// cos128 and sin128 (AV1 7.13.2.1).
PR_FORCE_INLINE constexpr int32_t cos128(int32_t angle) {
    const int32_t angle2 = angle & 255;
    if (angle2 <= 64)
        return kAv1Cos128Lookup[angle2];
    if (angle2 <= 128)
        return -int32_t(kAv1Cos128Lookup[128 - angle2]);
    if (angle2 <= 192)
        return -int32_t(kAv1Cos128Lookup[angle2 - 128]);
    return kAv1Cos128Lookup[256 - angle2];
}

PR_FORCE_INLINE constexpr int32_t sin128(int32_t angle) {
    return cos128(angle - 64);
}

// A loop's index as a constant, which `unroll` passes to each pass of its body, so that each compiles with its index
// known: the entries that it names, and the angles that it computes from it.
template <uint32_t I>
struct LoopIndex {
    constexpr operator uint32_t() const { return I; }
};

// Runs `body` with each index from 0 to Count - 1, as a LoopIndex, in order.
template <uint32_t Count, uint32_t I = 0, typename Body>
PR_FORCE_INLINE void unroll(const Body& body) {
    if constexpr (I < Count) {
        body(LoopIndex<I>{});
        unroll<Count, I + 1>(body);
    }
}

// A permutation of a transform's entries: entry i takes entry source[ i ] of their copy, negated if negate[ i ].
template <uint32_t Entries>
struct Permutation {
    uint8_t source[Entries];
    bool negate[Entries];
};

// The arrays that a 1D transform runs on, stored by entry. Rotations compute in `Acc`, 32 bits for a range of up to
// kNarrowRange and 64 otherwise.
template <typename Acc>
struct Arrays {
    int32_t* t;
    uint32_t count;
    uint32_t range;                 // r: the bits that a Hadamard rotation clamps to

    int32_t* entry(uint32_t k) const {
        return t + size_t(k) * count;
    }
};

// The butterfly rotation B( a, b, angle, flip, r ) (AV1 7.13.2.1).
template <typename Acc>
void butterfly(const Arrays<Acc>& arrays, uint32_t a, uint32_t b, int32_t angle, bool flip) {
    int32_t* ta = arrays.entry(a);
    int32_t* tb = arrays.entry(b);
    const Acc c = cos128(angle);
    const Acc s = sin128(angle);
    if (flip) {
        for (uint32_t l = 0; l < arrays.count; ++l) {
            const Acc x = ta[l] * c - tb[l] * s;
            const Acc y = ta[l] * s + tb[l] * c;
            ta[l] = round2(y, 12);
            tb[l] = round2(x, 12);
        }
    } else {
        for (uint32_t l = 0; l < arrays.count; ++l) {
            const Acc x = ta[l] * c - tb[l] * s;
            const Acc y = ta[l] * s + tb[l] * c;
            ta[l] = round2(x, 12);
            tb[l] = round2(y, 12);
        }
    }
}

// The Hadamard rotation H( a, b, flip, r ) (AV1 7.13.2.1).
template <typename Acc>
void hadamard(const Arrays<Acc>& arrays, uint32_t a, uint32_t b, bool flip) {
    if (flip) {
        const uint32_t swap = a;
        a = b;
        b = swap;
    }
    int32_t* ta = arrays.entry(a);
    int32_t* tb = arrays.entry(b);
    const int32_t low = -(1 << (arrays.range - 1));
    const int32_t high = (1 << (arrays.range - 1)) - 1;
    for (uint32_t l = 0; l < arrays.count; ++l) {
        const int32_t x = ta[l];
        const int32_t y = tb[l];
        ta[l] = clamp(x + y, low, high);
        tb[l] = clamp(x - y, low, high);
    }
}

// Sets entry i of the arrays to entry source[ i ] of their copy, negated if negate[ i ].
template <typename Acc>
void permute(const Arrays<Acc>& arrays, uint32_t entries, const uint8_t* source, const bool* negate) {
    int32_t copy[kMaxEntries];
    const size_t count = arrays.count;
    prMemCopy(copy, arrays.t, entries * count * sizeof(int32_t));
    for (uint32_t i = 0; i < entries; ++i) {
        const int32_t* from = copy + source[i] * count;
        int32_t* to = arrays.entry(i);
        if (negate[i]) {
            for (size_t l = 0; l < count; ++l)
                to[l] = -from[l];
        } else {
            prMemCopy(to, from, count * sizeof(int32_t));
        }
    }
}

template <typename Acc, uint32_t Entries>
void permute(const Arrays<Acc>& arrays, const Permutation<Entries>& permutation) {
    permute(arrays, Entries, permutation.source, permutation.negate);
}

// The arrays that a 1D transform runs on, four at a time in registers: lanes[k] holds entry k of the four. Rotations
// compute in 32 bits, so the range is at most kNarrowRange.
struct Registers {
    I32x4* lanes;
    I32x4 low;                      // the range's bounds, which a Hadamard rotation clamps to
    I32x4 high;
};

PR_FORCE_INLINE void butterfly(const Registers& registers, uint32_t a, uint32_t b, int32_t angle, bool flip) {
    const I32x4 c = I32x4::splat(cos128(angle));
    const I32x4 s = I32x4::splat(sin128(angle));
    const I32x4 ta = registers.lanes[a];
    const I32x4 tb = registers.lanes[b];
    const I32x4 x = shiftRightRound<12>(ta * c - tb * s);
    const I32x4 y = shiftRightRound<12>(ta * s + tb * c);
    registers.lanes[a] = flip ? y : x;
    registers.lanes[b] = flip ? x : y;
}

PR_FORCE_INLINE void hadamard(const Registers& registers, uint32_t a, uint32_t b, bool flip) {
    if (flip) {
        const uint32_t swap = a;
        a = b;
        b = swap;
    }
    const I32x4 x = registers.lanes[a];
    const I32x4 y = registers.lanes[b];
    registers.lanes[a] = clamp(x + y, registers.low, registers.high);
    registers.lanes[b] = clamp(x - y, registers.low, registers.high);
}

template <uint32_t Entries>
PR_FORCE_INLINE void permute(const Registers& registers, const Permutation<Entries>& permutation) {
    I32x4 copy[Entries];
    unroll<Entries>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { copy[i] = registers.lanes[i]; });
    const I32x4 zero = I32x4::splat(0);
    unroll<Entries>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
        const I32x4 from = copy[permutation.source[i]];
        registers.lanes[i] = permutation.negate[i] ? zero - from : from;
    });
}

// The arrays that a 1D transform runs on, eight at a time in registers of 16-bit lanes: lanes[k] holds entry k of the
// eight. The range is 16 bits, to which a Hadamard rotation saturates. A rotation multiplies and adds in 32 bits and
// saturates its rounded sum to 16, which a conforming stream's values fit, as they fit the range.
//
// If `half`, the transform's inputs past its first half are zero. Each first rotation of each level of a DCT then reads
// one of them, at its odd entry, and so is two products of the other entry, each in one rounding multiply.
struct Registers16 {
    I16x8* lanes;
    bool half;
};

// Returns Round2( a * c + b * d, 12 ), computed in 32 bits, saturated to 16.
PR_FORCE_INLINE I16x8 rotate(I16x8 a, int32_t c, I16x8 b, int32_t d) {
    return I16x8::fromRounded<12>(multiplyAddLow(a, int16_t(c), b, int16_t(d)),
        multiplyAddHigh(a, int16_t(c), b, int16_t(d)));
}

PR_FORCE_INLINE void butterfly(const Registers16& registers, uint32_t a, uint32_t b, int32_t angle, bool flip) {
    const int32_t c = cos128(angle);
    const int32_t s = sin128(angle);
    const I16x8 ta = registers.lanes[a];
    const I16x8 tb = registers.lanes[b];
    const I16x8 x = rotate(ta, c, tb, -s);
    const I16x8 y = rotate(ta, s, tb, c);
    registers.lanes[a] = flip ? y : x;
    registers.lanes[b] = flip ? x : y;
}

// The first rotation of a level of a DCT, whose odd entry holds an input past the first half: zero if the registers are
// `half`. An angle of a first rotation is not a multiple of 64, so 8 cos128 and 8 sin128 fit 16 bits.
PR_FORCE_INLINE void firstButterfly(const Registers16& registers, uint32_t a, uint32_t b, int32_t angle, bool flip) {
    if (!registers.half) {
        butterfly(registers, a, b, angle, flip);
        return;
    }
    PR_ASSERT((angle & 63) != 0 && ((a ^ b) & 1) != 0);
    const int32_t c = cos128(angle);
    const int32_t s = sin128(angle);
    // x = a cos - b sin and y = a sin + b cos, of whichever of a and b is not zero.
    I16x8 x;
    I16x8 y;
    if ((a & 1) == 0) {
        const I16x8 t = registers.lanes[a];
        x = multiplyRoundHigh(t, I16x8::splat(int16_t(8 * c)));
        y = multiplyRoundHigh(t, I16x8::splat(int16_t(8 * s)));
    } else {
        const I16x8 t = registers.lanes[b];
        x = multiplyRoundHigh(t, I16x8::splat(int16_t(-8 * s)));
        y = multiplyRoundHigh(t, I16x8::splat(int16_t(8 * c)));
    }
    registers.lanes[a] = flip ? y : x;
    registers.lanes[b] = flip ? x : y;
}

PR_FORCE_INLINE void hadamard(const Registers16& registers, uint32_t a, uint32_t b, bool flip) {
    if (flip) {
        const uint32_t swap = a;
        a = b;
        b = swap;
    }
    const I16x8 x = registers.lanes[a];
    const I16x8 y = registers.lanes[b];
    registers.lanes[a] = addSaturate(x, y);
    registers.lanes[b] = subSaturate(x, y);
}

template <uint32_t Entries>
PR_FORCE_INLINE void permute(const Registers16& registers, const Permutation<Entries>& permutation) {
    I16x8 copy[Entries];
    unroll<Entries>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { copy[i] = registers.lanes[i]; });
    const I16x8 zero = I16x8::splat(0);
    unroll<Entries>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
        const I16x8 from = copy[permutation.source[i]];
        registers.lanes[i] = permutation.negate[i] ? subSaturate(zero, from) : from;
    });
}

// The inverse ADST4 process (AV1 7.13.2.6) in registers.
PR_FORCE_INLINE void inverseAdst4(const Registers& registers) {
    I32x4* t = registers.lanes;
    const I32x4 sinPi19 = I32x4::splat(1321);
    const I32x4 sinPi29 = I32x4::splat(2482);
    const I32x4 sinPi39 = I32x4::splat(3344);
    const I32x4 sinPi49 = I32x4::splat(3803);
    I32x4 s0 = sinPi19 * t[0];
    I32x4 s1 = sinPi29 * t[0];
    I32x4 s2 = sinPi39 * t[1];
    I32x4 s3 = sinPi49 * t[2];
    const I32x4 s4 = sinPi19 * t[2];
    const I32x4 s5 = sinPi29 * t[3];
    const I32x4 s6 = sinPi49 * t[3];
    const I32x4 b7 = t[0] - t[2] + t[3];
    s0 = s0 + s3;
    s1 = s1 - s4;
    s3 = s2;
    s2 = sinPi39 * b7;
    s0 = s0 + s5;
    s1 = s1 - s6;
    t[0] = shiftRightRound<12>(s0 + s3);
    t[1] = shiftRightRound<12>(s1 + s3);
    t[2] = shiftRightRound<12>(s2);
    t[3] = shiftRightRound<12>(s0 + s1 - s3);
}

// The inverse ADST input and output array permutation processes (AV1 7.13.2.4, 7.13.2.5) of 2^N entries.
template <uint32_t N>
constexpr Permutation<(1u << N)> adstInputPermutation() {
    constexpr uint32_t n0 = 1u << N;
    Permutation<n0> out = {};
    for (uint32_t i = 0; i < n0; ++i)
        out.source[i] = uint8_t((i & 1) != 0 ? i - 1 : n0 - i - 1);
    return out;
}

template <uint32_t N>
constexpr Permutation<(1u << N)> adstOutputPermutation() {
    constexpr uint32_t n0 = 1u << N;
    Permutation<n0> out = {};
    for (uint32_t i = 0; i < n0; ++i) {
        const uint32_t a = (i >> 3) & 1;
        const uint32_t b = ((i >> 2) & 1) ^ ((i >> 3) & 1);
        const uint32_t c = ((i >> 1) & 1) ^ ((i >> 2) & 1);
        const uint32_t d = (i & 1) ^ ((i >> 1) & 1);
        out.source[i] = uint8_t(((d << 3) | (c << 2) | (b << 1) | a) >> (4 - N));
        out.negate[i] = (i & 1) != 0;
    }
    return out;
}

template <uint32_t N, typename A>
PR_FORCE_INLINE void permuteAdstInput(const A& arrays) {
    static constexpr Permutation<(1u << N)> kPermutation = adstInputPermutation<N>();
    permute(arrays, kPermutation);
}

template <uint32_t N, typename A>
PR_FORCE_INLINE void permuteAdstOutput(const A& arrays) {
    static constexpr Permutation<(1u << N)> kPermutation = adstOutputPermutation<N>();
    permute(arrays, kPermutation);
}

// The inverse ADST4 process (AV1 7.13.2.6).
template <typename Acc>
void inverseAdst4(const Arrays<Acc>& arrays) {
    constexpr Acc kSinPi19 = 1321;
    constexpr Acc kSinPi29 = 2482;
    constexpr Acc kSinPi39 = 3344;
    constexpr Acc kSinPi49 = 3803;
    int32_t* t0 = arrays.entry(0);
    int32_t* t1 = arrays.entry(1);
    int32_t* t2 = arrays.entry(2);
    int32_t* t3 = arrays.entry(3);
    for (uint32_t l = 0; l < arrays.count; ++l) {
        Acc s0 = kSinPi19 * t0[l];
        Acc s1 = kSinPi29 * t0[l];
        Acc s2 = kSinPi39 * t1[l];
        Acc s3 = kSinPi49 * t2[l];
        const Acc s4 = kSinPi19 * t2[l];
        const Acc s5 = kSinPi29 * t3[l];
        const Acc s6 = kSinPi49 * t3[l];
        const Acc a7 = Acc(t0[l]) - t2[l];
        const Acc b7 = a7 + t3[l];
        s0 = s0 + s3;
        s1 = s1 - s4;
        s3 = s2;
        s2 = kSinPi39 * b7;
        s0 = s0 + s5;
        s1 = s1 - s6;
        const Acc x0 = s0 + s3;
        const Acc x1 = s1 + s3;
        const Acc x2 = s2;
        const Acc x3 = s0 + s1 - s3;
        t0[l] = round2(x0, 12);
        t1[l] = round2(x1, 12);
        t2[l] = round2(x2, 12);
        t3[l] = round2(x3, 12);
    }
}

// The inverse ADST8 process (AV1 7.13.2.7).
template <typename A>
PR_FORCE_INLINE void inverseAdst8(const A& a, bool permuted) {
    if (!permuted)
        permuteAdstInput<3>(a);
    unroll<4>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { butterfly(a, 2 * i, 2 * i + 1, int32_t(60 - 16 * i), true); });
    unroll<4>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { hadamard(a, i, 4 + i, false); });
    unroll<2>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { butterfly(a, 4 + 3 * i, 5 + i, 48 - 32 * int32_t(i), true); });
    unroll<2>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
        unroll<2>([&](uint32_t j) PR_FORCE_INLINE_LAMBDA { hadamard(a, 4 * j + i, 2 + 4 * j + i, false); });
    });
    unroll<2>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { butterfly(a, 2 + 4 * i, 3 + 4 * i, 32, true); });
    permuteAdstOutput<3>(a);
}

// The inverse ADST16 process (AV1 7.13.2.8).
template <typename A>
PR_FORCE_INLINE void inverseAdst16(const A& a, bool permuted) {
    if (!permuted)
        permuteAdstInput<4>(a);
    unroll<8>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { butterfly(a, 2 * i, 2 * i + 1, int32_t(62 - 8 * i), true); });
    unroll<8>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { hadamard(a, i, 8 + i, false); });
    unroll<2>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
        butterfly(a, 8 + 2 * i, 9 + 2 * i, 56 - 32 * int32_t(i), true);
        butterfly(a, 13 + 2 * i, 12 + 2 * i, 8 + 32 * int32_t(i), true);
    });
    unroll<4>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
        unroll<2>([&](uint32_t j) PR_FORCE_INLINE_LAMBDA { hadamard(a, 8 * j + i, 4 + 8 * j + i, false); });
    });
    unroll<2>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
        unroll<2>([&](uint32_t j) PR_FORCE_INLINE_LAMBDA {
            butterfly(a, 4 + 8 * j + 3 * i, 5 + 8 * j + i, 48 - 32 * int32_t(i), true);
        });
    });
    unroll<2>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
        unroll<4>([&](uint32_t j) PR_FORCE_INLINE_LAMBDA { hadamard(a, 4 * j + i, 2 + 4 * j + i, false); });
    });
    unroll<4>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { butterfly(a, 2 + 4 * i, 3 + 4 * i, 32, true); });
    permuteAdstOutput<4>(a);
}

// Multiplies each entry by `factor` and rounds off `bits` (AV1 7.13.2.11 to 7.13.2.14, and the scaling of a rectangular
// block's rows).
template <typename Acc>
void scale(int32_t* t, size_t entries, int32_t factor, uint32_t bits) {
    for (size_t i = 0; i < entries; ++i)
        t[i] = round2(Acc(t[i]) * factor, bits);
}

// Multiplies each of the `entries` entries by `factor` and rounds off Bits, in 32 bits: scale( ) for a range of at most
// kNarrowRange. `entries` is a multiple of 4.
template <int32_t Bits>
void scaleNarrow(int32_t* t, size_t entries, int32_t factor) {
    PR_ASSERT(entries % 4 == 0);
    const I32x4 multiplier = I32x4::splat(factor);
    for (size_t i = 0; i < entries; i += 4) {
        const I32x4 product = I32x4::load(t + i) * multiplier;
        if constexpr (Bits == 0)
            product.store(t + i);
        else
            shiftRightRound<Bits>(product).store(t + i);
    }
}

// Scales as scale( ) does, in 32 bits if entries within `range` bits allow, in vectors if there are a multiple of 4.
void scaleIn(uint32_t range, int32_t* t, size_t entries, int32_t factor, uint32_t bits) {
    if (range > kNarrowRange) {
        scale<int64_t>(t, entries, factor, bits);
    } else if (entries % 4 != 0) {
        scale<int32_t>(t, entries, factor, bits);
    } else if (bits == 12) {
        scaleNarrow<12>(t, entries, factor);
    } else {
        PR_ASSERT(bits == 0);
        scaleNarrow<0>(t, entries, factor);
    }
}

// The first rotation of a level of a DCT on arrays that do not track their zeros, a rotation as any other.
template <typename A>
PR_FORCE_INLINE void firstButterfly(const A& a, uint32_t x, uint32_t y, int32_t angle, bool flip) {
    butterfly(a, x, y, angle, flip);
}

// The rotations of the inverse DCT process (AV1 7.13.2.3) after its input permutation, level by level. A DCT of 2^m
// entries is the DCT of 2^(m - 1) on its first half, the rotations of its odd inputs on its second half, which do not
// read the first, and the Hadamard rotations that combine the two. The specification orders the levels' rotations by
// stage, across all of them; each rotation reads only those of its own level, and the combinations those of the levels
// below, so running a level after the levels below it computes the same values, with only one level's entries live at
// once while it runs. The first rotations of each level read only the transform's inputs. Each loop unrolls, so that
// its entries and angles are constants.
//
// The rotations of the odd inputs of the level of 2^m entries, on entries 2^(m - 1) to 2^m - 1.
template <uint32_t M, typename A>
PR_FORCE_INLINE void dctOddLevel(const A& a) {
    if constexpr (M == 3) {
        unroll<2>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
            firstButterfly(a, 4 + i, 7 - i, 56 - 32 * int32_t(i), false);
        });
        unroll<2>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { hadamard(a, 4 + 2 * i, 5 + 2 * i, i != 0); });
        butterfly(a, 6, 5, 32, true);
    } else if constexpr (M == 4) {
        unroll<4>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
            firstButterfly(a, 8 + i, 15 - i, 12 + int32_t(bitReverse(2, 3 - i) << 4), false);
        });
        unroll<4>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { hadamard(a, 8 + 2 * i, 9 + 2 * i, (i & 1) != 0); });
        unroll<2>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { butterfly(a, 14 - i, 9 + i, 48 + 64 * int32_t(i), true); });
        unroll<2>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
            unroll<2>([&](uint32_t j) PR_FORCE_INLINE_LAMBDA { hadamard(a, 8 + 4 * i + j, 11 + 4 * i - j, i != 0); });
        });
        unroll<2>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { butterfly(a, 13 - i, 10 + i, 32, true); });
    } else if constexpr (M == 5) {
        unroll<8>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
            firstButterfly(a, 16 + i, 31 - i, 6 + int32_t(bitReverse(3, 7 - i) << 3), false);
        });
        unroll<8>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { hadamard(a, 16 + 2 * i, 17 + 2 * i, (i & 1) != 0); });
        unroll<2>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
            unroll<2>([&](uint32_t j) PR_FORCE_INLINE_LAMBDA {
                butterfly(a, 30 - 4 * i - j, 17 + 4 * i + j, 24 + int32_t(j << 6) + int32_t((1 - i) << 5), true);
            });
        });
        unroll<4>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
            unroll<2>([&](uint32_t j) PR_FORCE_INLINE_LAMBDA {
                hadamard(a, 16 + 4 * i + j, 19 + 4 * i - j, (i & 1) != 0);
            });
        });
        unroll<4>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
            butterfly(a, 29 - i, 18 + i, 48 + int32_t(i >> 1) * 64, true);
        });
        unroll<2>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
            unroll<4>([&](uint32_t j) PR_FORCE_INLINE_LAMBDA {
                hadamard(a, 16 + i * 8 + j, 23 + i * 8 - j, i != 0);
            });
        });
        unroll<4>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { butterfly(a, 27 - i, 20 + i, 32, true); });
    } else {
        static_assert(M == 6, "the levels of a DCT of up to 64 entries");
        unroll<16>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
            firstButterfly(a, 32 + i, 63 - i, 63 - 4 * int32_t(bitReverse(4, i)), false);
        });
        unroll<16>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { hadamard(a, 32 + i * 2, 33 + i * 2, (i & 1) != 0); });
        unroll<4>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
            unroll<2>([&](uint32_t j) PR_FORCE_INLINE_LAMBDA {
                butterfly(a, 62 - i * 4 - j, 33 + i * 4 + j, 60 - 16 * int32_t(bitReverse(2, i)) + 64 * int32_t(j), true);
            });
        });
        unroll<8>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
            unroll<2>([&](uint32_t j) PR_FORCE_INLINE_LAMBDA {
                hadamard(a, 32 + i * 4 + j, 35 + i * 4 - j, (i & 1) != 0);
            });
        });
        unroll<2>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
            unroll<4>([&](uint32_t j) PR_FORCE_INLINE_LAMBDA {
                butterfly(a, 61 - i * 8 - j, 34 + i * 8 + j, 56 - int32_t(i) * 32 + int32_t(j >> 1) * 64, true);
            });
        });
        unroll<4>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
            unroll<4>([&](uint32_t j) PR_FORCE_INLINE_LAMBDA {
                hadamard(a, 32 + 8 * i + j, 39 + 8 * i - j, (i & 1) != 0);
            });
        });
        unroll<8>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { butterfly(a, 59 - i, 36 + i, i < 4 ? 48 : 112, true); });
        unroll<8>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
            hadamard(a, 32 + i, 47 - i, false);
            hadamard(a, 48 + i, 63 - i, true);
        });
        unroll<8>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { butterfly(a, 55 - i, 40 + i, 32, true); });
    }
}

// The odd level of 64 entries, out of line. Its entries outnumber any processor's registers, so they live in memory
// whether or not it inlines, and the optimizer compiles the DCT of 64 entries as two functions of half its size.
template <uint32_t M, typename A>
PR_NOINLINE void dctOddLevelOutOfLine(const A& a) {
    dctOddLevel<M>(a);
}

template <uint32_t N, typename A>
void dctLevelsOutOfLine(const A& a);

// The DCT of 2^N entries, for N from 2 to 6: the levels from the smallest up.
template <uint32_t N, typename A>
PR_FORCE_INLINE void dctLevels(const A& a) {
    if constexpr (N == 2) {
        unroll<2>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
            firstButterfly(a, 2 * i, 2 * i + 1, 32 + 16 * int32_t(i), i == 0);
        });
        unroll<2>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { hadamard(a, i, 3 - i, false); });
    } else {
        if constexpr (N - 1 >= kDctOutOfLine)
            dctLevelsOutOfLine<N - 1>(a);
        else
            dctLevels<N - 1>(a);
        if constexpr (N == 6)
            dctOddLevelOutOfLine<N>(a);
        else
            dctOddLevel<N>(a);
        constexpr uint32_t kHalf = 1u << (N - 1);
        unroll<kHalf>([&](uint32_t i) PR_FORCE_INLINE_LAMBDA { hadamard(a, i, 2 * kHalf - 1 - i, false); });
    }
}

// The DCT of 2^N entries, out of line, for N of kDctOutOfLine and up. Like the odd level of 64 entries, their entries
// outnumber any processor's registers, so they live in memory whether or not the DCT inlines. Each pass that runs one
// calls this one copy for its registers' type rather than inlining its own, since the optimizer's time grows faster
// than the size of what it compiles, and the DCTs of these sizes are the largest functions that the passes would
// inline.
template <uint32_t N, typename A>
PR_NOINLINE void dctLevelsOutOfLine(const A& a) {
    dctLevels<N>(a);
}

// The lattices of the 1D transforms of 2^N entries, as types: a pass that runs one is instantiated for it alone, and a
// function that runs any of them chooses a type for its size. Each runs its rotations on registers or arrays `a`.
template <uint32_t N>
struct DctLattice {
    static constexpr uint32_t kEntries = 1u << N;

    template <typename A>
    PR_FORCE_INLINE void operator()(const A& a) const {
        if constexpr (N >= kDctOutOfLine)
            dctLevelsOutOfLine<N>(a);
        else
            dctLevels<N>(a);
    }
};

template <uint32_t N>
struct AdstLattice {
    static constexpr uint32_t kEntries = 1u << N;

    template <typename A>
    PR_FORCE_INLINE void operator()(const A& a) const {
        static_assert(N >= 2 && N <= 4, "the ADSTs of 4 to 16 entries");
        if constexpr (N == 2)
            inverseAdst4(a);
        else if constexpr (N == 3)
            inverseAdst8(a, true);
        else
            inverseAdst16(a, true);
    }
};

// Runs the DCT lattice of 2^N entries on arrays, a function of its own for each size and type of arrays.
template <uint32_t N, typename A>
PR_NOINLINE void dctArrays(const A& a) {
    DctLattice<N>{}(a);
}

// The DCT and the ADST of `permuted` arrays skip their input permutation, which inputOrder( ) gave them already.
template <typename Acc>
void inverseDct(int32_t* t, uint32_t count, uint32_t n, uint32_t range, bool permuted) {
    PR_ASSERT(n >= 2 && n <= 6);
    const Arrays<Acc> arrays = {.t = t, .count = count, .range = range};
    const Arrays<Acc>& a = arrays;

    // The inverse DCT array permutation process (AV1 7.13.2.2).
    if (!permuted) {
        uint8_t source[64];
        bool negate[64] = {};
        for (uint32_t i = 0; i < (1u << n); ++i)
            source[i] = uint8_t(bitReverse(n, i));
        permute(a, 1u << n, source, negate);
    }

    switch (n) {
        case 2:
            dctArrays<2>(a);
            break;
        case 3:
            dctArrays<3>(a);
            break;
        case 4:
            dctArrays<4>(a);
            break;
        case 5:
            dctArrays<5>(a);
            break;
        default:
            dctArrays<6>(a);
            break;
    }
}

template <typename Acc>
void inverseAdst(int32_t* t, uint32_t count, uint32_t n, uint32_t range, bool permuted) {
    PR_ASSERT(n >= 2 && n <= 4);
    const Arrays<Acc> arrays = {.t = t, .count = count, .range = range};
    if (n == 2)
        inverseAdst4(arrays);
    else if (n == 3)
        inverseAdst8(arrays, permuted);
    else
        inverseAdst16(arrays, permuted);
}

// Runs Lattice on `count` arrays of its entries, stored by entry, four arrays at a time in registers, whose Hadamard
// rotations clamp to `range` bits. `count` is a multiple of 4.
//
// This pass and the others in registers are each a function of their own for each lattice, which inlines into it alone:
// an optimizer's time grows faster than the size of the function that it compiles.
template <typename Lattice>
PR_NOINLINE void inRegisters(int32_t* t, uint32_t count, uint32_t range) {
    constexpr uint32_t Entries = Lattice::kEntries;
    const Lattice lattice;
    PR_ASSERT(count % 4 == 0);
    const I32x4 low = I32x4::splat(-(1 << (range - 1)));
    const I32x4 high = I32x4::splat((1 << (range - 1)) - 1);
    for (uint32_t l = 0; l < count; l += 4) {
        I32x4 lanes[Entries];
        for (uint32_t k = 0; k < Entries; ++k)
            lanes[k] = I32x4::load(t + size_t(k) * count + l);
        lattice(Registers{.lanes = lanes, .low = low, .high = high});
        for (uint32_t k = 0; k < Entries; ++k)
            lanes[k].store(t + size_t(k) * count + l);
    }
}

// The inverse identity transform process (AV1 7.13.2.15) in registers, for N from 2 to 5.
template <uint32_t N>
struct IdentityLattice {
    static constexpr uint32_t kEntries = 1u << N;

    PR_FORCE_INLINE void operator()(const Registers& registers) const {
        static_assert(N >= 2 && N <= 5, "the identity transforms of 4 to 32 entries");
        for (uint32_t k = 0; k < kEntries; ++k) {
            const I32x4 x = registers.lanes[k];
            if constexpr (N == 2)
                registers.lanes[k] = shiftRightRound<12>(x * I32x4::splat(5793));
            else if constexpr (N == 3)
                registers.lanes[k] = x + x;
            else if constexpr (N == 4)
                registers.lanes[k] = shiftRightRound<12>(x * I32x4::splat(11586));
            else
                registers.lanes[k] = x * I32x4::splat(4);
        }
    }
};

// The row transforms of a block of a narrow range, which are not Walsh-Hadamard transforms, from its coefficients to
// the columns' arrays (AV1 7.13.3).
template <typename Value>
struct RowPass {
    const int32_t* coefficients;    // in rows of `stride`
    uint32_t stride;                // Min(32, w): the coefficients' columns, past which they are zero
    uint32_t rowCount;              // the rows to transform, a multiple of the rows that run at a time
    bool rectangular;               // whether the rows scale by 1 / sqrt(2) first
    uint32_t shift;                 // the bits that the rows' outputs round off
    uint32_t range;                 // the rows' range
    uint32_t columnRange;           // the range that the rows' outputs clamp to
    const uint8_t* rowOrder;        // the entry of each input of a row's transform, as inputOrder( ) gives it
    const uint8_t* columnOrder;     // the entry of each row in the columns' arrays
    Value* columns;                 // the columns' arrays, stored by entry, in rows of the block's width
};

// Runs Lattice on the rows of `pass`, four rows at a time in registers. Each 4 by 4 tile of the coefficients transposes
// as it loads, so that a lane holds a row, and each tile of the outputs transposes back as it stores, so that a vector
// holds four of a row's outputs. The outputs clamp to the columns' range, so columns of 16 bits store them narrowed as
// they are.
template <typename Lattice, typename Value>
PR_NOINLINE void rowsInRegisters(const RowPass<Value>& pass) {
    constexpr uint32_t Entries = Lattice::kEntries;
    const Lattice lattice;
    PR_ASSERT(pass.rowCount % 4 == 0);
    const I32x4 low = I32x4::splat(-(1 << (pass.range - 1)));
    const I32x4 high = I32x4::splat((1 << (pass.range - 1)) - 1);
    const I32x4 columnLow = I32x4::splat(-(1 << (pass.columnRange - 1)));
    const I32x4 columnHigh = I32x4::splat((1 << (pass.columnRange - 1)) - 1);
    const I32x4 zero = I32x4::splat(0);
    const I32x4 rectangularScale = I32x4::splat(2896);
    const size_t stride = pass.stride;
    for (uint32_t l = 0; l < pass.rowCount; l += 4) {
        I32x4 lanes[Entries];
        const int32_t* rows = pass.coefficients + l * stride;
        for (uint32_t j = 0; j < Entries; j += 4) {
            I32x4 tile[4] = {zero, zero, zero, zero};
            if (j < stride) {
                for (uint32_t c = 0; c < 4; ++c)
                    tile[c] = I32x4::load(rows + c * stride + j);
                transpose(tile);
                if (pass.rectangular) {
                    for (I32x4& v : tile)
                        v = shiftRightRound<12>(v * rectangularScale);
                }
            }
            for (uint32_t c = 0; c < 4; ++c)
                lanes[pass.rowOrder[j + c]] = tile[c];
        }
        lattice(Registers{.lanes = lanes, .low = low, .high = high});
        for (uint32_t k = 0; k < Entries; k += 4) {
            I32x4 tile[4];
            for (uint32_t c = 0; c < 4; ++c)
                tile[c] = clamp(shiftRightRound(lanes[k + c], pass.shift), columnLow, columnHigh);
            transpose(tile);
            for (uint32_t r = 0; r < 4; ++r) {
                Value* out = pass.columns + size_t(pass.columnOrder[l + r]) * Entries + k;
                if constexpr (sizeof(Value) == sizeof(int16_t))
                    I16x8::fromTruncated(tile[r], tile[r]).storeLow(out);
                else
                    tile[r].store(out);
            }
        }
    }
}

// The 1D transforms of a 2D transform type's rows or columns.
enum {
    Kind_Dct,
    Kind_Adst,
    Kind_Identity,
};
typedef uint8_t Kind;

// Returns the 1D transform of `txType`'s rows if `rows`, and of its columns otherwise (AV1 7.13.3).
Kind kindFromTxType(Av1TxType txType, bool rows) {
    switch (txType) {
        case Av1TxType_DctDct:
            return Kind_Dct;
        case Av1TxType_AdstDct:
        case Av1TxType_FlipadstDct:
            return rows ? Kind_Dct : Kind_Adst;
        case Av1TxType_DctAdst:
        case Av1TxType_DctFlipadst:
            return rows ? Kind_Adst : Kind_Dct;
        case Av1TxType_AdstAdst:
        case Av1TxType_FlipadstFlipadst:
        case Av1TxType_AdstFlipadst:
        case Av1TxType_FlipadstAdst:
            return Kind_Adst;
        case Av1TxType_HDct:
            return rows ? Kind_Dct : Kind_Identity;
        case Av1TxType_HAdst:
        case Av1TxType_HFlipadst:
            return rows ? Kind_Adst : Kind_Identity;
        case Av1TxType_VDct:
            return rows ? Kind_Identity : Kind_Dct;
        case Av1TxType_VAdst:
        case Av1TxType_VFlipadst:
            return rows ? Kind_Identity : Kind_Adst;
        default:
            return Kind_Identity;
    }
}

// The entry of an array of 2^n entries that each input of a 1D transform takes after the transform's input permutation:
// the inverse of the permutation, which the 2D transform applies as it loads the arrays. A DCT's is the input's bits
// reversed; ADST8 and ADST16 set entry i to input i - 1 for an odd i, and to input 2^n - 1 - i for an even i; and the
// rest keep their inputs' order.
struct InputOrders {
    uint8_t dct[7][64];             // by n
    uint8_t adst[5][16];            // by n, of 3 or 4
    uint8_t identity[64];
};

constexpr InputOrders kInputOrders = [] {
    InputOrders orders = {};
    for (uint32_t n = 2; n <= 6; ++n) {
        for (uint32_t i = 0; i < (1u << n); ++i)
            orders.dct[n][i] = uint8_t(bitReverse(n, i));
    }
    for (uint32_t n = 3; n <= 4; ++n) {
        for (uint32_t i = 0; i < (1u << n); ++i)
            orders.adst[n][i] = uint8_t((i & 1) == 0 ? i + 1 : (1u << n) - 1 - i);
    }
    for (uint32_t i = 0; i < 64; ++i)
        orders.identity[i] = uint8_t(i);
    return orders;
}();

// Returns the input order of the 1D transform of `kind` on 2^n entries, or of the Walsh-Hadamard transform if
// `lossless`.
const uint8_t* inputOrder(Kind kind, bool lossless, uint32_t n) {
    if (lossless)
        return kInputOrders.identity;
    if (kind == Kind_Dct)
        return kInputOrders.dct[n];
    if (kind == Kind_Adst && n > 2)
        return kInputOrders.adst[n];
    return kInputOrders.identity;
}

// Runs the 1D transform of `kind`, or the Walsh-Hadamard transform if `lossless`, on `count` arrays of 2^n entries
// whose inputs are in the order of inputOrder( ).
void transform1d(int32_t* t, uint32_t count, uint32_t n, Kind kind, bool lossless, uint32_t whtShift, uint32_t range) {
    if (lossless) {
        av1InverseWalshHadamard(t, count, whtShift);
        return;
    }
    // A narrow range runs four arrays at a time in registers, and a wider one computes in 64 bits in memory.
    const bool narrow = range <= kNarrowRange && count % 4 == 0;
    switch (kind) {
        case Kind_Dct:
            if (!narrow) {
                inverseDct<int64_t>(t, count, n, range, true);
                break;
            }
            switch (n) {
                case 2:
                    inRegisters<DctLattice<2>>(t, count, range);
                    break;
                case 3:
                    inRegisters<DctLattice<3>>(t, count, range);
                    break;
                case 4:
                    inRegisters<DctLattice<4>>(t, count, range);
                    break;
                case 5:
                    inRegisters<DctLattice<5>>(t, count, range);
                    break;
                default:
                    inRegisters<DctLattice<6>>(t, count, range);
                    break;
            }
            break;
        case Kind_Adst:
            if (!narrow) {
                inverseAdst<int64_t>(t, count, n, range, true);
                break;
            }
            switch (n) {
                case 2:
                    inRegisters<AdstLattice<2>>(t, count, range);
                    break;
                case 3:
                    inRegisters<AdstLattice<3>>(t, count, range);
                    break;
                default:
                    inRegisters<AdstLattice<4>>(t, count, range);
                    break;
            }
            break;
        case Kind_Identity:
            av1InverseIdentity(t, count, n, range);
            break;
    }
}

// Runs Lattice on the rows of `pass`, eight rows at a time in registers of 16-bit lanes, as rowsInRegisters( ) does
// four at a time. A coefficient of 8-bit samples is within 16 bits, and the columns' range is 16 bits, which the rows'
// outputs, of 16 bits, are within.
template <typename Lattice>
PR_NOINLINE void rowsInRegisters16(const RowPass<int16_t>& pass) {
    constexpr uint32_t Entries = Lattice::kEntries;
    const Lattice lattice;
    PR_ASSERT(pass.rowCount % 8 == 0 && pass.stride % 8 == 0);
    const I16x8 zero = I16x8::splat(0);
    const size_t stride = pass.stride;
    for (uint32_t l = 0; l < pass.rowCount; l += 8) {
        I16x8 lanes[Entries];
        const int32_t* rows = pass.coefficients + l * stride;
        for (uint32_t j = 0; j < Entries; j += 8) {
            I16x8 tile[8];
            if (j < stride) {
                for (uint32_t r = 0; r < 8; ++r) {
                    const int32_t* from = rows + r * stride + j;
                    tile[r] = I16x8::fromSaturated(I32x4::load(from), I32x4::load(from + 4));
                }
                transpose(tile);
                if (pass.rectangular) {
                    for (I16x8& v : tile)
                        v = rotate(v, 2896, zero, 0);
                }
            } else {
                for (I16x8& v : tile)
                    v = zero;
            }
            for (uint32_t c = 0; c < 8; ++c)
                lanes[pass.rowOrder[j + c]] = tile[c];
        }
        lattice(Registers16{.lanes = lanes, .half = 2 * pass.stride <= Entries});
        for (uint32_t k = 0; k < Entries; k += 8) {
            I16x8 tile[8];
            for (uint32_t c = 0; c < 8; ++c)
                tile[c] = shiftRightRound(lanes[k + c], pass.shift);
            transpose(tile);
            for (uint32_t r = 0; r < 8; ++r)
                tile[r].store(pass.columns + size_t(pass.columnOrder[l + r]) * Entries + k);
        }
    }
}

// Runs Lattice on the `count` columns' arrays of its entries, stored by entry, eight at a time in registers of 16-bit
// lanes, and rounds off their 4 bits. `count` is a multiple of 8. Only the first `inputs` inputs of each array may be
// other than zero, in the order of `order`, a table of inputOrder( ): the rest start as zeros and are not read.
template <typename Lattice>
PR_NOINLINE void columnsInRegisters16(int16_t* t, uint32_t count, const uint8_t* order, uint32_t inputs) {
    constexpr uint32_t Entries = Lattice::kEntries;
    const Lattice lattice;
    PR_ASSERT(count % 8 == 0);
    const I16x8 zero = I16x8::splat(0);
    for (uint32_t l = 0; l < count; l += 8) {
        I16x8 lanes[Entries];
        for (uint32_t i = 0; i < Entries; ++i)
            lanes[order[i]] = i < inputs ? I16x8::load(t + size_t(order[i]) * count + l) : zero;
        lattice(Registers16{.lanes = lanes, .half = 2 * inputs <= Entries});
        for (uint32_t k = 0; k < Entries; ++k)
            shiftRightRound<4>(lanes[k]).store(t + size_t(k) * count + l);
    }
}

// Runs a DCT or an ADST of 2^n entries, n of at least 3, in registers of 16-bit lanes: `run` takes a value of the
// lattice's type.
template <typename Run>
PR_FORCE_INLINE void with16(Kind kind, uint32_t n, Run run) {
    PR_ASSERT(kind != Kind_Identity && n >= 3);
    if (kind == Kind_Adst) {
        if (n == 3)
            run(AdstLattice<3>());
        else
            run(AdstLattice<4>());
        return;
    }
    switch (n) {
        case 3:
            run(DctLattice<3>());
            break;
        case 4:
            run(DctLattice<4>());
            break;
        case 5:
            run(DctLattice<5>());
            break;
        default:
            run(DctLattice<6>());
            break;
    }
}

void transformRows16(const RowPass<int16_t>& pass, Kind kind, uint32_t n) {
    with16(kind, n, [&]<typename Lattice>(Lattice) { rowsInRegisters16<Lattice>(pass); });
}

// Runs the column transforms of 2^n entries of `kind` in 16-bit lanes, whose arrays hold zeros past their first
// `inputs` inputs, which they need not store.
void transformColumns16(int16_t* columns, uint32_t w, Kind kind, uint32_t n, uint32_t inputs) {
    with16(kind, n, [&]<typename Lattice>(Lattice) {
        const uint8_t* order = kind == Kind_Dct ? kInputOrders.dct[n] : kInputOrders.adst[n];
        columnsInRegisters16<Lattice>(columns, w, order, inputs);
    });
}

// Runs the column transforms, or the Walsh-Hadamard transforms if `lossless`, on the columns' arrays, stored by entry
// in rows of w, and writes their outputs to `residual`, less the 4 bits that a block that is not lossless rounds off.
void transformColumns(int32_t* columns, uint32_t w, uint32_t h, uint32_t n, Kind kind, bool lossless, uint32_t range,
        int16_t* residual) {
    transform1d(columns, w, n, kind, lossless, 0, range);
    PR_ASSERT((size_t(w) * h) % 8 == 0);
    for (size_t i = 0; i < size_t(w) * h; i += 8) {
        I32x4 low = I32x4::load(columns + i);
        I32x4 high = I32x4::load(columns + i + 4);
        if (!lossless) {
            low = shiftRightRound<4>(low);
            high = shiftRightRound<4>(high);
        }
        I16x8::fromSaturated(low, high).store(residual + i);
    }
}

// Runs the row transforms of `pass`, of 2^n entries, of `kind`.
template <typename Value>
void transformRows(const RowPass<Value>& pass, Kind kind, uint32_t n) {
    switch (kind) {
        case Kind_Dct:
            switch (n) {
                case 2:
                    rowsInRegisters<DctLattice<2>>(pass);
                    break;
                case 3:
                    rowsInRegisters<DctLattice<3>>(pass);
                    break;
                case 4:
                    rowsInRegisters<DctLattice<4>>(pass);
                    break;
                case 5:
                    rowsInRegisters<DctLattice<5>>(pass);
                    break;
                default:
                    rowsInRegisters<DctLattice<6>>(pass);
                    break;
            }
            break;
        case Kind_Adst:
            switch (n) {
                case 2:
                    rowsInRegisters<AdstLattice<2>>(pass);
                    break;
                case 3:
                    rowsInRegisters<AdstLattice<3>>(pass);
                    break;
                default:
                    rowsInRegisters<AdstLattice<4>>(pass);
                    break;
            }
            break;
        case Kind_Identity:
            switch (n) {
                case 2:
                    rowsInRegisters<IdentityLattice<2>>(pass);
                    break;
                case 3:
                    rowsInRegisters<IdentityLattice<3>>(pass);
                    break;
                case 4:
                    rowsInRegisters<IdentityLattice<4>>(pass);
                    break;
                default:
                    rowsInRegisters<IdentityLattice<5>>(pass);
                    break;
            }
            break;
    }
}

} // namespace

void av1InverseDct(int32_t* t, uint32_t count, uint32_t n, uint32_t range) {
    if (range <= kNarrowRange)
        inverseDct<int32_t>(t, count, n, range, false);
    else
        inverseDct<int64_t>(t, count, n, range, false);
}

void av1InverseAdst(int32_t* t, uint32_t count, uint32_t n, uint32_t range) {
    if (range <= kNarrowRange)
        inverseAdst<int32_t>(t, count, n, range, false);
    else
        inverseAdst<int64_t>(t, count, n, range, false);
}

void av1InverseIdentity(int32_t* t, uint32_t count, uint32_t n, uint32_t range) {
    PR_ASSERT(n >= 2 && n <= 5);
    const size_t entries = size_t(count) << n;
    switch (n) {
        case 2:
            scaleIn(range, t, entries, 5793, 12);
            break;
        case 3:
            scaleIn(range, t, entries, 2, 0);
            break;
        case 4:
            scaleIn(range, t, entries, 11586, 12);
            break;
        default:
            scaleIn(range, t, entries, 4, 0);
            break;
    }
}

void av1InverseWalshHadamard(int32_t* t, uint32_t count, uint32_t shift) {
    int32_t* t0 = t;
    int32_t* t1 = t + count;
    int32_t* t2 = t + 2 * size_t(count);
    int32_t* t3 = t + 3 * size_t(count);
    for (uint32_t l = 0; l < count; ++l) {
        int32_t a = t0[l] >> shift;
        int32_t c = t1[l] >> shift;
        int32_t d = t2[l] >> shift;
        int32_t b = t3[l] >> shift;
        a += c;
        d -= b;
        const int32_t e = (a - d) >> 1;
        b = e - b;
        c = e - c;
        a -= b;
        d += c;
        t0[l] = a;
        t1[l] = b;
        t2[l] = c;
        t3[l] = d;
    }
}

// A DCT of DC alone is a constant: its first rotation scales DC by cos128( 32 ), and its Hadamard rotations clamp that
// to the range and pass it to every entry, beside entries of zero.
int32_t av1InverseDctOfDc(int32_t dc, Av1TxSize txSize, uint32_t bitDepth) {
    const uint32_t log2W = kAv1TxWidthLog2[txSize];
    const uint32_t log2H = kAv1TxHeightLog2[txSize];
    const uint32_t rowRange = bitDepth + 8;
    const uint32_t colRange = max(bitDepth + 6, 16u);
    const int32_t rowLow = -(1 << (rowRange - 1));
    const int32_t rowHigh = (1 << (rowRange - 1)) - 1;
    const int32_t low = -(1 << (colRange - 1));
    const int32_t high = (1 << (colRange - 1)) - 1;
    int32_t value = dc;
    if (log2W == log2H + 1 || log2H == log2W + 1)
        value = round2(int64_t(value) * 2896, 12);
    value = clamp(round2(int64_t(value) * 2896, 12), rowLow, rowHigh);
    value = clamp(round2(int64_t(value), kAv1TransformRowShift[txSize]), low, high);
    value = clamp(round2(int64_t(value) * 2896, 12), low, high);
    return round2(int64_t(value), 4);
}

void av1InverseTransform(const int32_t* coefficients, uint32_t rows, Av1TxSize txSize, Av1TxType txType, bool lossless,
        uint32_t bitDepth, int16_t* residual) {
    const uint32_t log2W = kAv1TxWidthLog2[txSize];
    const uint32_t log2H = kAv1TxHeightLog2[txSize];
    const uint32_t w = 1u << log2W;
    const uint32_t h = 1u << log2H;
    const uint32_t tw = min(32u, w);
    const uint32_t th = min(32u, h);
    const uint32_t rowShift = lossless ? 0 : kAv1TransformRowShift[txSize];
    const uint32_t rowRange = bitDepth + 8;
    const uint32_t colRange = max(bitDepth + 6, 16u);
    const bool rectangular = log2W == log2H + 1 || log2H == log2W + 1;
    const int32_t low = -(1 << (colRange - 1));
    const int32_t high = (1 << (colRange - 1)) - 1;

    // A row of zeros transforms to zeros, whatever its transform, so the rows past `rows` need no transform.
    PR_ASSERT(rows <= th);
    uint32_t rowCount = rows;

    const Kind rowKind = kindFromTxType(txType, true);
    const Kind columnKind = kindFromTxType(txType, false);
    const uint8_t* rowOrder = inputOrder(rowKind, lossless, log2W);
    const uint8_t* columnOrder = inputOrder(columnKind, lossless, log2H);

    // The rows and the columns of 8-bit samples both have a range of 16 bits, so a DCT or an ADST of at least 8 entries
    // each way runs eight arrays at a time in 16-bit lanes, from the coefficients to the residual, its rows in groups
    // of 8 within the coefficients' rows. An identity transform scales its entries past 16 bits before the shifts that
    // bring them back, so it runs in 32.
    if (!lossless && bitDepth == 8 && w >= 8 && h >= 8 && rowKind != Kind_Identity && columnKind != Kind_Identity) {
        rowCount = min(th, alignUp(rowCount, 8u));
        const RowPass<int16_t> pass = {
            .coefficients = coefficients,
            .stride = tw,
            .rowCount = rowCount,
            .rectangular = rectangular,
            .shift = rowShift,
            .range = rowRange,
            .columnRange = colRange,
            .rowOrder = rowOrder,
            .columnOrder = columnOrder,
            .columns = residual,
        };
        if (rowCount != 0)
            transformRows16(pass, rowKind, log2W);
        // The columns' inputs past the rows are zeros, which the columns' pass starts its entries with.
        transformColumns16(residual, w, columnKind, log2H, rowCount);
        return;
    }

    // Past 8 bits, or with identity rows, the rows run in 32-bit lanes, four at a time. The columns' range is 16 bits
    // up to 10 bits, so the rows store their outputs as 16-bit columns, which run as they do at 8 bits, unless the
    // columns are identity transforms.
    if (!lossless && colRange == 16 && rowRange <= kNarrowRange && w >= 8 && h >= 8 && columnKind != Kind_Identity) {
        rowCount = min(th, alignUp(rowCount, 4u));
        const RowPass<int16_t> pass = {
            .coefficients = coefficients,
            .stride = tw,
            .rowCount = rowCount,
            .rectangular = rectangular,
            .shift = rowShift,
            .range = rowRange,
            .columnRange = colRange,
            .rowOrder = rowOrder,
            .columnOrder = columnOrder,
            .columns = residual,
        };
        if (rowCount != 0)
            transformRows(pass, rowKind, log2W);
        transformColumns16(residual, w, columnKind, log2H, rowCount);
        return;
    }

    // Otherwise the columns' arrays are 32 bits. Rows of a narrow range run four at a time in registers, from the
    // coefficients to the columns' arrays, so their count rounds up to a multiple of 4, within the coefficients' rows;
    // the rows that it adds hold zeros. The rows past the count transform to zeros.
    int32_t columnArrays[kMaxEntries];
    if (!lossless && rowRange <= kNarrowRange) {
        rowCount = min(th, alignUp(rowCount, 4u));
        const RowPass<int32_t> pass = {
            .coefficients = coefficients,
            .stride = tw,
            .rowCount = rowCount,
            .rectangular = rectangular,
            .shift = rowShift,
            .range = rowRange,
            .columnRange = colRange,
            .rowOrder = rowOrder,
            .columnOrder = columnOrder,
            .columns = columnArrays,
        };
        if (rowCount != 0)
            transformRows(pass, rowKind, log2W);
        for (uint32_t i = rowCount; i < h; ++i)
            prMemZero(columnArrays + size_t(columnOrder[i]) * w, w * sizeof(int32_t));
        transformColumns(columnArrays, w, h, log2H, columnKind, false, colRange, residual);
        return;
    }

    // Wider rows run as the columns of the transpose, `rowCount` of them, each loaded in the order of its transform's
    // input permutation. Columns past the first 32 hold only zeros, which every transform keeps.
    int32_t transposed[kMaxEntries];
    for (uint32_t j = 0; j < w; ++j) {
        int32_t* column = transposed + size_t(rowOrder[j]) * rowCount;
        if (j < tw) {
            for (uint32_t i = 0; i < rowCount; ++i)
                column[i] = coefficients[i * tw + j];
        } else {
            prMemZero(column, rowCount * sizeof(int32_t));
        }
    }
    if (rowCount != 0) {
        if (rectangular)
            scaleIn(rowRange, transposed, size_t(w) * rowCount, 2896, 12);
        transform1d(transposed, rowCount, log2W, rowKind, lossless, 2, rowRange);
    }

    // The columns' arrays are the rows, each stored in the order of the columns' input permutation.
    for (uint32_t i = 0; i < h; ++i) {
        int32_t* row = columnArrays + size_t(columnOrder[i]) * w;
        if (i >= rowCount) {
            prMemZero(row, w * sizeof(int32_t));
            continue;
        }
        for (uint32_t j = 0; j < w; ++j)
            row[j] = clamp(round2(int64_t(transposed[size_t(j) * rowCount + i]), rowShift), low, high);
    }
    transformColumns(columnArrays, w, h, log2H, columnKind, lossless, colRange, residual);
}

} // namespace pr_impl
