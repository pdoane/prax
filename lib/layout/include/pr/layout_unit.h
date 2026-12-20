// Layout units: the fixed-point distance that layout measures in, and vectors and rectangles of it.
//
// All geometry that layout produces is in units. Sums are exact, so offsets do not drift down a long document, and
// equal geometry is equal in bits, which caches rely on. C++ has saturating operators for them.

#pragma once

#include "pr/base.h"
#include "pr/float.h"
#include "pr/geom.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Units

// A distance in layout's unit, 1/64 of a pixel (26.6 fixed point): about ±33.5M pixels, the whole range of int32_t,
// saturating at its ends.
typedef struct PrLayoutUnit {
    int32_t raw;
} PrLayoutUnit;

// The units in a pixel.
enum { kPrLayoutUnitsPerPx = 64 };

// Returns `px` pixels in units, truncated toward zero, saturating at the ends of the range; NaN is zero. As an
// initializer, PR_LAYOUT_UNIT(px) gives the same for a constant. The double form keeps the precision of large offsets.
static inline PrLayoutUnit prLayoutUnitFromPxDouble(double px) {
    double units = px * PR_VALUE_CAST(double, kPrLayoutUnitsPerPx);
    PrLayoutUnit unit;
    if (units != units)
        unit.raw = 0;
    else if (units >= 2147483647.0)
        unit.raw = 2147483647;
    else if (units <= -2147483648.0)
        unit.raw = -2147483647 - 1;
    else
        unit.raw = PR_VALUE_CAST(int32_t, units);
    return unit;
}
static inline PrLayoutUnit prLayoutUnitFromPx(float px) {
    return prLayoutUnitFromPxDouble(PR_VALUE_CAST(double, px));
}
#define PR_LAYOUT_UNIT(px) {PR_VALUE_CAST(int32_t, (px) * PR_VALUE_CAST(int32_t, kPrLayoutUnitsPerPx))}

// Returns `px` pixels in whole units rounded down, up, or to the nearest, halfway away from zero, saturating as
// prLayoutUnitFromPx does.
static inline PrLayoutUnit prLayoutUnitFromPxFloorDouble(double px) {
    double scale = PR_VALUE_CAST(double, kPrLayoutUnitsPerPx);
    return prLayoutUnitFromPxDouble(prF64Floor(px * scale) / scale);
}
static inline PrLayoutUnit prLayoutUnitFromPxCeilDouble(double px) {
    double scale = PR_VALUE_CAST(double, kPrLayoutUnitsPerPx);
    return prLayoutUnitFromPxDouble(prF64Ceil(px * scale) / scale);
}
static inline PrLayoutUnit prLayoutUnitFromPxRoundDouble(double px) {
    double scale = PR_VALUE_CAST(double, kPrLayoutUnitsPerPx);
    return prLayoutUnitFromPxDouble(prF64Round(px * scale) / scale);
}
static inline PrLayoutUnit prLayoutUnitFromPxFloor(float px) {
    return prLayoutUnitFromPxFloorDouble(PR_VALUE_CAST(double, px));
}
static inline PrLayoutUnit prLayoutUnitFromPxCeil(float px) {
    return prLayoutUnitFromPxCeilDouble(PR_VALUE_CAST(double, px));
}
static inline PrLayoutUnit prLayoutUnitFromPxRound(float px) {
    return prLayoutUnitFromPxRoundDouble(PR_VALUE_CAST(double, px));
}

// Returns a unit's value in pixels.
static inline float prLayoutUnitToPx(PrLayoutUnit unit) {
    return PR_VALUE_CAST(float, unit.raw) / PR_VALUE_CAST(float, kPrLayoutUnitsPerPx);
}
static inline double prLayoutUnitToPxDouble(PrLayoutUnit unit) {
    return PR_VALUE_CAST(double, unit.raw) / PR_VALUE_CAST(double, kPrLayoutUnitsPerPx);
}

// ---------------------------------------------------------------------------------------------------------------------
// Vectors and rectangles

// A point, an offset or an extent, in units.
typedef struct PrLayoutVec {
    PrLayoutUnit x;
    PrLayoutUnit y;
} PrLayoutVec;

// A rectangle in units, from its left and top edges to its right and bottom ones.
typedef struct PrLayoutRect {
    PrLayoutUnit left;
    PrLayoutUnit top;
    PrLayoutUnit right;
    PrLayoutUnit bottom;
} PrLayoutRect;

// Returns a vector or rectangle of pixels in units, as prLayoutUnitFromPx converts each component, or a vector or
// rectangle of units in pixels.
static inline PrLayoutVec prLayoutVecFromPx(PrVec2 px) {
    PrLayoutVec vec;
    vec.x = prLayoutUnitFromPx(px.x);
    vec.y = prLayoutUnitFromPx(px.y);
    return vec;
}
static inline PrVec2 prLayoutVecToPx(PrLayoutVec vec) {
    PrVec2 px;
    px.x = prLayoutUnitToPx(vec.x);
    px.y = prLayoutUnitToPx(vec.y);
    return px;
}
static inline PrRect prLayoutRectToPx(PrLayoutRect rect) {
    PrRect px;
    px.left = prLayoutUnitToPx(rect.left);
    px.top = prLayoutUnitToPx(rect.top);
    px.right = prLayoutUnitToPx(rect.right);
    px.bottom = prLayoutUnitToPx(rect.bottom);
    return px;
}
static inline PrLayoutRect prLayoutRectFromPx(PrRect px) {
    PrLayoutRect rect;
    rect.left = prLayoutUnitFromPx(px.left);
    rect.top = prLayoutUnitFromPx(px.top);
    rect.right = prLayoutUnitFromPx(px.right);
    rect.bottom = prLayoutUnitFromPx(px.bottom);
    return rect;
}

// Returns the width and height of `rect`.
static inline PrLayoutVec prLayoutRectExtent(PrLayoutRect rect) {
    PrLayoutVec extent;
    extent.x.raw = rect.right.raw - rect.left.raw;
    extent.y.raw = rect.bottom.raw - rect.top.raw;
    return extent;
}

// ---------------------------------------------------------------------------------------------------------------------
// Scrolling

// Axes of a scroll container, as those along which a user can scroll it, or along which a scroll that it cannot take
// chains to the containers around it.
enum {
    PrLayoutScrollFlag_X = 1 << 0,
    PrLayoutScrollFlag_Y = 1 << 1,
};
typedef uint8_t PrLayoutScrollFlags;

// A scroll offset in units, or the distance between two. Its components are raw units, as wide as the scroll range of a
// container whose content stands for something far longer than a box can be. A move that the offset takes in one step,
// as a wheel's or anchoring's, is a vector of units.
typedef struct PrLayoutScrollVec {
    int64_t x;
    int64_t y;
} PrLayoutScrollVec;

// The scroll offsets that a container may take, in raw units: the smallest as left and top, the greatest as right and
// bottom.
typedef struct PrLayoutScrollRange {
    int64_t left;
    int64_t top;
    int64_t right;
    int64_t bottom;
} PrLayoutScrollRange;

// Returns raw units as a unit, saturating at the ends of its range.
static inline PrLayoutUnit prLayoutUnitFromRaw64(int64_t raw) {
    PrLayoutUnit unit;
    unit.raw = raw > 2147483647 ? 2147483647 : raw < -2147483647 - 1 ? -2147483647 - 1 : PR_VALUE_CAST(int32_t, raw);
    return unit;
}

// Returns a vector of units as a scroll vector, or a scroll vector as a vector of units, saturating at the ends of a
// unit's range.
static inline PrLayoutScrollVec prLayoutScrollVecFromVec(PrLayoutVec vec) {
    PrLayoutScrollVec out;
    out.x = vec.x.raw;
    out.y = vec.y.raw;
    return out;
}
static inline PrLayoutVec prLayoutScrollVecToVec(PrLayoutScrollVec vec) {
    PrLayoutVec out;
    out.x = prLayoutUnitFromRaw64(vec.x);
    out.y = prLayoutUnitFromRaw64(vec.y);
    return out;
}

// Returns a scroll vector in pixels, in double precision or in single precision for what shows it on the screen, as a
// scrollbar's thumb does, or pixels as a scroll vector, rounded to the nearest unit.
static inline PrDVec2 prLayoutScrollVecToPx(PrLayoutScrollVec vec) {
    PrDVec2 px;
    px.x = PR_VALUE_CAST(double, vec.x) / PR_VALUE_CAST(double, kPrLayoutUnitsPerPx);
    px.y = PR_VALUE_CAST(double, vec.y) / PR_VALUE_CAST(double, kPrLayoutUnitsPerPx);
    return px;
}
static inline PrVec2 prLayoutScrollVecToPxFloat(PrLayoutScrollVec vec) {
    PrDVec2 px = prLayoutScrollVecToPx(vec);
    PrVec2 out;
    out.x = PR_VALUE_CAST(float, px.x);
    out.y = PR_VALUE_CAST(float, px.y);
    return out;
}
static inline PrLayoutScrollVec prLayoutScrollVecFromPx(PrDVec2 px) {
    PrLayoutScrollVec out;
    out.x = PR_VALUE_CAST(int64_t, prF64Round(px.x * PR_VALUE_CAST(double, kPrLayoutUnitsPerPx)));
    out.y = PR_VALUE_CAST(int64_t, prF64Round(px.y * PR_VALUE_CAST(double, kPrLayoutUnitsPerPx)));
    return out;
}

// Returns a rectangle of units as a scroll range, or a scroll range in pixels.
static inline PrLayoutScrollRange prLayoutScrollRangeFromRect(PrLayoutRect rect) {
    PrLayoutScrollRange range;
    range.left = rect.left.raw;
    range.top = rect.top.raw;
    range.right = rect.right.raw;
    range.bottom = rect.bottom.raw;
    return range;
}
static inline PrRect prLayoutScrollRangeToPx(PrLayoutScrollRange range) {
    double scale = PR_VALUE_CAST(double, kPrLayoutUnitsPerPx);
    PrRect px;
    px.left = PR_VALUE_CAST(float, PR_VALUE_CAST(double, range.left) / scale);
    px.top = PR_VALUE_CAST(float, PR_VALUE_CAST(double, range.top) / scale);
    px.right = PR_VALUE_CAST(float, PR_VALUE_CAST(double, range.right) / scale);
    px.bottom = PR_VALUE_CAST(float, PR_VALUE_CAST(double, range.bottom) / scale);
    return px;
}

// Returns `offset` within `range`.
static inline PrLayoutScrollVec prLayoutScrollClamp(PrLayoutScrollVec offset, PrLayoutScrollRange range) {
    PrLayoutScrollVec out;
    out.x = offset.x < range.left ? range.left : offset.x > range.right ? range.right : offset.x;
    out.y = offset.y < range.top ? range.top : offset.y > range.bottom ? range.bottom : offset.y;
    return out;
}

#if defined(__cplusplus)
}
#endif

#if defined(__cplusplus)

// ---------------------------------------------------------------------------------------------------------------------
// C++ operators

// Returns a raw value clamped to the range of a unit, as the operators below saturate.
constexpr PrLayoutUnit prLayoutUnitClamped(int64_t raw) {
    return PrLayoutUnit{raw > INT32_MAX ? INT32_MAX : raw < INT32_MIN ? INT32_MIN : static_cast<int32_t>(raw)};
}

// Returns the unit nearest to `raw` units, as sizing computes them in doubles, clamped to the range of a unit.
inline PrLayoutUnit prLayoutUnitRounded(double raw) {
    return prLayoutUnitClamped(int64_t(prF64Round(raw)));
}

// The operators of units, each saturating at the ends of the range. A sum costs an add and a branch on its overflow,
// which is never taken in practice.
inline PrLayoutUnit operator+(PrLayoutUnit a, PrLayoutUnit b) {
#if defined(__clang__) || defined(__GNUC__)
    PrLayoutUnit sum;
    if (__builtin_add_overflow(a.raw, b.raw, &sum.raw))
        sum.raw = b.raw > 0 ? INT32_MAX : INT32_MIN;
    return sum;
#else
    return prLayoutUnitClamped(int64_t(a.raw) + b.raw);
#endif
}
inline PrLayoutUnit operator-(PrLayoutUnit a, PrLayoutUnit b) {
#if defined(__clang__) || defined(__GNUC__)
    PrLayoutUnit difference;
    if (__builtin_sub_overflow(a.raw, b.raw, &difference.raw))
        difference.raw = b.raw < 0 ? INT32_MAX : INT32_MIN;
    return difference;
#else
    return prLayoutUnitClamped(int64_t(a.raw) - b.raw);
#endif
}
inline PrLayoutUnit operator-(PrLayoutUnit a) {
    return PrLayoutUnit{a.raw == INT32_MIN ? INT32_MAX : -a.raw};
}
inline PrLayoutUnit operator*(PrLayoutUnit a, int32_t n) {
    return prLayoutUnitClamped(int64_t(a.raw) * n);
}
inline PrLayoutUnit operator/(PrLayoutUnit a, int32_t n) {
    return PrLayoutUnit{a.raw / n};
}
inline PrLayoutUnit& operator+=(PrLayoutUnit& a, PrLayoutUnit b) {
    return a = a + b;
}
inline PrLayoutUnit& operator-=(PrLayoutUnit& a, PrLayoutUnit b) {
    return a = a - b;
}
inline bool operator==(PrLayoutUnit a, PrLayoutUnit b) {
    return a.raw == b.raw;
}
inline bool operator!=(PrLayoutUnit a, PrLayoutUnit b) {
    return a.raw != b.raw;
}
inline bool operator<(PrLayoutUnit a, PrLayoutUnit b) {
    return a.raw < b.raw;
}
inline bool operator<=(PrLayoutUnit a, PrLayoutUnit b) {
    return a.raw <= b.raw;
}
inline bool operator>(PrLayoutUnit a, PrLayoutUnit b) {
    return a.raw > b.raw;
}
inline bool operator>=(PrLayoutUnit a, PrLayoutUnit b) {
    return a.raw >= b.raw;
}

// The operators of vectors of units, each saturating at the ends of the range.
inline PrLayoutVec operator+(PrLayoutVec a, PrLayoutVec b) {
    return PrLayoutVec{a.x + b.x, a.y + b.y};
}
inline PrLayoutVec operator-(PrLayoutVec a, PrLayoutVec b) {
    return PrLayoutVec{a.x - b.x, a.y - b.y};
}
inline PrLayoutVec operator-(PrLayoutVec a) {
    return PrLayoutVec{-a.x, -a.y};
}
inline PrLayoutVec& operator+=(PrLayoutVec& a, PrLayoutVec b) {
    return a = a + b;
}
inline PrLayoutVec& operator-=(PrLayoutVec& a, PrLayoutVec b) {
    return a = a - b;
}
inline bool operator==(PrLayoutVec a, PrLayoutVec b) {
    return a.x == b.x && a.y == b.y;
}
inline bool operator!=(PrLayoutVec a, PrLayoutVec b) {
    return !(a == b);
}
inline bool operator==(PrLayoutRect a, PrLayoutRect b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}
inline bool operator!=(PrLayoutRect a, PrLayoutRect b) {
    return !(a == b);
}

// The operators of scroll vectors and ranges, which are exact.
inline PrLayoutScrollVec operator+(PrLayoutScrollVec a, PrLayoutScrollVec b) {
    return PrLayoutScrollVec{a.x + b.x, a.y + b.y};
}
inline PrLayoutScrollVec operator-(PrLayoutScrollVec a, PrLayoutScrollVec b) {
    return PrLayoutScrollVec{a.x - b.x, a.y - b.y};
}
inline PrLayoutScrollVec operator-(PrLayoutScrollVec a) {
    return PrLayoutScrollVec{-a.x, -a.y};
}
inline PrLayoutScrollVec& operator+=(PrLayoutScrollVec& a, PrLayoutScrollVec b) {
    return a = a + b;
}
inline PrLayoutScrollVec& operator-=(PrLayoutScrollVec& a, PrLayoutScrollVec b) {
    return a = a - b;
}
inline bool operator==(PrLayoutScrollVec a, PrLayoutScrollVec b) {
    return a.x == b.x && a.y == b.y;
}
inline bool operator!=(PrLayoutScrollVec a, PrLayoutScrollVec b) {
    return !(a == b);
}
inline bool operator==(PrLayoutScrollRange a, PrLayoutScrollRange b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}
inline bool operator!=(PrLayoutScrollRange a, PrLayoutScrollRange b) {
    return !(a == b);
}

#endif

PR_ASSUME_NONNULL_END
