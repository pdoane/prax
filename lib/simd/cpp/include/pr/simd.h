// SIMD: vectors of lanes for the kernels of the implementations, over each instruction set's intrinsics.
//
// A vector is lanes of one type in blocks of 128 bits: SimdVector<Isa, Lane>, of 8-bit, 16-bit or 32-bit integers,
// signed or unsigned, or of floats. Its instruction set, Isa, is a struct of native vectors and the primitive
// operations on them: SimdNeon on Arm, SimdX86 on x86-64, SimdWasm on WebAssembly, and SimdScalar, the reference that
// the others match lane for lane and that any other target builds, each of one block; and the wide ones of two blocks,
// SimdAvx2 on x86-64 and SimdDouble<Isa> elsewhere, two of Isa's vectors side by side. SimdNative and SimdNativeWide
// are the target's, and the aliases U8x16, I16x8, F32x4, U8x32, I16x16 and so on name their vectors, which a kernel
// uses. The aliases SimdU8x16<Isa> and so on name the vectors of any instruction set, for code that runs on more than
// one, as the tests do.
//
// A vector of more than one block is that many vectors of one block side by side: every operation applies to each block
// on its own, as to a vector of 128 bits, so that a kernel of one block runs unchanged on blocks side by side, as on
// two groups of rows at once. A vector loads and stores its blocks in order, or each from a place of its own
// (loadBlocks). The operations that load or store parts of a block, or that name one lane of it, are those of a vector
// of one block alone.
//
// An operation is written once here, for every lane type that it applies to, over the primitives that each instruction
// set has in the same order (simd_scalar.h). A lane type that an operation does not apply to fails to compile. An
// integer vector's signed and unsigned forms share their bits, and asSigned and asUnsigned convert between them, as
// reinterpret converts between any two vectors. A comparison returns a mask in the signed integer vector of the lanes'
// width: each lane all ones where it holds, and zero where it does not, which select, any and the bitwise operators
// take. Integer arithmetic wraps unless its name says it saturates. A float operation rounds as IEEE 754 does, each
// operation on its own: a sum of products is never fused.

#pragma once

#include "pr/assert.h"
#include "pr/base.h"
#include "pr/bit_cast.h"
#include "pr/simd_scalar.h"
#include "pr/type_traits.h"

#if defined(__ARM_NEON) || defined(_M_ARM64)
#include "pr/simd_neon.h"
#elif defined(__AVX2__)
#include "pr/simd_avx2.h"
#include "pr/simd_x86.h"
#elif defined(__wasm_simd128__)
#include "pr/simd_wasm.h"
#endif
#include "pr/simd_double.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr {

#if defined(__ARM_NEON) || defined(_M_ARM64)
using SimdNative = SimdNeon;
#elif defined(__AVX2__)
using SimdNative = SimdX86;
#elif defined(__wasm_simd128__)
using SimdNative = SimdWasm;
#else
using SimdNative = SimdScalar;
#endif
#if defined(__AVX2__) && !(defined(__ARM_NEON) || defined(_M_ARM64))
using SimdNativeWide = SimdAvx2;
#else
using SimdNativeWide = SimdDouble<SimdNative>;
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Vectors

// The lane types of a vector that relate to `Lane`: the signed and unsigned integers of its width, which a mask of its
// lanes and a reinterpretation hold, and the integer of twice its width and its sign, which it widens to, or void.
template <typename Lane>
struct SimdLaneTraits;
template <>
struct SimdLaneTraits<uint8_t> {
    using Signed = int8_t;
    using Unsigned = uint8_t;
    using Wider = uint16_t;
};
template <>
struct SimdLaneTraits<int8_t> {
    using Signed = int8_t;
    using Unsigned = uint8_t;
    using Wider = int16_t;
};
template <>
struct SimdLaneTraits<uint16_t> {
    using Signed = int16_t;
    using Unsigned = uint16_t;
    using Wider = uint32_t;
};
template <>
struct SimdLaneTraits<int16_t> {
    using Signed = int16_t;
    using Unsigned = uint16_t;
    using Wider = int32_t;
};
template <>
struct SimdLaneTraits<uint32_t> {
    using Signed = int32_t;
    using Unsigned = uint32_t;
    using Wider = void;
};
template <>
struct SimdLaneTraits<int32_t> {
    using Signed = int32_t;
    using Unsigned = uint32_t;
    using Wider = void;
};
template <>
struct SimdLaneTraits<float> {
    using Signed = int32_t;
    using Unsigned = uint32_t;
    using Wider = void;
};

// The native vector of `Isa` that holds lanes of type `Lane`.
template <typename Isa, typename Lane>
using SimdNativeOf = Conditional<isSame<Lane, float>, typename Isa::VF32,
    Conditional<sizeof(Lane) == 1, typename Isa::V8, Conditional<sizeof(Lane) == 2, typename Isa::V16,
    typename Isa::V32>>>;

// A vector of lanes, which the masks and wider vectors below name before it is defined.
template <typename Isa, typename Lane>
struct SimdVector;

// The mask of a comparison of vectors of `Lane`, and the vector of lanes twice as wide.
template <typename Isa, typename Lane>
using SimdMask = SimdVector<Isa, typename SimdLaneTraits<Lane>::Signed>;
template <typename Isa, typename Lane>
using SimdWider = SimdVector<Isa, typename SimdLaneTraits<Lane>::Wider>;

// Sixteen lanes of 8 bits, eight of 16, or four of 32 or of floats to a block, in `v`, the native vector of `Isa`.
// Lanes are numbered from the lowest address that they load from.
template <typename Isa, typename Lane>
struct SimdVector {
    using IsaType = Isa;
    using LaneType = Lane;
    using Native = SimdNativeOf<Isa, Lane>;
    static constexpr uint32_t kBlocks = Isa::kBlocks;
    static constexpr uint32_t kBlockLanes = 16 / uint32_t(sizeof(Lane));
    static constexpr uint32_t kLanes = kBlocks * kBlockLanes;
    Native v;

    // The vector's bits as the native vector of bytes, and a vector of these bits.
    PR_FORCE_INLINE typename Isa::V8 bytes() const { return bitCast<typename Isa::V8>(v); }
    static PR_FORCE_INLINE SimdVector fromBytes(typename Isa::V8 bytes) { return {bitCast<Native>(bytes)}; }

    // Every lane `value`, or the low half's lanes of each block `low` and the high half's `high`.
    static PR_FORCE_INLINE SimdVector splat(Lane value) {
        if constexpr (isSame<Lane, float>)
            return {Isa::splatF32(value)};
        else if constexpr (sizeof(Lane) == 1)
            return {Isa::splat8(uint8_t(value))};
        else if constexpr (sizeof(Lane) == 2)
            return {Isa::splat16(int16_t(value))};
        else
            return {Isa::splat32(int32_t(value))};
    }

    static PR_FORCE_INLINE SimdVector splatHalves(Lane low, Lane high) {
        return fromBytes(Isa::zipLow64(splat(low).bytes(), splat(high).bytes()));
    }

    // Loads and stores the lanes at `p`, which need not be aligned: all of them; of one block, the low half's, with
    // zeros above them when loaded; or the low half's from `low` and the high half's from `high`, as from two rows.
    static PR_FORCE_INLINE SimdVector load(const Lane* PR_NONNULL p) { return fromBytes(Isa::load(p)); }
    PR_FORCE_INLINE void store(Lane* PR_NONNULL p) const { Isa::store(p, bytes()); }
    static PR_FORCE_INLINE SimdVector loadLow(const Lane* PR_NONNULL p) requires(kBlocks == 1)
    {
        return fromBytes(Isa::loadLow(p));
    }

    PR_FORCE_INLINE void storeLow(Lane* PR_NONNULL p) const requires(kBlocks == 1)
    {
        Isa::storeLow(p, bytes());
    }

    static PR_FORCE_INLINE SimdVector loadHalves(const Lane* PR_NONNULL low, const Lane* PR_NONNULL high)
        requires(kBlocks == 1)
    {
        return fromBytes(Isa::zipLow64(Isa::loadLow(low), Isa::loadLow(high)));
    }

    PR_FORCE_INLINE void storeHalves(Lane* PR_NONNULL low, Lane* PR_NONNULL high) const requires(kBlocks == 1)
    {
        Isa::storeLow(low, bytes());
        Isa::storeLow(high, Isa::zipHigh64(bytes(), bytes()));
    }

    // A vector of two blocks of the vectors of one block `low` and `high`, and the vector of each of its blocks.
    static PR_FORCE_INLINE SimdVector fromBlocks(SimdVector<typename Isa::Narrow, Lane> low,
        SimdVector<typename Isa::Narrow, Lane> high) requires(kBlocks == 2)
    {
        return fromBytes(Isa::combineBlocks(low.bytes(), high.bytes()));
    }

    PR_FORCE_INLINE SimdVector<typename Isa::Narrow, Lane> lowBlock() const requires(kBlocks == 2)
    {
        return SimdVector<typename Isa::Narrow, Lane>::fromBytes(Isa::lowBlock(bytes()));
    }

    PR_FORCE_INLINE SimdVector<typename Isa::Narrow, Lane> highBlock() const requires(kBlocks == 2)
    {
        return SimdVector<typename Isa::Narrow, Lane>::fromBytes(Isa::highBlock(bytes()));
    }

    // Loads and stores the lanes of a vector of two blocks: the low block's at `low` and the high block's at `high`.
    static PR_FORCE_INLINE SimdVector loadBlocks(const Lane* PR_NONNULL low, const Lane* PR_NONNULL high)
        requires(kBlocks == 2)
    {
        return fromBytes(Isa::loadBlocks(low, high));
    }

    PR_FORCE_INLINE void storeBlocks(Lane* PR_NONNULL low, Lane* PR_NONNULL high) const requires(kBlocks == 2)
    {
        Isa::storeBlocks(low, high, bytes());
    }

    // Loads and stores four bytes at each of `a` to `d`, as from four rows of four.
    static PR_FORCE_INLINE SimdVector loadQuarters(const Lane* PR_NONNULL a, const Lane* PR_NONNULL b,
        const Lane* PR_NONNULL c, const Lane* PR_NONNULL d) requires(sizeof(Lane) == 1 && kBlocks == 1)
    {
        const typename Isa::V8 ab = Isa::zipLow32(Isa::loadQuarter(a), Isa::loadQuarter(b));
        const typename Isa::V8 cd = Isa::zipLow32(Isa::loadQuarter(c), Isa::loadQuarter(d));
        return fromBytes(Isa::zipLow64(ab, cd));
    }

    PR_FORCE_INLINE void storeQuarters(Lane* PR_NONNULL a, Lane* PR_NONNULL b, Lane* PR_NONNULL c, Lane* PR_NONNULL d) const
        requires(sizeof(Lane) == 1 && kBlocks == 1)
    {
        const typename Isa::V8 all = bytes();
        Isa::storeQuarter(a, all);
        Isa::storeQuarter(b, Isa::template alignBytes<4>(all, all));
        Isa::storeQuarter(c, Isa::template alignBytes<8>(all, all));
        Isa::storeQuarter(d, Isa::template alignBytes<12>(all, all));
    }

    // Loads lanes of a narrower integer type `From`, as many as the vector holds, each widened to a lane with its sign:
    // of a vector of one block, from lanes of half or a quarter of its bits, and of two blocks, 16-bit lanes from
    // unsigned bytes and 32-bit lanes from 16-bit ones.
    template <typename From>
    static PR_FORCE_INLINE SimdVector loadWidened(const From* PR_NONNULL p)
        requires(isSame<From, uint8_t> && sizeof(Lane) == 2 && kBlocks == 2)
    {
        return {Isa::loadWidenU8(p)};
    }
    template <typename From>
    static PR_FORCE_INLINE SimdVector loadWidened(const From* PR_NONNULL p)
        requires(sizeof(From) == 2 && sizeof(Lane) == 4 && !isSame<Lane, float> && kBlocks == 2)
    {
        if constexpr (isSame<From, uint16_t>)
            return {Isa::loadWidenU16(p)};
        else
            return {Isa::loadWidenI16(p)};
    }

    template <typename From>
    static PR_FORCE_INLINE SimdVector loadWidened(const From* PR_NONNULL p)
        requires(sizeof(From) < sizeof(Lane) && !isSame<Lane, float> && kBlocks == 1)
    {
        if constexpr (sizeof(Lane) == 2 * sizeof(From)) {
            const SimdVector<Isa, From> narrow = SimdVector<Isa, From>::fromBytes(Isa::loadLow(p));
            return {narrow.widenLow().v};
        } else {
            static_assert(sizeof(Lane) == 4 * sizeof(From), "a lane widens to two or four times its bits");
            const SimdVector<Isa, From> narrow = SimdVector<Isa, From>::fromBytes(Isa::loadQuarter(p));
            return {narrow.widenLow().widenLow().v};
        }
    }

    // Loads half the vector's lanes of a type of half their width from `low` and half from `high`, each widened with
    // its sign, as from two rows.
    template <typename From>
    static PR_FORCE_INLINE SimdVector loadWidenedHalves(const From* PR_NONNULL low, const From* PR_NONNULL high)
        requires(2 * sizeof(From) == sizeof(Lane) && !isSame<Lane, float> && kBlocks == 1)
    {
        const SimdVector<Isa, From> narrow =
            SimdVector<Isa, From>::fromBytes(Isa::zipLow32(Isa::loadQuarter(low), Isa::loadQuarter(high)));
        return {narrow.widenLow().v};
    }

    // The low half's lanes of each block, or the high half's, each widened to twice its bits with its sign.
    PR_FORCE_INLINE SimdWider<Isa, Lane> widenLow() const requires(sizeof(Lane) <= 2 && !isSame<Lane, float>)
    {
        if constexpr (isSame<Lane, uint8_t>)
            return {Isa::widenLowU8(v)};
        else if constexpr (isSame<Lane, int8_t>)
            return {Isa::widenLowI8(v)};
        else if constexpr (isSame<Lane, uint16_t>)
            return {Isa::widenLowU16(v)};
        else
            return {Isa::widenLowI16(v)};
    }

    PR_FORCE_INLINE SimdWider<Isa, Lane> widenHigh() const requires(sizeof(Lane) <= 2 && !isSame<Lane, float>)
    {
        if constexpr (isSame<Lane, uint8_t>)
            return {Isa::widenHighU8(v)};
        else if constexpr (isSame<Lane, int8_t>)
            return {Isa::widenHighI8(v)};
        else if constexpr (isSame<Lane, uint16_t>)
            return {Isa::widenHighU16(v)};
        else
            return {Isa::widenHighI16(v)};
    }

    // The lanes of each block of `low` then of `high`, of twice the bits, each saturated to the lane's range: bytes
    // from signed 16-bit lanes, and 16-bit lanes from signed 32-bit ones.
    template <typename From>
    static PR_FORCE_INLINE SimdVector fromSaturated(SimdVector<Isa, From> low, SimdVector<Isa, From> high)
        requires(sizeof(From) == 2 * sizeof(Lane) && isSame<From, typename SimdLaneTraits<From>::Signed>)
    {
        if constexpr (isSame<Lane, uint8_t>)
            return {Isa::narrowSatI16ToU8(low.v, high.v)};
        else if constexpr (isSame<Lane, int8_t>)
            return fromBytes(Isa::narrowSatI16ToI8(low.v, high.v));
        else if constexpr (isSame<Lane, uint16_t>)
            return {Isa::narrowSatI32ToU16(low.v, high.v)};
        else
            return {Isa::narrowSatI32ToI16(low.v, high.v)};
    }

    // The lanes of each block of `low` then of `high`, of twice the bits, each wrapped to the lane's bits.
    template <typename From>
    static PR_FORCE_INLINE SimdVector fromTruncated(SimdVector<Isa, From> low, SimdVector<Isa, From> high)
        requires(sizeof(From) == 2 * sizeof(Lane) && !isSame<From, float>)
    {
        if constexpr (sizeof(Lane) == 1)
            return fromBytes(Isa::narrowTrunc16(low.v, high.v));
        else
            return {Isa::narrowTrunc32(low.v, high.v)};
    }

    // The lanes of each block of `low` then of `high`, of twice the bits, each shifted right by N, rounded with halves
    // up, and saturated: signed 16-bit lanes from signed 32-bit ones, and bytes from signed 16-bit lanes.
    template <int32_t N, typename From>
    static PR_FORCE_INLINE SimdVector fromRounded(SimdVector<Isa, From> low, SimdVector<Isa, From> high)
        requires((isSame<Lane, int16_t> && isSame<From, int32_t>) || (isSame<Lane, uint8_t> && isSame<From, int16_t>))
    {
        static_assert(N >= 0 && N < int32_t(8 * sizeof(From)), "a rounding shift within a lane");
        if constexpr (isSame<Lane, int16_t>)
            return {Isa::template narrowRoundI32ToI16<N>(low.v, high.v)};
        else
            return {Isa::template narrowRoundI16ToU8<N>(low.v, high.v)};
    }

    // Signed 16-bit lanes of the lanes of each block of `low` then of `high`, signed 32-bit, as fromRounded<N> gives
    // them, for N from 1, for lanes below 2^31 - 2^(N - 1), to which the half that rounds them adds without overflow: a
    // rounding that a lane's range allows to take fewer instructions.
    template <int32_t N>
    static PR_FORCE_INLINE SimdVector fromRoundedInRange(SimdVector<Isa, int32_t> low, SimdVector<Isa, int32_t> high)
        requires(isSame<Lane, int16_t>)
    {
        static_assert(N >= 1 && N < 32, "a rounding shift within a lane");
        return {Isa::template narrowRoundInRangeI32ToI16<N>(low.v, high.v)};
    }

    // Floats of 32-bit integers, and 32-bit integers of floats, rounded to the nearest with ties to even, or toward
    // zero. A float must lie within the integers' range.
    static PR_FORCE_INLINE SimdVector from(SimdVector<Isa, int32_t> a) requires(isSame<Lane, float>)
    {
        return {Isa::convertI32ToF32(a.v)};
    }

    static PR_FORCE_INLINE SimdVector fromRounded(SimdVector<Isa, float> a) requires(isSame<Lane, int32_t>)
    {
        return {Isa::roundF32ToI32(a.v)};
    }

    static PR_FORCE_INLINE SimdVector fromTruncated(SimdVector<Isa, float> a) requires(isSame<Lane, int32_t>)
    {
        return {Isa::truncateF32ToI32(a.v)};
    }
};
template <typename Isa>
using SimdU8x16 = SimdVector<Isa, uint8_t>;
template <typename Isa>
using SimdI8x16 = SimdVector<Isa, int8_t>;
template <typename Isa>
using SimdU16x8 = SimdVector<Isa, uint16_t>;
template <typename Isa>
using SimdI16x8 = SimdVector<Isa, int16_t>;
template <typename Isa>
using SimdU32x4 = SimdVector<Isa, uint32_t>;
template <typename Isa>
using SimdI32x4 = SimdVector<Isa, int32_t>;
template <typename Isa>
using SimdF32x4 = SimdVector<Isa, float>;

// The vectors of the target's instruction sets, which a kernel uses: of one block, and of two.
using U8x16 = SimdU8x16<SimdNative>;
using I8x16 = SimdI8x16<SimdNative>;
using U16x8 = SimdU16x8<SimdNative>;
using I16x8 = SimdI16x8<SimdNative>;
using U32x4 = SimdU32x4<SimdNative>;
using I32x4 = SimdI32x4<SimdNative>;
using F32x4 = SimdF32x4<SimdNative>;
using U8x32 = SimdVector<SimdNativeWide, uint8_t>;
using I8x32 = SimdVector<SimdNativeWide, int8_t>;
using U16x16 = SimdVector<SimdNativeWide, uint16_t>;
using I16x16 = SimdVector<SimdNativeWide, int16_t>;
using U32x8 = SimdVector<SimdNativeWide, uint32_t>;
using I32x8 = SimdVector<SimdNativeWide, int32_t>;
using F32x8 = SimdVector<SimdNativeWide, float>;

// Two vectors that hold twice their lanes: the first half, then the next.
template <typename Vector>
struct SimdPair {
    Vector low;
    Vector high;
};

// ---------------------------------------------------------------------------------------------------------------------
// Conversions

// The bits of `a` as lanes of type `To`, or of its width with the other sign.
template <typename To, typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, To> reinterpret(SimdVector<Isa, Lane> a) {
    return SimdVector<Isa, To>::fromBytes(a.bytes());
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, typename SimdLaneTraits<Lane>::Signed> asSigned(SimdVector<Isa, Lane> a)
    requires(!isSame<Lane, float>)
{
    return reinterpret<typename SimdLaneTraits<Lane>::Signed>(a);
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, typename SimdLaneTraits<Lane>::Unsigned> asUnsigned(SimdVector<Isa, Lane> a)
    requires(!isSame<Lane, float>)
{
    return reinterpret<typename SimdLaneTraits<Lane>::Unsigned>(a);
}

// ---------------------------------------------------------------------------------------------------------------------
// Arithmetic

// The lanes' sums, differences and products: wrapped for integers, of whose products 16-bit and 32-bit lanes keep the
// low bits, and rounded for floats, which also divide.
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> operator+(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b) {
    if constexpr (isSame<Lane, float>)
        return {Isa::addF32(a.v, b.v)};
    else if constexpr (sizeof(Lane) == 1)
        return {Isa::add8(a.v, b.v)};
    else if constexpr (sizeof(Lane) == 2)
        return {Isa::add16(a.v, b.v)};
    else
        return {Isa::add32(a.v, b.v)};
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> operator-(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b) {
    if constexpr (isSame<Lane, float>)
        return {Isa::subF32(a.v, b.v)};
    else if constexpr (sizeof(Lane) == 1)
        return {Isa::sub8(a.v, b.v)};
    else if constexpr (sizeof(Lane) == 2)
        return {Isa::sub16(a.v, b.v)};
    else
        return {Isa::sub32(a.v, b.v)};
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> operator*(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b) requires(sizeof(Lane) >= 2)
{
    if constexpr (isSame<Lane, float>)
        return {Isa::mulF32(a.v, b.v)};
    else if constexpr (sizeof(Lane) == 2)
        return {Isa::mul16(a.v, b.v)};
    else
        return {Isa::mul32(a.v, b.v)};
}
template <typename Isa>
PR_FORCE_INLINE SimdVector<Isa, float> operator/(SimdVector<Isa, float> a, SimdVector<Isa, float> b) {
    return {Isa::divF32(a.v, b.v)};
}

// Each lane negated: wrapped for integers, as 0 - a.
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> operator-(SimdVector<Isa, Lane> a) {
    if constexpr (isSame<Lane, float>)
        return SimdVector<Isa,
            float>::fromBytes(Isa::xor8(a.bytes(), SimdVector<Isa, uint32_t>::splat(0x80000000u).bytes()));
    else
        return SimdVector<Isa, Lane>::splat(0) - a;
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane>& operator+=(SimdVector<Isa, Lane>& a, SimdVector<Isa, Lane> b) {
    a = a + b;
    return a;
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane>& operator-=(SimdVector<Isa, Lane>& a, SimdVector<Isa, Lane> b) {
    a = a - b;
    return a;
}

// The sum and the difference of each pair of 8-bit or 16-bit lanes, saturated to the lanes' range.
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> addSaturate(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b)
    requires(sizeof(Lane) <= 2)
{
    if constexpr (isSame<Lane, int8_t>)
        return {Isa::addSatI8(a.v, b.v)};
    else if constexpr (isSame<Lane, uint8_t>)
        return {Isa::addSatU8(a.v, b.v)};
    else if constexpr (isSame<Lane, int16_t>)
        return {Isa::addSatI16(a.v, b.v)};
    else
        return {Isa::addSatU16(a.v, b.v)};
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> subSaturate(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b)
    requires(sizeof(Lane) <= 2)
{
    if constexpr (isSame<Lane, int8_t>)
        return {Isa::subSatI8(a.v, b.v)};
    else if constexpr (isSame<Lane, uint8_t>)
        return {Isa::subSatU8(a.v, b.v)};
    else if constexpr (isSame<Lane, int16_t>)
        return {Isa::subSatI16(a.v, b.v)};
    else
        return {Isa::subSatU16(a.v, b.v)};
}

// The lesser and the greater of each pair of lanes, and each lane of `value` clamped to [`low`, `high`]. A float's
// lesser is a < b ? a : b, and its greater a > b ? a : b, whatever their zeros' signs, and `b` if either is NaN.
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> min(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b) {
    if constexpr (isSame<Lane, float>)
        return {Isa::minF32(a.v, b.v)};
    else if constexpr (isSame<Lane, int8_t>)
        return {Isa::minI8(a.v, b.v)};
    else if constexpr (isSame<Lane, uint8_t>)
        return {Isa::minU8(a.v, b.v)};
    else if constexpr (isSame<Lane, int16_t>)
        return {Isa::minI16(a.v, b.v)};
    else if constexpr (isSame<Lane, uint16_t>)
        return {Isa::minU16(a.v, b.v)};
    else if constexpr (isSame<Lane, int32_t>)
        return {Isa::minI32(a.v, b.v)};
    else
        return {Isa::minU32(a.v, b.v)};
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> max(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b) {
    if constexpr (isSame<Lane, float>)
        return {Isa::maxF32(a.v, b.v)};
    else if constexpr (isSame<Lane, int8_t>)
        return {Isa::maxI8(a.v, b.v)};
    else if constexpr (isSame<Lane, uint8_t>)
        return {Isa::maxU8(a.v, b.v)};
    else if constexpr (isSame<Lane, int16_t>)
        return {Isa::maxI16(a.v, b.v)};
    else if constexpr (isSame<Lane, uint16_t>)
        return {Isa::maxU16(a.v, b.v)};
    else if constexpr (isSame<Lane, int32_t>)
        return {Isa::maxI32(a.v, b.v)};
    else
        return {Isa::maxU32(a.v, b.v)};
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> clamp(SimdVector<Isa, Lane> value, SimdVector<Isa, Lane> low,
        SimdVector<Isa, Lane> high) {
    return min(max(value, low), high);
}

// The magnitude of each signed lane, which wraps for the least integer, and of the difference of each pair of unsigned
// 8-bit or 16-bit lanes.
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> abs(SimdVector<Isa, Lane> a)
    requires(isSame<Lane, typename SimdLaneTraits<Lane>::Signed> || isSame<Lane, float>)
{
    if constexpr (isSame<Lane, float>)
        return SimdVector<Isa,
            float>::fromBytes(Isa::and8(a.bytes(), SimdVector<Isa, uint32_t>::splat(0x7FFFFFFFu).bytes()));
    else if constexpr (sizeof(Lane) == 1)
        return {Isa::absI8(a.v)};
    else if constexpr (sizeof(Lane) == 2)
        return {Isa::absI16(a.v)};
    else
        return {Isa::absI32(a.v)};
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> absDiff(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b)
    requires(isSame<Lane, uint8_t> || isSame<Lane, uint16_t>)
{
    if constexpr (sizeof(Lane) == 1)
        return {Isa::absDiffU8(a.v, b.v)};
    else
        return {Isa::absDiffU16(a.v, b.v)};
}

// Half the sum of each pair of unsigned 8-bit or 16-bit lanes, without overflow: rounded up by average, and down by
// halvingAdd.
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> average(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b)
    requires(isSame<Lane, uint8_t> || isSame<Lane, uint16_t>)
{
    if constexpr (sizeof(Lane) == 1)
        return {Isa::averageU8(a.v, b.v)};
    else
        return {Isa::averageU16(a.v, b.v)};
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> halvingAdd(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b)
    requires(isSame<Lane, uint8_t> || isSame<Lane, uint16_t>)
{
    if constexpr (sizeof(Lane) == 1)
        return {Isa::halvingAddU8(a.v, b.v)};
    else
        return {Isa::halvingAddU16(a.v, b.v)};
}

// The high 16 bits of the 32-bit product of each pair of 16-bit lanes.
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> multiplyHigh(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b)
    requires(isSame<Lane, int16_t> || isSame<Lane, uint16_t>)
{
    if constexpr (isSame<Lane, int16_t>)
        return {Isa::mulHighI16(a.v, b.v)};
    else
        return {Isa::mulHighU16(a.v, b.v)};
}

// The product of each pair of signed 16-bit lanes shifted right by 15, rounded with halves up, saturated to the signed
// range: (a * b + 2^14) >> 15, which is Round2( a * c, 12 ) for a `b` of 8c.
template <typename Isa>
PR_FORCE_INLINE SimdVector<Isa, int16_t> multiplyRoundHigh(SimdVector<Isa, int16_t> a, SimdVector<Isa, int16_t> b) {
    return {Isa::mulRoundHighI16(a.v, b.v)};
}

// Each lane of `a`, negated where `mask` holds, wrapped.
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> negateIf(SimdMask<Isa, Lane> mask, SimdVector<Isa, Lane> a) requires(!isSame<Lane, float>)
{
    const SimdVector<Isa, Lane> m = reinterpret<Lane>(mask);
    return (a ^ m) - m;
}

// ---------------------------------------------------------------------------------------------------------------------
// Bits and shifts

// The lanes' bits: and, or, exclusive or, not, and `a` and not `b`.
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> operator&(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b) {
    return SimdVector<Isa, Lane>::fromBytes(Isa::and8(a.bytes(), b.bytes()));
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> operator|(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b) {
    return SimdVector<Isa, Lane>::fromBytes(Isa::or8(a.bytes(), b.bytes()));
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> operator^(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b) {
    return SimdVector<Isa, Lane>::fromBytes(Isa::xor8(a.bytes(), b.bytes()));
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> operator~(SimdVector<Isa, Lane> a) {
    return SimdVector<Isa, Lane>::fromBytes(Isa::xor8(a.bytes(), Isa::splat8(0xFF)));
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> andNot(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b) {
    return SimdVector<Isa, Lane>::fromBytes(Isa::andNot8(a.bytes(), b.bytes()));
}

// Each integer lane shifted by N, from 0 to the lane's bits less one: left, and right with its sign if signed and with
// zeros if unsigned.
template <int32_t N, typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> shiftLeft(SimdVector<Isa, Lane> a) requires(!isSame<Lane, float>)
{
    static_assert(N >= 0 && N < int32_t(8 * sizeof(Lane)), "a shift within a lane");
    if constexpr (sizeof(Lane) == 1)
        return {Isa::template shiftLeft8<N>(a.v)};
    else if constexpr (sizeof(Lane) == 2)
        return {Isa::template shiftLeft16<N>(a.v)};
    else
        return {Isa::template shiftLeft32<N>(a.v)};
}
template <int32_t N, typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> shiftRight(SimdVector<Isa, Lane> a) requires(!isSame<Lane, float>)
{
    static_assert(N >= 0 && N < int32_t(8 * sizeof(Lane)), "a shift within a lane");
    if constexpr (isSame<Lane, int8_t>)
        return {Isa::template shiftRightI8<N>(a.v)};
    else if constexpr (isSame<Lane, uint8_t>)
        return {Isa::template shiftRightU8<N>(a.v)};
    else if constexpr (isSame<Lane, int16_t>)
        return {Isa::template shiftRightI16<N>(a.v)};
    else if constexpr (isSame<Lane, uint16_t>)
        return {Isa::template shiftRightU16<N>(a.v)};
    else if constexpr (isSame<Lane, int32_t>)
        return {Isa::template shiftRightI32<N>(a.v)};
    else
        return {Isa::template shiftRightU32<N>(a.v)};
}

// Each lane shifted by `count`, from 0 to the lane's bits: left, of 16-bit and 32-bit lanes, and right, of unsigned
// bytes and of 16-bit and 32-bit lanes, with the sign if signed. A shift by the lane's bits leaves zero, or the sign.
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> shiftLeft(SimdVector<Isa, Lane> a, uint32_t count)
    requires(sizeof(Lane) >= 2 && !isSame<Lane, float>)
{
    PR_ASSERT(count <= 8 * sizeof(Lane));
    if constexpr (sizeof(Lane) == 2)
        return {Isa::shiftLeftBy16(a.v, count)};
    else
        return {Isa::shiftLeftBy32(a.v, count)};
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> shiftRight(SimdVector<Isa, Lane> a, uint32_t count)
    requires(!isSame<Lane, float> && !isSame<Lane, int8_t>)
{
    PR_ASSERT(count <= 8 * sizeof(Lane));
    if constexpr (isSame<Lane, uint8_t>)
        return {Isa::shiftRightByU8(a.v, count)};
    else if constexpr (isSame<Lane, int16_t>)
        return {Isa::shiftRightByI16(a.v, count)};
    else if constexpr (isSame<Lane, uint16_t>)
        return {Isa::shiftRightByU16(a.v, count)};
    else if constexpr (isSame<Lane, int32_t>)
        return {Isa::shiftRightByI32(a.v, count)};
    else
        return {Isa::shiftRightByU32(a.v, count)};
}

// Each lane shifted right by N, or by `count`, from 0 to the lane's bits less one, rounded to nearest with halves up,
// without overflow: (a + 2^(N - 1)) >> N, of 16-bit lanes and signed 32-bit ones.
template <int32_t N, typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> shiftRightRound(SimdVector<Isa, Lane> a)
    requires(isSame<Lane, int16_t> || isSame<Lane, uint16_t> || isSame<Lane, int32_t>)
{
    static_assert(N >= 0 && N < int32_t(8 * sizeof(Lane)), "a rounding shift within a lane");
    if constexpr (isSame<Lane, int16_t>)
        return {Isa::template shiftRightRoundI16<N>(a.v)};
    else if constexpr (isSame<Lane, uint16_t>)
        return {Isa::template shiftRightRoundU16<N>(a.v)};
    else
        return {Isa::template shiftRightRoundI32<N>(a.v)};
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> shiftRightRound(SimdVector<Isa, Lane> a, uint32_t count)
    requires(isSame<Lane, int16_t> || isSame<Lane, int32_t>)
{
    PR_ASSERT(count < 8 * sizeof(Lane));
    if constexpr (isSame<Lane, int16_t>)
        return {Isa::shiftRightRoundByI16(a.v, count)};
    else
        return {Isa::shiftRightRoundByI32(a.v, count)};
}

// ---------------------------------------------------------------------------------------------------------------------
// Widening arithmetic

// The sums of the pairs of adjacent lanes, in lanes of twice the bits: lane i is a's lanes 2i and 2i + 1, of unsigned
// bytes or signed 16-bit lanes.
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdWider<Isa, Lane> pairSums(SimdVector<Isa, Lane> a) requires(isSame<Lane, uint8_t> || isSame<Lane, int16_t>)
{
    if constexpr (isSame<Lane, uint8_t>)
        return {Isa::pairSumsU8(a.v)};
    else
        return {Isa::pairSumsI16(a.v)};
}

// The products of the pairs of signed 16-bit lanes, in 32 bits, summed by adjacent pairs, wrapped to 32 bits: lane i is
// a[2i] * b[2i] + a[2i + 1] * b[2i + 1].
template <typename Isa>
PR_FORCE_INLINE SimdVector<Isa, int32_t> dot(SimdVector<Isa, int16_t> a, SimdVector<Isa, int16_t> b) {
    return {Isa::dotI16(a.v, b.v)};
}

// a * c + b * d of the low four signed 16-bit lanes or of the high four, in 32 bits, wrapped to 32 bits, where c and d
// are constants or vectors of lanes.
template <typename Isa>
PR_FORCE_INLINE SimdVector<Isa, int32_t> multiplyAddLow(SimdVector<Isa, int16_t> a, int16_t c, SimdVector<Isa, int16_t> b,
        int16_t d) {
    return {Isa::multiplyAddLowI16(a.v, c, b.v, d)};
}
template <typename Isa>
PR_FORCE_INLINE SimdVector<Isa, int32_t> multiplyAddHigh(SimdVector<Isa, int16_t> a, int16_t c, SimdVector<Isa, int16_t> b,
        int16_t d) {
    return {Isa::multiplyAddHighI16(a.v, c, b.v, d)};
}
template <typename Isa>
PR_FORCE_INLINE SimdVector<Isa, int32_t> multiplyAddLow(SimdVector<Isa, int16_t> a, SimdVector<Isa, int16_t> c,
        SimdVector<Isa, int16_t> b, SimdVector<Isa, int16_t> d) {
    return {Isa::multiplyAddLowI16(a.v, c.v, b.v, d.v)};
}
template <typename Isa>
PR_FORCE_INLINE SimdVector<Isa, int32_t> multiplyAddHigh(SimdVector<Isa, int16_t> a, SimdVector<Isa, int16_t> c,
        SimdVector<Isa, int16_t> b, SimdVector<Isa, int16_t> d) {
    return {Isa::multiplyAddHighI16(a.v, c.v, b.v, d.v)};
}

// `acc` plus the products of the low four signed 16-bit lanes of `a` and `b`, or of the high four, in 32 bits, wrapped.
template <typename Isa>
PR_FORCE_INLINE SimdVector<Isa, int32_t> multiplyAccumulateLow(SimdVector<Isa, int32_t> acc, SimdVector<Isa, int16_t> a,
        SimdVector<Isa, int16_t> b) {
    return {Isa::multiplyAccumulateLowI16(acc.v, a.v, b.v)};
}
template <typename Isa>
PR_FORCE_INLINE SimdVector<Isa, int32_t> multiplyAccumulateHigh(SimdVector<Isa, int32_t> acc, SimdVector<Isa, int16_t> a,
        SimdVector<Isa, int16_t> b) {
    return {Isa::multiplyAccumulateHighI16(acc.v, a.v, b.v)};
}

// ---------------------------------------------------------------------------------------------------------------------
// Comparisons, masks and sums

// The masks of the pairs of lanes that are equal, and of those of `a` less or greater than those of `b`.
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdMask<Isa, Lane> equal(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b) {
    if constexpr (isSame<Lane, float>)
        return {Isa::equalF32(a.v, b.v)};
    else if constexpr (sizeof(Lane) == 1)
        return {Isa::equal8(a.v, b.v)};
    else if constexpr (sizeof(Lane) == 2)
        return {Isa::equal16(a.v, b.v)};
    else
        return {Isa::equal32(a.v, b.v)};
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdMask<Isa, Lane> lessThan(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b) {
    if constexpr (isSame<Lane, float>)
        return {Isa::lessThanF32(a.v, b.v)};
    else if constexpr (isSame<Lane, int8_t>)
        return {Isa::lessThanI8(a.v, b.v)};
    else if constexpr (isSame<Lane, uint8_t>)
        return {Isa::lessThanU8(a.v, b.v)};
    else if constexpr (isSame<Lane, int16_t>)
        return {Isa::lessThanI16(a.v, b.v)};
    else if constexpr (isSame<Lane, uint16_t>)
        return {Isa::lessThanU16(a.v, b.v)};
    else if constexpr (isSame<Lane, int32_t>)
        return {Isa::lessThanI32(a.v, b.v)};
    else
        return {Isa::lessThanU32(a.v, b.v)};
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdMask<Isa, Lane> greaterThan(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b) {
    return lessThan(b, a);
}

// Each lane of `a` where `mask` holds, and of `b` where it does not.
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> select(SimdMask<Isa, Lane> mask, SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b) {
    return SimdVector<Isa, Lane>::fromBytes(Isa::select8(mask.bytes(), a.bytes(), b.bytes()));
}

// Returns true if any lane of `a` is not zero, as of a mask that holds anywhere, or if every lane of a mask holds.
template <typename Isa, typename Lane>
PR_FORCE_INLINE bool any(SimdVector<Isa, Lane> a) requires(!isSame<Lane, float>)
{
    return Isa::any8(a.bytes());
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE bool all(SimdVector<Isa, Lane> mask) requires(isSame<Lane, typename SimdLaneTraits<Lane>::Signed>)
{
    return Isa::all8(mask.bytes());
}

// The top bit of each byte lane, as bit i of the result for lane i: of a mask, the lanes where it holds. A vector of up
// to two blocks.
template <typename Isa, typename Lane>
PR_FORCE_INLINE uint32_t bitMask(SimdVector<Isa, Lane> a) requires(sizeof(Lane) == 1 && Isa::kBlocks <= 2)
{
    return Isa::bitMask8(a.bytes());
}

// The sum of the lanes: of unsigned bytes and signed 16-bit lanes, which fits 32 bits; of 32-bit lanes, wrapped to 32
// bits; and of floats, as (a0 + a2) + (a1 + a3).
template <typename Lane>
using SimdLaneSum = Conditional<isSame<Lane, uint8_t>, uint32_t, Conditional<isSame<Lane, int16_t>, int32_t, Lane>>;
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdLaneSum<Lane> laneSum(SimdVector<Isa, Lane> a)
    requires(isSame<Lane, uint8_t> || isSame<Lane, int16_t> || sizeof(Lane) == 4)
{
    if constexpr (isSame<Lane, uint8_t>)
        return Isa::sumU8(a.v);
    else if constexpr (isSame<Lane, int16_t>)
        return Isa::sumI16(a.v);
    else if constexpr (isSame<Lane, float>)
        return Isa::sumF32(a.v);
    else
        return Lane(Isa::sum32(a.v));
}

// ---------------------------------------------------------------------------------------------------------------------
// Floats

// The square root of each lane.
template <typename Isa>
PR_FORCE_INLINE SimdVector<Isa, float> sqrt(SimdVector<Isa, float> a) {
    return {Isa::sqrtF32(a.v)};
}

// Each lane rounded down to a whole number: infinities, NaN and lanes already whole are themselves.
template <typename Isa>
PR_FORCE_INLINE SimdVector<Isa, float> floor(SimdVector<Isa, float> a) {
    return {Isa::floorF32(a.v)};
}

// ---------------------------------------------------------------------------------------------------------------------
// Lane moves

// Lane N of a vector of one block, from 0 to the vector's lanes less one, or a vector of it in every lane.
template <int32_t N, typename Isa, typename Lane>
PR_FORCE_INLINE Lane extractLane(SimdVector<Isa, Lane> a) requires(Isa::kBlocks == 1)
{
    static_assert(N >= 0 && N < int32_t(SimdVector<Isa, Lane>::kLanes), "a lane of the vector");
    if constexpr (isSame<Lane, float>)
        return Isa::template extractF32<N>(a.v);
    else if constexpr (sizeof(Lane) == 1)
        return Lane(Isa::template extract8<N>(a.bytes()));
    else if constexpr (sizeof(Lane) == 2)
        return Lane(Isa::template extract16<N>(a.v));
    else
        return Lane(Isa::template extract32<N>(a.v));
}
template <int32_t N, typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> splatLane(SimdVector<Isa, Lane> a) requires(Isa::kBlocks == 1)
{
    static_assert(N >= 0 && N < int32_t(SimdVector<Isa, Lane>::kLanes), "a lane of the vector");
    if constexpr (isSame<Lane, float>)
        return {Isa::template splatLaneF32<N>(a.v)};
    else if constexpr (sizeof(Lane) == 1)
        return SimdVector<Isa, Lane>::fromBytes(Isa::template splatLane8<N>(a.bytes()));
    else if constexpr (sizeof(Lane) == 2)
        return {Isa::template splatLane16<N>(a.v)};
    else
        return {Isa::template splatLane32<N>(a.v)};
}

// Lanes N to N + kBlockLanes - 1 of the lanes of each block of `low` followed by those of `high`, for N from 0 to
// kBlockLanes: alignLanes<N> of zeros and `a` moves a's lanes up by kBlockLanes - N, and of `a` and zeros down by N.
template <int32_t N, typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> alignLanes(SimdVector<Isa, Lane> low, SimdVector<Isa, Lane> high) {
    static_assert(N >= 0 && N <= int32_t(SimdVector<Isa, Lane>::kBlockLanes), "a lane of the pair");
    return SimdVector<Isa,
        Lane>::fromBytes(Isa::template alignBytes<N * int32_t(sizeof(Lane))>(low.bytes(), high.bytes()));
}

// The lanes of the low halves of each block of `a` and `b` interleaved, a0 b0 a1 b1 and so on, or of the high halves.
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> zipLow(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b) {
    if constexpr (sizeof(Lane) == 1)
        return SimdVector<Isa, Lane>::fromBytes(Isa::zipLow8(a.bytes(), b.bytes()));
    else if constexpr (sizeof(Lane) == 2)
        return SimdVector<Isa, Lane>::fromBytes(Isa::zipLow16(a.bytes(), b.bytes()));
    else
        return SimdVector<Isa, Lane>::fromBytes(Isa::zipLow32(a.bytes(), b.bytes()));
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> zipHigh(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b) {
    if constexpr (sizeof(Lane) == 1)
        return SimdVector<Isa, Lane>::fromBytes(Isa::zipHigh8(a.bytes(), b.bytes()));
    else if constexpr (sizeof(Lane) == 2)
        return SimdVector<Isa, Lane>::fromBytes(Isa::zipHigh16(a.bytes(), b.bytes()));
    else
        return SimdVector<Isa, Lane>::fromBytes(Isa::zipHigh32(a.bytes(), b.bytes()));
}

// The even lanes of each block of `a` then those of `b`, or the odd ones: the inverse of zipLow and zipHigh.
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> unzipEven(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b) {
    if constexpr (sizeof(Lane) == 1)
        return SimdVector<Isa, Lane>::fromBytes(Isa::unzipEven8(a.bytes(), b.bytes()));
    else if constexpr (sizeof(Lane) == 2)
        return SimdVector<Isa, Lane>::fromBytes(Isa::unzipEven16(a.bytes(), b.bytes()));
    else
        return SimdVector<Isa, Lane>::fromBytes(Isa::unzipEven32(a.bytes(), b.bytes()));
}
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> unzipOdd(SimdVector<Isa, Lane> a, SimdVector<Isa, Lane> b) {
    if constexpr (sizeof(Lane) == 1)
        return SimdVector<Isa, Lane>::fromBytes(Isa::unzipOdd8(a.bytes(), b.bytes()));
    else if constexpr (sizeof(Lane) == 2)
        return SimdVector<Isa, Lane>::fromBytes(Isa::unzipOdd16(a.bytes(), b.bytes()));
    else
        return SimdVector<Isa, Lane>::fromBytes(Isa::unzipOdd32(a.bytes(), b.bytes()));
}

// The bytes of each block of `table` at each byte lane of the block of `indices`, or zero where an index is past the
// block.
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, Lane> lookup(SimdVector<Isa, Lane> table, SimdVector<Isa, uint8_t> indices)
    requires(sizeof(Lane) == 1)
{
    return SimdVector<Isa, Lane>::fromBytes(Isa::lookup8(table.bytes(), indices.v));
}

// The entries of `table` at each lane of `indices`, one lane at a time: a vector that a table's lookups fill without a
// pass through memory.
template <typename Isa>
PR_FORCE_INLINE SimdVector<Isa, int16_t> gather(const int16_t* PR_NONNULL table, SimdVector<Isa, uint16_t> indices) {
    return {Isa::gather16(table, indices.v)};
}

// The entries of `table` at each lane of `indices`, each of which must be a valid index into it.
template <typename Isa>
PR_FORCE_INLINE SimdVector<Isa, int32_t> gather(const int32_t* PR_NONNULL table, SimdVector<Isa, int32_t> indices) {
    return {Isa::gather32(table, indices.v)};
}

// Transposes the vectors as the rows of a square matrix: lane j of row i trades with lane i of row j, in each block.
// Eight vectors of 16-bit lanes or four of 32-bit lanes.
template <typename Isa, typename Lane>
PR_FORCE_INLINE void transpose(SimdVector<Isa, Lane> (&rows)[16 / sizeof(Lane)]) requires(sizeof(Lane) >= 2)
{
    if constexpr (sizeof(Lane) == 2) {
        typename Isa::V16 lanes[8];
        for (uint32_t i = 0; i < 8; ++i)
            lanes[i] = rows[i].v;
        Isa::transpose16(lanes);
        for (uint32_t i = 0; i < 8; ++i)
            rows[i].v = lanes[i];
    } else {
        typename Isa::V32 lanes[4];
        for (uint32_t i = 0; i < 4; ++i)
            lanes[i] = bitCast<typename Isa::V32>(rows[i].v);
        Isa::transpose32(lanes);
        for (uint32_t i = 0; i < 4; ++i)
            rows[i].v = bitCast<typename SimdVector<Isa, Lane>::Native>(lanes[i]);
    }
}

// Transposes the halves of eight vectors of bytes as the rows of two 8 by 8 matrices, the low halves' and the high
// halves': byte j of the low half of row i trades with byte i of the low half of row j, and so for the high halves.
template <typename Isa, typename Lane>
PR_FORCE_INLINE void transposeHalves(SimdVector<Isa, Lane> (&rows)[8]) requires(sizeof(Lane) == 1)
{
    typename Isa::V8 bytes[8];
    for (uint32_t i = 0; i < 8; ++i)
        bytes[i] = rows[i].v;
    Isa::transposeHalves8(bytes);
    for (uint32_t i = 0; i < 8; ++i)
        rows[i].v = bytes[i];
}

// Loads Count vectors of bytes of one block, 2 to 4, from the 16 * Count bytes at `p`, in which they interleave, as the
// channels of pixels do: byte i of vector k is byte Count * i + k. Stores them interleaved likewise.
template <uint32_t Count, typename Isa>
PR_FORCE_INLINE void loadInterleaved(const uint8_t* PR_NONNULL p, SimdVector<Isa, uint8_t> (&out)[Count])
    requires(Isa::kBlocks == 1)
{
    typename Isa::V8 bytes[Count];
    Isa::template loadInterleaved8<Count>(p, bytes);
    for (uint32_t k = 0; k < Count; ++k)
        out[k].v = bytes[k];
}
template <uint32_t Count, typename Isa>
PR_FORCE_INLINE void storeInterleaved(uint8_t* PR_NONNULL p, const SimdVector<Isa, uint8_t> (&in)[Count])
    requires(Isa::kBlocks == 1)
{
    typename Isa::V8 bytes[Count];
    for (uint32_t k = 0; k < Count; ++k)
        bytes[k] = in[k].v;
    Isa::template storeInterleaved8<Count>(p, bytes);
}

// ---------------------------------------------------------------------------------------------------------------------
// Pixels

// Loads samples of type `Pixel`, uint8_t or uint16_t, to 16-bit lanes, and stores lanes to them: as many from one row
// as the vector has lanes, eight to a block, or of a vector of one block, four from each of two rows. A store saturates
// signed lanes to the samples' range, and keeps the low bits of unsigned ones, which lie within it. The bytes of 8-bit
// samples in 16-bit lanes, as storePixels stores them, in the vector's low half and again in its high half.
template <typename Isa, typename Lane>
PR_FORCE_INLINE SimdVector<Isa, uint8_t> pixelBytes(SimdVector<Isa, Lane> lanes) requires(sizeof(Lane) == 2)
{
    if constexpr (isSame<Lane, int16_t>)
        return SimdVector<Isa, uint8_t>::fromSaturated(lanes, lanes);
    else
        return SimdVector<Isa, uint8_t>::fromTruncated(lanes, lanes);
}
template <typename Pixel, typename Isa = SimdNative>
PR_FORCE_INLINE SimdVector<Isa, uint16_t> loadPixels(const Pixel* PR_NONNULL p) requires(Isa::kBlocks <= 2)
{
    if constexpr (sizeof(Pixel) == 1)
        return SimdVector<Isa, uint16_t>::loadWidened(p);
    else
        return SimdVector<Isa, uint16_t>::load(p);
}
template <typename Pixel, typename Isa = SimdNative>
PR_FORCE_INLINE SimdVector<Isa, uint16_t> loadPixelHalves(const Pixel* PR_NONNULL low, const Pixel* PR_NONNULL high)
    requires(Isa::kBlocks == 1)
{
    if constexpr (sizeof(Pixel) == 1)
        return SimdVector<Isa, uint16_t>::loadWidenedHalves(low, high);
    else
        return SimdVector<Isa, uint16_t>::loadHalves(low, high);
}
template <typename Isa, typename Lane, typename Pixel>
PR_FORCE_INLINE void storePixels(Pixel* PR_NONNULL p, SimdVector<Isa, Lane> lanes)
    requires(sizeof(Lane) == 2 && Isa::kBlocks <= 2)
{
    if constexpr (sizeof(Pixel) == 2)
        reinterpret<uint16_t>(lanes).store(p);
    else if constexpr (Isa::kBlocks == 1)
        pixelBytes(lanes).storeLow(p);
    else
        Isa::storeNarrowSatU8(p, lanes.v);
}
template <typename Isa, typename Lane, typename Pixel>
PR_FORCE_INLINE void storePixelHalves(Pixel* PR_NONNULL low, Pixel* PR_NONNULL high, SimdVector<Isa, Lane> lanes)
    requires(sizeof(Lane) == 2 && Isa::kBlocks == 1)
{
    if constexpr (sizeof(Pixel) == 2) {
        reinterpret<uint16_t>(lanes).storeHalves(low, high);
    } else {
        const typename Isa::V8 bytes = pixelBytes(lanes).bytes();
        Isa::storeQuarter(low, bytes);
        Isa::storeQuarter(high, Isa::template alignBytes<4>(bytes, bytes));
    }
}

// Loads sixteen samples of type `Pixel` to two vectors of 16-bit lanes, the first eight and the next, and stores two
// vectors' lanes to them, as loadPixels and storePixels do: a byte's in one vector of bytes.
template <typename Pixel, typename Isa = SimdNative>
PR_FORCE_INLINE SimdPair<SimdVector<Isa, uint16_t>> loadPixels16(const Pixel* PR_NONNULL p) requires(Isa::kBlocks == 1)
{
    if constexpr (sizeof(Pixel) == 1) {
        const SimdVector<Isa, uint8_t> bytes = SimdVector<Isa, uint8_t>::load(p);
        return {bytes.widenLow(), bytes.widenHigh()};
    } else {
        return {SimdVector<Isa, uint16_t>::load(p), SimdVector<Isa, uint16_t>::load(p + 8)};
    }
}
template <typename Isa, typename Lane, typename Pixel>
PR_FORCE_INLINE void storePixels16(Pixel* PR_NONNULL p, SimdVector<Isa, Lane> low, SimdVector<Isa, Lane> high)
    requires(sizeof(Lane) == 2 && Isa::kBlocks == 1)
{
    if constexpr (sizeof(Pixel) == 2) {
        reinterpret<uint16_t>(low).store(p);
        reinterpret<uint16_t>(high).store(p + 8);
    } else if constexpr (isSame<Lane, int16_t>) {
        SimdVector<Isa, uint8_t>::fromSaturated(low, high).store(p);
    } else {
        SimdVector<Isa, uint8_t>::fromTruncated(low, high).store(p);
    }
}

// Loads four samples of type `Pixel` to 32-bit lanes, and stores lanes within the samples' range to them.
template <typename Pixel, typename Isa = SimdNative>
PR_FORCE_INLINE SimdVector<Isa, int32_t> loadPixels4(const Pixel* PR_NONNULL p) requires(Isa::kBlocks == 1)
{
    return SimdVector<Isa, int32_t>::loadWidened(p);
}
template <typename Isa, typename Pixel>
PR_FORCE_INLINE void storePixels4(Pixel* PR_NONNULL p, SimdVector<Isa, int32_t> lanes) requires(Isa::kBlocks == 1)
{
    const SimdVector<Isa, uint16_t> samples = SimdVector<Isa, uint16_t>::fromTruncated(lanes, lanes);
    if constexpr (sizeof(Pixel) == 2)
        samples.storeLow(p);
    else
        Isa::storeQuarter(p, SimdVector<Isa, uint8_t>::fromTruncated(samples, samples).bytes());
}

} // namespace pr

PR_ASSUME_NONNULL_END
