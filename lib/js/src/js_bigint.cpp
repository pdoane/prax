// BigInt: arbitrary-precision integers, their operators and conversions, and the BigInt constructor and prototype.
//
// ecma262 - https://tc39.es/ecma262/#sec-bigint-objects

#include "js/src/js_bigint.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/float.h"
#include "pr/hash.h"
#include "pr/integer.h"
#include "pr/mem.h"

#include "js/src/js_interp.h"
#include "js/src/js_object.h"
#include "js/src/js_symbol.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Magnitudes
//
// A magnitude is an array of 64-bit limbs, least significant first. The functions below read and write them in place,
// with no heap, so that the parser can use them too. A length counts limbs, and a trimmed magnitude has no zero limb at
// its top.

// Limbs that a computation owns: on the stack for a few, in memory for more. A Limbs is never copied, since `data` may
// point into it.
struct Limbs {
    static constexpr uint32_t kLocal = 4;

    uint64_t local[kLocal];
    uint64_t* data;
    uint32_t length;

    // Makes room for `capacity` zeroed limbs, all of which the length counts.
    void init(uint32_t capacity) {
        if (capacity <= kLocal) {
            prMemZero(local, sizeof(local));
            data = local;
        } else {
            data = allocZeroedArray<uint64_t>(capacity);
        }
        length = capacity;
    }

    void reset() {
        if (data != local)
            prMemoryFree(data);
    }
};

uint32_t trimmed(const uint64_t* limbs, uint32_t length) {
    while (length != 0 && limbs[length - 1] == 0)
        --length;
    return length;
}

// The number of bits of a trimmed magnitude.
uint64_t bitLength(const uint64_t* limbs, uint32_t length) {
    if (length == 0)
        return 0;
    return uint64_t(length - 1) * 64 + prU64HighestBit(limbs[length - 1]) + 1;
}

int compareMagnitude(const uint64_t* a, uint32_t an, const uint64_t* b, uint32_t bn) {
    if (an != bn)
        return an < bn ? -1 : 1;
    for (uint32_t i = an; i-- != 0;) {
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

// Writes a + b to `out`, which holds the longer's length plus one, and returns its length.
uint32_t addMagnitude(const uint64_t* a, uint32_t an, const uint64_t* b, uint32_t bn, uint64_t* out) {
    if (an < bn) {
        const uint64_t* t = a;
        a = b;
        b = t;
        uint32_t tn = an;
        an = bn;
        bn = tn;
    }
    uint64_t carry = 0;
    for (uint32_t i = 0; i < an; ++i) {
        uint64_t x = a[i];
        uint64_t sum = x + carry;
        uint64_t next = sum < x ? 1 : 0;
        if (i < bn) {
            uint64_t with = sum + b[i];
            next += with < sum ? 1 : 0;
            sum = with;
        }
        out[i] = sum;
        carry = next;
    }
    out[an] = carry;
    return an + uint32_t(carry);
}

// Writes a - b to `out`, which holds an limbs, for a magnitude a at least b, and returns its trimmed length.
uint32_t subMagnitude(const uint64_t* a, uint32_t an, const uint64_t* b, uint32_t bn, uint64_t* out) {
    uint64_t borrow = 0;
    for (uint32_t i = 0; i < an; ++i) {
        uint64_t x = a[i];
        uint64_t y = i < bn ? b[i] : 0;
        uint64_t difference = x - y;
        uint64_t next = x < y ? 1 : 0;
        uint64_t result = difference - borrow;
        next += difference < borrow ? 1 : 0;
        out[i] = result;
        borrow = next;
    }
    PR_ASSERT(borrow == 0);
    return trimmed(out, an);
}

// The limb operations between the questions that a long operation asks of the interrupt function.
constexpr uint64_t kStepWork = 1u << 14;

// The work of a long operation, which asks the realm's interrupt function as script does, once for each kStepWork limb
// operations, so that an operation on millions of limbs stops when asked. An operation that nothing may stop has no
// realm.
struct Steps {
    JsRealm* PR_NULLABLE realm;
    uint64_t work;

    // Counts `operations`, and returns false once the interrupt stops script, which the operation then ends with.
    bool add(uint64_t operations) {
        if (realm == nullptr)
            return true;
        work += operations;
        for (; work >= kStepWork; work -= kStepWork) {
            if (!jsCheckInterrupt(realm))
                return false;
        }
        return true;
    }
};

// Adds the magnitude `src` into `dst` in place, whose `dstLength` limbs the sum fits.
void addInto(uint64_t* dst, uint32_t dstLength, const uint64_t* src, uint32_t srcLength) {
    uint64_t carry = 0;
    uint32_t i = 0;
    for (; i < srcLength; ++i) {
        uint64_t sum = dst[i] + src[i];
        uint64_t next = sum < src[i] ? 1 : 0;
        uint64_t with = sum + carry;
        next += with < sum ? 1 : 0;
        dst[i] = with;
        carry = next;
    }
    for (; carry != 0 && i < dstLength; ++i) {
        dst[i] += 1;
        carry = dst[i] == 0 ? 1 : 0;
    }
    PR_ASSERT(carry == 0);
}

// The length past which a multiplication splits its operands (Karatsuba's), which saves more than the splitting costs.
constexpr uint32_t kKaratsubaLimbs = 40;

bool mulMagnitude(const uint64_t* a, uint32_t an, const uint64_t* b, uint32_t bn, uint64_t* out, Steps* steps);

// Writes a * b to `out` limb by limb.
bool mulSchoolbook(const uint64_t* a, uint32_t an, const uint64_t* b, uint32_t bn, uint64_t* out, Steps* steps) {
    for (uint32_t i = 0; i < an; ++i) {
        if (!steps->add(bn))
            return false;
        uint64_t carry = 0;
        uint64_t x = a[i];
        if (x == 0)
            continue;
        for (uint32_t j = 0; j < bn; ++j) {
            uint64_t high = 0;
            uint64_t low = prU64Mul128(x, b[j], &high);
            low += carry;
            high += low < carry ? 1 : 0;
            uint64_t sum = out[i + j] + low;
            high += sum < low ? 1 : 0;
            out[i + j] = sum;
            carry = high;
        }
        out[i + bn] = carry;
    }
    return true;
}

// Writes a * b to `out`, which holds an + bn zeroed limbs and aliases neither: by halves, as a0 b0 + (a0 b1 + a1 b0)
// B^m + a1 b1 B^2m, whose middle term is (a0 + a1)(b0 + b1) - a0 b0 - a1 b1, so that a product of n limbs takes about
// n^1.6 limb products. A longer operand is taken in pieces of the shorter's length. Returns false once the interrupt
// stops script.
bool mulMagnitude(const uint64_t* a, uint32_t an, const uint64_t* b, uint32_t bn, uint64_t* out, Steps* steps) {
    if (an < bn) {
        const uint64_t* swapped = a;
        a = b;
        b = swapped;
        uint32_t length = an;
        an = bn;
        bn = length;
    }
    if (bn < kKaratsubaLimbs)
        return mulSchoolbook(a, an, b, bn, out, steps);
    if (an >= 2 * bn) {
        Limbs piece;
        piece.init(2 * bn);
        bool ok = true;
        for (uint32_t at = 0; ok && at < an; at += bn) {
            uint32_t count = an - at < bn ? an - at : bn;
            prMemZero(piece.data, size_t(count + bn) * sizeof(uint64_t));
            ok = mulMagnitude(a + at, count, b, bn, piece.data, steps);
            if (ok)
                addInto(out + at, an + bn - at, piece.data, trimmed(piece.data, count + bn));
        }
        piece.reset();
        return ok;
    }
    // An operand of fewer limbs than the split has no high half.
    uint32_t m = (an + 1) / 2;
    uint32_t a1n = an - m;
    uint32_t b1n = bn - m;
    if (!mulMagnitude(a, m, b, m, out, steps) || (b1n != 0 && !mulMagnitude(a + m, a1n, b + m, b1n, out + 2 * m, steps)))
        return false;
    Limbs sa;
    Limbs sb;
    Limbs middle;
    sa.init(m + 1);
    sb.init(m + 1);
    uint32_t san = addMagnitude(a, m, a + m, a1n, sa.data);
    uint32_t sbn = addMagnitude(b, m, b + m, b1n, sb.data);
    middle.init(san + sbn);
    bool ok = mulMagnitude(sa.data, san, sb.data, sbn, middle.data, steps);
    if (ok) {
        uint32_t middleLength = trimmed(middle.data, san + sbn);
        middleLength = subMagnitude(middle.data, middleLength, out, trimmed(out, 2 * m), middle.data);
        middleLength = subMagnitude(middle.data, middleLength, out + 2 * m, trimmed(out + 2 * m, an + bn - 2 * m),
            middle.data);
        addInto(out + m, an + bn - m, middle.data, middleLength);
    }
    sa.reset();
    sb.reset();
    middle.reset();
    return ok;
}

// Divides a magnitude by one limb in place, and returns the remainder.
uint64_t divSmallInPlace(uint64_t* limbs, uint32_t length, uint64_t divisor) {
    uint64_t remainder = 0;
    for (uint32_t i = length; i-- != 0;)
        limbs[i] = prU64Div128(remainder, limbs[i], divisor, &remainder);
    return remainder;
}

// Multiplies a magnitude by one limb and adds another, in place, into `length` limbs that have room for the carry.
// Returns the new length.
uint32_t mulAddSmallInPlace(uint64_t* limbs, uint32_t length, uint64_t factor, uint64_t addend) {
    uint64_t carry = addend;
    for (uint32_t i = 0; i < length; ++i) {
        uint64_t high = 0;
        uint64_t low = prU64Mul128(limbs[i], factor, &high);
        low += carry;
        high += low < carry ? 1 : 0;
        limbs[i] = low;
        carry = high;
    }
    if (carry != 0)
        limbs[length++] = carry;
    return length;
}

// Writes a << shift to `out`, which holds an + shift / 64 + 1 limbs, and returns its trimmed length.
uint32_t shiftLeftMagnitude(const uint64_t* a, uint32_t an, uint64_t shift, uint64_t* out) {
    uint32_t words = uint32_t(shift / 64);
    uint32_t bits = uint32_t(shift % 64);
    for (uint32_t i = 0; i < words; ++i)
        out[i] = 0;
    uint64_t carry = 0;
    for (uint32_t i = 0; i < an; ++i) {
        out[i + words] = bits == 0 ? a[i] : (a[i] << bits) | carry;
        carry = bits == 0 ? 0 : a[i] >> (64 - bits);
    }
    out[an + words] = carry;
    return trimmed(out, an + words + 1);
}

// Writes a >> shift to `out`, which holds an limbs, and returns its trimmed length. Sets `*lost` if a bit shifted out
// was set.
uint32_t shiftRightMagnitude(const uint64_t* a, uint32_t an, uint64_t shift, uint64_t* out, bool* lost) {
    *lost = false;
    if (shift >= uint64_t(an) * 64) {
        *lost = trimmed(a, an) != 0;
        return 0;
    }
    uint32_t words = uint32_t(shift / 64);
    uint32_t bits = uint32_t(shift % 64);
    for (uint32_t i = 0; i < words; ++i)
        *lost = *lost || a[i] != 0;
    if (bits != 0)
        *lost = *lost || (a[words] & ((uint64_t(1) << bits) - 1)) != 0;
    uint32_t length = an - words;
    for (uint32_t i = 0; i < length; ++i) {
        uint64_t low = a[i + words] >> bits;
        uint64_t high = bits != 0 && i + words + 1 < an ? a[i + words + 1] << (64 - bits) : 0;
        out[i] = low | high;
    }
    return trimmed(out, length);
}

// Divides a magnitude by another of two limbs or more (Knuth's algorithm D, TAOCP 4.3.1), with the quotient's an - bn
// + 1 limbs in `quotient` and the remainder's bn limbs in `remainder`, either of which may be null. The divisor is
// trimmed, and an is at least bn.
bool divMagnitude(const uint64_t* a, uint32_t an, const uint64_t* b, uint32_t bn, uint64_t* PR_NULLABLE quotient,
        uint64_t* PR_NULLABLE remainder, Steps* steps) {
    PR_ASSERT(bn >= 2 && an >= bn && b[bn - 1] != 0);
    // Normalize, so that the divisor's top limb has its top bit set and each quotient limb's estimate is off by at most
    // two.
    uint32_t shift = 63 - prU64HighestBit(b[bn - 1]);
    Limbs v;
    v.init(bn);
    Limbs u;
    u.init(an + 1);
    for (uint32_t i = bn; i-- != 0;)
        v.data[i] = (b[i] << shift) | (shift != 0 && i != 0 ? b[i - 1] >> (64 - shift) : 0);
    u.data[an] = shift != 0 ? a[an - 1] >> (64 - shift) : 0;
    for (uint32_t i = an; i-- != 0;)
        u.data[i] = (a[i] << shift) | (shift != 0 && i != 0 ? a[i - 1] >> (64 - shift) : 0);
    uint64_t top = v.data[bn - 1];
    uint64_t next = v.data[bn - 2];
    for (uint32_t j = an - bn + 1; j-- != 0;) {
        if (!steps->add(bn)) {
            u.reset();
            v.reset();
            return false;
        }
        // Estimate the quotient limb from the top two limbs of the remainder and the top limb of the divisor.
        uint64_t numeratorHigh = u.data[j + bn];
        uint64_t numeratorLow = u.data[j + bn - 1];
        uint64_t estimate = 0;
        uint64_t rest = 0;
        bool restFits = true;
        if (numeratorHigh >= top) {
            estimate = ~uint64_t(0);
            rest = numeratorLow + top;
            restFits = rest >= numeratorLow;
        } else {
            estimate = prU64Div128(numeratorHigh, numeratorLow, top, &rest);
        }
        while (restFits) {
            uint64_t productHigh = 0;
            uint64_t productLow = prU64Mul128(estimate, next, &productHigh);
            uint64_t third = u.data[j + bn - 2];
            if (productHigh < rest || (productHigh == rest && productLow <= third))
                break;
            --estimate;
            uint64_t grown = rest + top;
            restFits = grown >= rest;
            rest = grown;
        }
        // Subtract estimate * divisor from the remainder's limbs at j.
        uint64_t carry = 0;
        uint64_t borrow = 0;
        for (uint32_t i = 0; i < bn; ++i) {
            uint64_t high = 0;
            uint64_t low = prU64Mul128(estimate, v.data[i], &high);
            low += carry;
            high += low < carry ? 1 : 0;
            carry = high;
            uint64_t x = u.data[i + j];
            uint64_t difference = x - low;
            uint64_t nextBorrow = x < low ? 1 : 0;
            uint64_t result = difference - borrow;
            nextBorrow += difference < borrow ? 1 : 0;
            u.data[i + j] = result;
            borrow = nextBorrow;
        }
        uint64_t x = u.data[j + bn];
        uint64_t less = x - carry;
        bool under = x < carry || less < borrow;
        u.data[j + bn] = less - borrow;
        if (under) {
            // The estimate was one too large: add the divisor back.
            --estimate;
            uint64_t sumCarry = 0;
            for (uint32_t i = 0; i < bn; ++i) {
                uint64_t sum = u.data[i + j] + sumCarry;
                uint64_t nextCarry = sum < sumCarry ? 1 : 0;
                uint64_t with = sum + v.data[i];
                nextCarry += with < sum ? 1 : 0;
                u.data[i + j] = with;
                sumCarry = nextCarry;
            }
            u.data[j + bn] += sumCarry;
        }
        if (quotient != nullptr)
            quotient[j] = estimate;
    }
    if (remainder != nullptr) {
        for (uint32_t i = 0; i < bn; ++i)
            remainder[i] = (u.data[i] >> shift) | (shift != 0 ? u.data[i + 1] << (64 - shift) : 0);
    }
    u.reset();
    v.reset();
    return true;
}

// The value of a digit in radixes up to 36, or 36 for a character that is none.
uint32_t digitValue(char c) {
    if (c >= '0' && c <= '9')
        return uint32_t(c - '0');
    char lower = char(c | 0x20);
    if (lower >= 'a' && lower <= 'z')
        return uint32_t(lower - 'a' + 10);
    return 36;
}

// The most digits in `radix` whose value a limb holds, and the radix to that power.
uint32_t chunkDigits(uint32_t radix, uint64_t* power) {
    uint32_t digits = 0;
    uint64_t value = 1;
    while (value <= ~uint64_t(0) / radix) {
        value *= radix;
        ++digits;
    }
    *power = value;
    return digits;
}

// The bits of a digit in `radix` if it is a power of two, whose digits are runs of the magnitude's bits, or 0.
uint32_t digitBits(uint32_t radix) {
    return (radix & (radix - 1)) == 0 ? prU64LowestBit(radix) : 0;
}

// Parses digits in `radix`, every one valid, into `out`, which the caller resets. A radix that is a power of two places
// each digit's bits, and any other multiplies in a limb's worth of digits at a time.
void parseMagnitude(PrStringView digits, uint32_t radix, Limbs* out) {
    if (uint32_t bits = digitBits(radix); bits != 0) {
        uint32_t capacity = uint32_t((uint64_t(digits.size) * bits + 63) / 64) + 1;
        out->init(capacity);
        uint64_t at = 0;
        for (size_t i = digits.size; i-- != 0; at += bits) {
            uint64_t value = digitValue(digits.data[i]);
            uint32_t limb = uint32_t(at / 64);
            uint32_t offset = uint32_t(at % 64);
            out->data[limb] |= value << offset;
            if (offset + bits > 64)
                out->data[limb + 1] |= value >> (64 - offset);
        }
        out->length = trimmed(out->data, capacity);
        return;
    }
    // A digit takes less than six bits, at radix 36, and the carry of each step may take one more limb.
    uint32_t capacity = uint32_t(digits.size * 6 / 64) + 2;
    out->init(capacity);
    uint64_t power = 0;
    uint32_t perChunk = chunkDigits(radix, &power);
    uint32_t length = 0;
    size_t at = 0;
    // The first chunk takes the digits that the others leave, so that each of the others is whole.
    size_t first = digits.size % perChunk;
    if (first == 0)
        first = perChunk;
    while (at < digits.size) {
        size_t count = at == 0 ? first : perChunk;
        uint64_t chunk = 0;
        uint64_t factor = 1;
        for (size_t i = 0; i < count; ++i) {
            chunk = chunk * radix + digitValue(digits.data[at + i]);
            factor *= radix;
        }
        length = mulAddSmallInPlace(out->data, length, factor, chunk);
        at += count;
    }
    out->length = trimmed(out->data, length);
}

// The digits of magnitudes in a radix that is not a power of two: a limb's worth of digits at a time, and the powers
// that a long magnitude is split by, (radix^perChunk)^(2^i), which have perChunk * 2^i digits, each made once, by
// squaring.
struct Radix {
    struct Power {
        uint64_t* limbs;
        uint32_t length;
    };

    uint32_t radix;
    uint64_t power;
    uint32_t perChunk;
    RawArray<Power> powers;

    // The power at `level`, which the call makes with those below it.
    bool powerAt(uint32_t level, Steps* steps) {
        while (powers.count <= level) {
            if (powers.count == 0) {
                uint64_t* one = allocZeroedArray<uint64_t>(1);
                one[0] = power;
                powers.push({one, 1});
                continue;
            }
            const Power& last = powers.last();
            uint64_t* square = allocZeroedArray<uint64_t>(size_t(last.length) * 2);
            if (!mulMagnitude(last.limbs, last.length, last.limbs, last.length, square, steps)) {
                prMemoryFree(square);
                return false;
            }
            powers.push({square, trimmed(square, last.length * 2)});
        }
        return true;
    }

    void reset() {
        for (const Power& at : powers)
            prMemoryFree(at.limbs);
        powers.reset();
    }
};

// The limbs past which a conversion to digits splits the magnitude by a power of the radix into parts that convert
// apart, so that its divisions multiply and subtract whole limbs rather than divide out one chunk of digits at a time.
constexpr uint32_t kSplitLimbs = 64;

// Appends the digits of a short magnitude, which it consumes, zero-padded to `width` digits.
bool appendChunks(const Radix* r, uint64_t* limbs, uint32_t length, uint64_t width, PrTextBuffer* out, Steps* steps) {
    constexpr char kDigits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    // The digits come least significant first, into a buffer that is then reversed.
    PrTextBuffer reversed = {};
    length = trimmed(limbs, length);
    while (length != 0) {
        if (!steps->add(length)) {
            prTextBufferReset(&reversed);
            return false;
        }
        uint64_t chunk = divSmallInPlace(limbs, length, r->power);
        length = trimmed(limbs, length);
        for (uint32_t i = 0; i < r->perChunk && (length != 0 || chunk != 0); ++i) {
            prTextBufferAppendChar(&reversed, kDigits[chunk % r->radix]);
            chunk /= r->radix;
        }
    }
    PrStringView text = prTextBufferView(&reversed);
    for (uint64_t i = text.size; i < width; ++i)
        prTextBufferAppendChar(out, '0');
    if (text.size == 0 && width == 0)
        prTextBufferAppendChar(out, '0');
    for (size_t i = text.size; i-- != 0;)
        prTextBufferAppendChar(out, text.data[i]);
    prTextBufferReset(&reversed);
    return true;
}

// Appends the digits of a magnitude, which it may consume, zero-padded to `width` digits: one that is long, by the
// largest power of the radix that it reaches, as its quotient's digits and then its remainder's, which take as many
// digits as the power has, and one that is short, a chunk at a time.
bool appendDigits(Radix* r, uint64_t* limbs, uint32_t length, uint64_t width, PrTextBuffer* out, Steps* steps) {
    length = trimmed(limbs, length);
    if (length <= kSplitLimbs)
        return appendChunks(r, limbs, length, width, out, steps);
    // The level of the power whose square the magnitude does not reach, which is the largest it reaches: a power of
    // half its length or more.
    uint32_t level = 0;
    for (;;) {
        if (!r->powerAt(level + 1, steps))
            return false;
        const Radix::Power& next = r->powers.data[level + 1];
        if (next.length > length || compareMagnitude(limbs, length, next.limbs, next.length) < 0)
            break;
        ++level;
    }
    const Radix::Power divisor = r->powers.data[level];
    uint64_t lowDigits = uint64_t(r->perChunk) << level;
    if (divisor.length < 2 || compareMagnitude(limbs, length, divisor.limbs, divisor.length) < 0)
        return appendChunks(r, limbs, length, width, out, steps);
    Limbs quotient;
    Limbs remainder;
    quotient.init(length - divisor.length + 1);
    remainder.init(divisor.length);
    bool ok = divMagnitude(limbs, length, divisor.limbs, divisor.length, quotient.data, remainder.data, steps) &&
        appendDigits(r, quotient.data, quotient.length, width > lowDigits ? width - lowDigits : 0, out, steps) &&
        appendDigits(r, remainder.data, remainder.length, lowDigits, out, steps);
    quotient.reset();
    remainder.reset();
    return ok;
}

// Appends the digits of a magnitude in `radix`, which it consumes. A radix that is a power of two reads each digit's
// bits, and any other divides out a limb's worth of digits at a time.
bool appendMagnitude(uint64_t* limbs, uint32_t length, uint32_t radix, PrTextBuffer* out, Steps* steps) {
    constexpr char kDigits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    length = trimmed(limbs, length);
    if (length == 0) {
        prTextBufferAppendChar(out, '0');
        return true;
    }
    if (uint32_t bits = digitBits(radix); bits != 0) {
        uint64_t total = uint64_t(length - 1) * 64 + prU64HighestBit(limbs[length - 1]) + 1;
        for (uint64_t digit = (total + bits - 1) / bits; digit-- != 0;) {
            uint64_t at = digit * bits;
            uint32_t limb = uint32_t(at / 64);
            uint32_t offset = uint32_t(at % 64);
            uint64_t value = limbs[limb] >> offset;
            if (offset + bits > 64 && limb + 1 < length)
                value |= limbs[limb + 1] << (64 - offset);
            prTextBufferAppendChar(out, kDigits[value & (radix - 1)]);
        }
        return true;
    }
    Radix r = {.radix = radix, .power = 0, .perChunk = 0, .powers = {}};
    r.perChunk = chunkDigits(radix, &r.power);
    bool ok = appendDigits(&r, limbs, length, 0, out, steps);
    r.reset();
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Values

// A BigInt's sign and magnitude, read in place: a cell's limbs, or the one limb of an inline value, which the view
// holds. A view is never copied, since `limbs` may point into it.
struct Digits {
    const uint64_t* limbs;
    uint32_t length;
    bool negative;
    uint64_t own;

    explicit Digits(PrJsValue value) {
        if (jsIsInlineBigInt(value)) {
            int64_t number = jsInlineBigIntOf(value);
            negative = number < 0;
            own = negative ? uint64_t(0) - uint64_t(number) : uint64_t(number);
            limbs = &own;
            length = own != 0 ? 1 : 0;
        } else {
            const JsBigInt* cell = jsBigIntOf(value);
            PR_ASSERT(cell != nullptr);
            negative = cell->negative;
            limbs = jsBigIntLimbs(cell);
            length = cell->length;
            own = 0;
        }
    }

    Digits(const Digits&) = delete;
    Digits& operator=(const Digits&) = delete;
};

// The BigInt of a sign and a magnitude, inline if it fits.
PrJsValue make(JsHeap* heap, bool negative, const uint64_t* limbs, uint32_t length) {
    length = trimmed(limbs, length);
    if (length == 0)
        return jsInlineBigInt(0);
    if (length == 1) {
        uint64_t magnitude = limbs[0];
        if (!negative && magnitude <= uint64_t(kJsInlineBigIntMax))
            return jsInlineBigInt(int64_t(magnitude));
        if (negative && magnitude <= uint64_t(kJsInlineBigIntMax) + 1)
            return jsInlineBigInt(int64_t(uint64_t(0) - magnitude));
    }
    JsBigInt* cell = static_cast<JsBigInt*>(jsAllocate(heap, JsCellKind_BigInt,
        sizeof(JsBigInt) + size_t(length) * sizeof(uint64_t)));
    cell->negative = negative;
    cell->length = length;
    prMemCopy(const_cast<uint64_t*>(jsBigIntLimbs(cell)), limbs, size_t(length) * sizeof(uint64_t));
    return jsCellValue(cell);
}

PrJsValue fromLimbs(JsHeap* heap, bool negative, Limbs* limbs) {
    PrJsValue value = make(heap, negative, limbs->data, limbs->length);
    limbs->reset();
    return value;
}

bool tooLarge(JsRealm* realm) {
    return jsThrow(realm, PrJsErrorKind_RangeError, "the BigInt is too large");
}

// a + b, with b's sign flipped if `subtract`.
PrJsValue addSigned(JsHeap* heap, const Digits& a, const Digits& b, bool subtract) {
    bool bNegative = b.negative != subtract && b.length != 0;
    Limbs out;
    if (a.negative == bNegative) {
        out.init((a.length > b.length ? a.length : b.length) + 1);
        out.length = addMagnitude(a.limbs, a.length, b.limbs, b.length, out.data);
        return fromLimbs(heap, a.negative, &out);
    }
    int order = compareMagnitude(a.limbs, a.length, b.limbs, b.length);
    if (order == 0)
        return jsInlineBigInt(0);
    const Digits& larger = order > 0 ? a : b;
    const Digits& smaller = order > 0 ? b : a;
    out.init(larger.length);
    out.length = subMagnitude(larger.limbs, larger.length, smaller.limbs, smaller.length, out.data);
    return fromLimbs(heap, order > 0 ? a.negative : bNegative, &out);
}

// a * b, or false once the interrupt stops script.
bool multiply(JsRealm* realm, const Digits& a, const Digits& b, PrJsValue* result) {
    if (a.length == 0 || b.length == 0) {
        *result = jsInlineBigInt(0);
        return true;
    }
    Limbs out;
    out.init(a.length + b.length);
    Steps steps = {.realm = realm, .work = 0};
    if (!mulMagnitude(a.limbs, a.length, b.limbs, b.length, out.data, &steps)) {
        out.reset();
        return false;
    }
    out.length = a.length + b.length;
    *result = fromLimbs(realm->heap, a.negative != b.negative, &out);
    return true;
}

// a / b truncated toward zero, or a % b with the sign of a, or false once the interrupt stops script. b is not zero.
bool divide(JsRealm* realm, const Digits& a, const Digits& b, bool wantRemainder, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    if (compareMagnitude(a.limbs, a.length, b.limbs, b.length) < 0) {
        *out = wantRemainder ? make(heap, a.negative, a.limbs, a.length) : jsInlineBigInt(0);
        return true;
    }
    Limbs quotient;
    Limbs remainder;
    quotient.init(a.length);
    if (b.length == 1) {
        prMemCopy(quotient.data, a.limbs, size_t(a.length) * sizeof(uint64_t));
        uint64_t rest = divSmallInPlace(quotient.data, a.length, b.limbs[0]);
        remainder.init(1);
        remainder.data[0] = rest;
    } else {
        remainder.init(b.length);
        Steps steps = {.realm = realm, .work = 0};
        if (!divMagnitude(a.limbs, a.length, b.limbs, b.length, quotient.data, remainder.data, &steps)) {
            quotient.reset();
            remainder.reset();
            return false;
        }
    }
    if (wantRemainder)
        *out = make(heap, a.negative, remainder.data, remainder.length);
    else
        *out = make(heap, a.negative != b.negative, quotient.data, quotient.length);
    quotient.reset();
    remainder.reset();
    return true;
}

// Writes the low `length` limbs of a's two's complement, sign-extended, to `out`.
void twosComplement(const Digits& a, uint64_t* out, uint32_t length) {
    for (uint32_t i = 0; i < length; ++i)
        out[i] = i < a.length ? a.limbs[i] : 0;
    if (!a.negative)
        return;
    // -m is ~(m - 1).
    uint64_t borrow = 1;
    for (uint32_t i = 0; i < length; ++i) {
        uint64_t x = out[i];
        out[i] = ~(x - borrow);
        borrow = x < borrow ? 1 : 0;
    }
}

// The BigInt of `length` limbs of two's complement, whose top bit is the sign.
PrJsValue fromTwosComplement(JsHeap* heap, Limbs* limbs) {
    uint32_t length = limbs->length;
    bool negative = length != 0 && (limbs->data[length - 1] >> 63) != 0;
    if (negative) {
        // m is ~x + 1.
        uint64_t carry = 1;
        for (uint32_t i = 0; i < length; ++i) {
            uint64_t x = ~limbs->data[i] + carry;
            carry = x < carry ? 1 : 0;
            limbs->data[i] = x;
        }
    }
    return fromLimbs(heap, negative, limbs);
}

PrJsValue bitwise(JsHeap* heap, JsBigIntOp op, const Digits& a, const Digits& b) {
    // One limb past the longer holds the sign of either.
    uint32_t length = (a.length > b.length ? a.length : b.length) + 1;
    Limbs x;
    Limbs y;
    x.init(length);
    y.init(length);
    twosComplement(a, x.data, length);
    twosComplement(b, y.data, length);
    for (uint32_t i = 0; i < length; ++i) {
        if (op == JsBigIntOp_BitAnd)
            x.data[i] &= y.data[i];
        else if (op == JsBigIntOp_BitOr)
            x.data[i] |= y.data[i];
        else
            x.data[i] ^= y.data[i];
    }
    y.reset();
    return fromTwosComplement(heap, &x);
}

// a << shift, or a >> shift if `right`, which rounds toward negative infinity.
bool shiftBy(JsRealm* realm, const Digits& a, uint64_t shift, bool right, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    if (a.length == 0) {
        *out = jsInlineBigInt(0);
        return true;
    }
    if (!right) {
        if (bitLength(a.limbs, a.length) + shift > kJsBigIntMaxBits)
            return tooLarge(realm);
        Limbs result;
        result.init(a.length + uint32_t(shift / 64) + 1);
        result.length = shiftLeftMagnitude(a.limbs, a.length, shift, result.data);
        *out = fromLimbs(heap, a.negative, &result);
        return true;
    }
    Limbs result;
    result.init(a.length + 1);
    bool lost = false;
    result.length = shiftRightMagnitude(a.limbs, a.length, shift, result.data, &lost);
    if (a.negative && lost) {
        // floor(-m / 2^n) is -ceil(m / 2^n).
        uint64_t one = 1;
        result.length = addMagnitude(result.data, result.length, &one, 1, result.data);
    }
    *out = fromLimbs(heap, a.negative, &result);
    return true;
}

bool shift(JsRealm* realm, const Digits& a, const Digits& b, bool right, PrJsValue* out) {
    // A negative count shifts the other way.
    bool toRight = right != b.negative;
    bool huge = b.length > 1 || (b.length == 1 && b.limbs[0] > kJsBigIntMaxBits);
    if (!huge || a.length == 0)
        return shiftBy(realm, a, b.length != 0 && !huge ? b.limbs[0] : 0, toRight, out);
    if (!toRight)
        return tooLarge(realm);
    // Every bit shifts out, which leaves 0, or -1 for a negative value, as a shift rounds toward negative infinity.
    *out = jsInlineBigInt(a.negative ? -1 : 0);
    return true;
}

// BigInt::exponentiate (ecma262/#sec-numeric-types-bigint-exponentiate).
bool exponentiate(JsRealm* realm, PrJsValue base, const Digits& exponent, PrJsValue* out) {
    if (exponent.negative)
        return jsThrow(realm, PrJsErrorKind_RangeError, "a BigInt's exponent is negative");
    Digits b(base);
    // 0, 1 and -1 stay small at any power.
    if (b.length == 0 || (b.length == 1 && b.limbs[0] == 1)) {
        bool odd = exponent.length != 0 && (exponent.limbs[0] & 1) != 0;
        if (exponent.length == 0)
            *out = jsInlineBigInt(1);
        else
            *out = b.negative && !odd ? jsInlineBigInt(1) : base;
        return true;
    }
    // A base of two bits or more has at least (bits - 1) * exponent + 1 bits at the power.
    if (exponent.length > 1 || exponent.limbs[0] > kJsBigIntMaxBits ||
            (bitLength(b.limbs, b.length) - 1) * exponent.limbs[0] >= kJsBigIntMaxBits)
        return tooLarge(realm);
    uint64_t power = exponent.length != 0 ? exponent.limbs[0] : 0;
    PrJsValue result = jsInlineBigInt(1);
    PrJsValue square = base;
    while (power != 0) {
        if ((power & 1) != 0) {
            Digits x(result);
            Digits y(square);
            if (!multiply(realm, x, y, &result))
                return false;
        }
        power >>= 1;
        if (power != 0) {
            Digits x(square);
            if (bitLength(x.limbs, x.length) * 2 > kJsBigIntMaxBits)
                return tooLarge(realm);
            Digits y(square);
            if (!multiply(realm, x, y, &square))
                return false;
        }
    }
    Digits r(result);
    if (bitLength(r.limbs, r.length) > kJsBigIntMaxBits)
        return tooLarge(realm);
    *out = result;
    return true;
}

// The limbs of the magnitude of an integral number, at most 17 of them, and their count.
uint32_t numberLimbs(double integral, uint64_t* out) {
    double magnitude = integral < 0 ? -integral : integral;
    if (magnitude < 18446744073709551616.0) {
        out[0] = uint64_t(magnitude);
        return out[0] != 0 ? 1 : 0;
    }
    uint64_t bits = 0;
    prMemCopy(&bits, &magnitude, sizeof(bits));
    int32_t exponent = int32_t((bits >> 52) & 0x7ff) - 1075;
    uint64_t mantissa = (bits & ((uint64_t(1) << 52) - 1)) | (uint64_t(1) << 52);
    // The magnitude is at least 2^64, so the exponent is positive.
    uint64_t one[1] = {mantissa};
    return shiftLeftMagnitude(one, 1, uint64_t(exponent), out);
}

// The number of a magnitude, ties to even.
double magnitudeToNumber(const uint64_t* limbs, uint32_t length) {
    uint64_t bits = bitLength(limbs, length);
    if (bits <= 64)
        return length == 0 ? 0.0 : double(limbs[0]);
    if (bits > 1024)
        return kPrF64Infinity;
    // The top 64 bits, with a sticky bit for any below them, round as the whole would.
    uint64_t shift = bits - 64;
    uint32_t word = uint32_t(shift / 64);
    uint32_t bit = uint32_t(shift % 64);
    uint64_t top = limbs[word] >> bit;
    if (bit != 0)
        top |= limbs[word + 1] << (64 - bit);
    bool sticky = bit != 0 && (limbs[word] & ((uint64_t(1) << bit) - 1)) != 0;
    for (uint32_t i = 0; i < word && !sticky; ++i)
        sticky = limbs[i] != 0;
    double rounded = double(top | (sticky ? 1 : 0));
    // 2^shift, which is a normal number, scales exactly; a product past the largest double is infinity.
    uint64_t scaleBits = uint64_t(1023 + shift) << 52;
    double scale = 0;
    prMemCopy(&scale, &scaleBits, sizeof(scale));
    return rounded * scale;
}

// StringIntegerLiteral (ecma262/#prod-StringIntegerLiteral): the BigInt of a string's text, if it spells one.
bool parseStringInteger(JsHeap* heap, PrStringView text, PrJsValue* out) {
    text = jsTrimText(text, true, true);
    if (text.size == 0) {
        *out = jsInlineBigInt(0);
        return true;
    }
    uint32_t radix = 10;
    bool negative = false;
    if (text.size > 2 && text.data[0] == '0' && digitValue(text.data[1]) >= 10) {
        char marker = char(text.data[1] | 0x20);
        radix = marker == 'x' ? 16 : marker == 'o' ? 8 : marker == 'b' ? 2 : 0;
        if (radix == 0)
            return false;
        text = {text.data + 2, text.size - 2};
    } else if (text.data[0] == '+' || text.data[0] == '-') {
        negative = text.data[0] == '-';
        text = {text.data + 1, text.size - 1};
    }
    if (text.size == 0)
        return false;
    for (size_t i = 0; i < text.size; ++i) {
        if (digitValue(text.data[i]) >= radix)
            return false;
    }
    Limbs limbs;
    parseMagnitude(text, radix, &limbs);
    *out = fromLimbs(heap, negative, &limbs);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// The constructor and the prototype

bool result(JsCallInfo* call, PrJsValue value) {
    call->result = value;
    return true;
}

// ThisBigIntValue (ecma262/#sec-thisbigintvalue).
bool thisBigInt(JsCallInfo* call, PrJsValue* out) {
    PrJsValue value = call->receiver;
    if (JsObject* object = jsObjectOf(value)) {
        if (object->objectClass == JsObjectClass_BigInt)
            value = jsAs<JsInternalObject>(object)->primitive;
    }
    if (!jsIsBigInt(value))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not a BigInt");
    *out = value;
    return true;
}

// BigInt (ecma262/#sec-bigint-constructor-number-value).
bool bigIntConstruct(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    if (call->construct)
        return jsThrow(realm, PrJsErrorKind_TypeError, "BigInt is not a constructor");
    PrJsValue primitive = kJsUndefined;
    if (!jsToPrimitive(realm, jsArg(call, 0), PrJsPreferredType_Number, &primitive))
        return false;
    PrJsValue value = kJsUndefined;
    if (jsIsNumber(primitive)) {
        if (!jsNumberToBigInt(realm, jsNumberOf(primitive), &value))
            return false;
    } else if (!jsToBigInt(realm, primitive, &value)) {
        return false;
    }
    return result(call, value);
}

// BigInt.asIntN (ecma262/#sec-bigint.asintn) and BigInt.asUintN (ecma262/#sec-bigint.asuintn), by the magic: 1 for
// asIntN.
bool bigIntAsN(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    double bits = 0;
    PrJsValue value = kJsUndefined;
    if (!jsToIndex(realm, jsArg(call, 0), &bits) || !jsToBigInt(realm, jsArg(call, 1), &value))
        return false;
    bool isSigned = call->callee->magic == 1;
    if (bits == 0)
        return result(call, jsInlineBigInt(0));
    Digits digits(value);
    // A value whose magnitude has fewer bits than the width is itself, unless it is negative and unsigned, or its top
    // bit is the sign's.
    uint64_t length = bitLength(digits.limbs, digits.length);
    if ((!digits.negative || isSigned) && double(length) < bits)
        return result(call, value);
    if (bits > double(kJsBigIntMaxBits))
        return digits.negative && !isSigned ? tooLarge(realm) : result(call, value);
    uint64_t width = uint64_t(bits);
    uint32_t limbCount = uint32_t((width + 63) / 64);
    Limbs out;
    out.init(limbCount + 1);
    twosComplement(digits, out.data, limbCount);
    out.data[limbCount] = 0;
    uint32_t topBits = uint32_t(width % 64);
    if (topBits != 0)
        out.data[limbCount - 1] &= (uint64_t(1) << topBits) - 1;
    out.length = limbCount + 1;
    bool negative = isSigned && ((out.data[(width - 1) / 64] >> ((width - 1) % 64)) & 1) != 0;
    if (!negative)
        return result(call, fromLimbs(realm->heap, false, &out));
    // 2^width - x, within the width.
    uint64_t carry = 1;
    for (uint32_t i = 0; i < limbCount; ++i) {
        uint64_t x = ~out.data[i] + carry;
        carry = x < carry ? 1 : 0;
        out.data[i] = x;
    }
    if (topBits != 0)
        out.data[limbCount - 1] &= (uint64_t(1) << topBits) - 1;
    return result(call, fromLimbs(realm->heap, true, &out));
}

// BigInt.prototype.toLocaleString (ecma262/#sec-bigint.prototype.tolocalestring), without a locale: the decimal digits.
bool bigIntToLocaleString(JsCallInfo* call) {
    PrJsValue value = kJsUndefined;
    if (!thisBigInt(call, &value))
        return false;
    JsString* string = jsBigIntToString(call->realm, value, 10);
    return string != nullptr && result(call, jsCellValue(string));
}

// BigInt.prototype.toString (ecma262/#sec-bigint.prototype.tostring).
bool bigIntToString(JsCallInfo* call) {
    PrJsValue value = kJsUndefined;
    if (!thisBigInt(call, &value))
        return false;
    uint32_t radix = 10;
    if (!jsIsUndefined(jsArg(call, 0))) {
        double number = 0;
        if (!jsToNumber(call->realm, jsArg(call, 0), &number))
            return false;
        number = jsToIntegerOrInfinity(number);
        if (number < 2 || number > 36)
            return jsThrow(call->realm, PrJsErrorKind_RangeError, "the radix is not from 2 to 36");
        radix = uint32_t(number);
    }
    JsString* string = jsBigIntToString(call->realm, value, radix);
    return string != nullptr && result(call, jsCellValue(string));
}

// BigInt.prototype.valueOf (ecma262/#sec-bigint.prototype.valueof).
bool bigIntValueOf(JsCallInfo* call) {
    PrJsValue value = kJsUndefined;
    return thisBigInt(call, &value) && result(call, value);
}

} // namespace

PrJsValue jsBigIntFromInt64(JsHeap* heap, int64_t value) {
    if (value >= kJsInlineBigIntMin && value <= kJsInlineBigIntMax)
        return jsInlineBigInt(value);
    uint64_t magnitude = value < 0 ? uint64_t(0) - uint64_t(value) : uint64_t(value);
    return make(heap, value < 0, &magnitude, 1);
}

PrJsValue jsBigIntFromUint64(JsHeap* heap, uint64_t value) {
    if (value <= uint64_t(kJsInlineBigIntMax))
        return jsInlineBigInt(int64_t(value));
    return make(heap, false, &value, 1);
}

int64_t jsBigIntToInt64(PrJsValue bigint) {
    return int64_t(jsBigIntToUint64(bigint));
}

uint64_t jsBigIntToUint64(PrJsValue bigint) {
    if (jsIsInlineBigInt(bigint))
        return uint64_t(jsInlineBigIntOf(bigint));
    Digits digits(bigint);
    uint64_t low = 0;
    twosComplement(digits, &low, 1);
    return low;
}

bool jsBigIntBinary(JsRealm* realm, JsBigIntOp op, PrJsValue a, PrJsValue b, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    // Two inline values add, subtract and combine bit by bit within 64 bits.
    if (jsIsInlineBigInt(a) && jsIsInlineBigInt(b)) {
        int64_t x = jsInlineBigIntOf(a);
        int64_t y = jsInlineBigIntOf(b);
        switch (op) {
            case JsBigIntOp_Add:
                *out = jsBigIntFromInt64(heap, x + y);
                return true;
            case JsBigIntOp_Sub:
                *out = jsBigIntFromInt64(heap, x - y);
                return true;
            case JsBigIntOp_BitAnd:
                *out = jsInlineBigInt(x & y);
                return true;
            case JsBigIntOp_BitOr:
                *out = jsInlineBigInt(x | y);
                return true;
            case JsBigIntOp_BitXor:
                *out = jsInlineBigInt(x ^ y);
                return true;
            default:
                break;
        }
    }
    Digits x(a);
    Digits y(b);
    switch (op) {
        case JsBigIntOp_Add:
        case JsBigIntOp_Sub:
            *out = addSigned(heap, x, y, op == JsBigIntOp_Sub);
            break;
        case JsBigIntOp_Mul:
            if (bitLength(x.limbs, x.length) + bitLength(y.limbs, y.length) > uint64_t(kJsBigIntMaxBits) + 1)
                return tooLarge(realm);
            return multiply(realm, x, y, out);
        case JsBigIntOp_Div:
        case JsBigIntOp_Mod:
            if (y.length == 0)
                return jsThrow(realm, PrJsErrorKind_RangeError, "division by zero");
            return divide(realm, x, y, op == JsBigIntOp_Mod, out);
        case JsBigIntOp_Exp:
            return exponentiate(realm, a, y, out);
        case JsBigIntOp_Shl:
        case JsBigIntOp_Shr:
            return shift(realm, x, y, op == JsBigIntOp_Shr, out);
        case JsBigIntOp_Ushr:
            return jsThrow(realm, PrJsErrorKind_TypeError, "BigInts have no unsigned right shift, use >> instead");
        default:
            *out = bitwise(heap, op, x, y);
            break;
    }
    return true;
}

PrJsValue jsBigIntNegate(JsHeap* heap, PrJsValue a) {
    if (jsIsInlineBigInt(a))
        return jsBigIntFromInt64(heap, -jsInlineBigIntOf(a));
    Digits x(a);
    return make(heap, !x.negative, x.limbs, x.length);
}

PrJsValue jsBigIntNot(JsHeap* heap, PrJsValue a) {
    // ~a is -a - 1.
    return jsBigIntIncrement(heap, jsBigIntNegate(heap, a), -1);
}

PrJsValue jsBigIntIncrement(JsHeap* heap, PrJsValue a, int64_t step) {
    if (jsIsInlineBigInt(a))
        return jsBigIntFromInt64(heap, jsInlineBigIntOf(a) + step);
    Digits x(a);
    Digits y(jsInlineBigInt(step));
    return addSigned(heap, x, y, false);
}

int jsBigIntCompare(PrJsValue a, PrJsValue b) {
    if (jsIsInlineBigInt(a) && jsIsInlineBigInt(b)) {
        int64_t x = jsInlineBigIntOf(a);
        int64_t y = jsInlineBigIntOf(b);
        return x < y ? -1 : x > y ? 1 : 0;
    }
    Digits x(a);
    Digits y(b);
    if (x.negative != y.negative)
        return x.negative ? -1 : 1;
    int order = compareMagnitude(x.limbs, x.length, y.limbs, y.length);
    return x.negative ? -order : order;
}

int jsBigIntCompareNumber(PrJsValue a, double b) {
    if (prF64IsNan(b))
        return kJsUnordered;
    if (b == kPrF64Infinity)
        return -1;
    if (b == -kPrF64Infinity)
        return 1;
    Digits x(a);
    double integral = prF64Trunc(b);
    uint64_t limbs[17] = {};
    uint32_t length = numberLimbs(integral, limbs);
    int xSign = x.length == 0 ? 0 : x.negative ? -1 : 1;
    int ySign = length == 0 ? 0 : integral < 0 ? -1 : 1;
    if (xSign != ySign)
        return xSign < ySign ? -1 : 1;
    int order = compareMagnitude(x.limbs, x.length, limbs, length);
    if (xSign < 0)
        order = -order;
    if (order != 0)
        return order;
    // The integral parts are equal, so the fraction decides.
    double fraction = b - integral;
    return fraction > 0 ? -1 : fraction < 0 ? 1 : 0;
}

bool jsBigIntEquals(PrJsValue a, PrJsValue b) {
    if (a.bits == b.bits)
        return true;
    const JsBigInt* x = jsBigIntOf(a);
    const JsBigInt* y = jsBigIntOf(b);
    if (x == nullptr || y == nullptr || x->negative != y->negative || x->length != y->length)
        return false;
    return prMemEquals(jsBigIntLimbs(x), jsBigIntLimbs(y), size_t(x->length) * sizeof(uint64_t));
}

uint32_t jsBigIntHash(PrJsValue bigint) {
    const JsBigInt* cell = jsBigIntOf(bigint);
    if (cell == nullptr)
        return uint32_t(prHashFold(bigint.bits, 0x9e3779b97f4a7c15ull)) | 1;
    uint64_t hash = prHashBytes(jsBigIntLimbs(cell), size_t(cell->length) * sizeof(uint64_t), cell->negative ? 1 : 0);
    return uint32_t(hash) | 1;
}

JsString* PR_NULLABLE jsBigIntToString(JsRealm* realm, PrJsValue bigint, uint32_t radix) {
    JsHeap* heap = realm->heap;
    if (radix == 10 && jsIsInlineBigInt(bigint)) {
        char text[1 + kPrU64TextMaxBytes];
        int64_t value = jsInlineBigIntOf(bigint);
        uint64_t magnitude = value < 0 ? uint64_t(0) - uint64_t(value) : uint64_t(value);
        size_t at = 0;
        if (value < 0)
            text[at++] = '-';
        at += prU64FormatDecimal(magnitude, text + at);
        return jsStringFromText(heap, {text, at});
    }
    Digits digits(bigint);
    Limbs scratch;
    scratch.init(digits.length + 1);
    if (digits.length != 0)
        prMemCopy(scratch.data, digits.limbs, size_t(digits.length) * sizeof(uint64_t));
    PrTextBuffer text = {};
    if (digits.negative)
        prTextBufferAppendChar(&text, '-');
    Steps steps = {.realm = realm, .work = 0};
    bool ok = appendMagnitude(scratch.data, digits.length, radix, &text, &steps);
    scratch.reset();
    if (!ok) {
        prTextBufferReset(&text);
        return nullptr;
    }
    JsString* string = jsStringFromText(heap, prTextBufferView(&text));
    prTextBufferReset(&text);
    return string;
}

double jsBigIntToNumber(PrJsValue bigint) {
    if (jsIsInlineBigInt(bigint))
        return double(jsInlineBigIntOf(bigint));
    Digits digits(bigint);
    double magnitude = magnitudeToNumber(digits.limbs, digits.length);
    return digits.negative ? -magnitude : magnitude;
}

bool jsNumberToBigInt(JsRealm* realm, double number, PrJsValue* out) {
    if (!prF64IsFinite(number) || prF64Trunc(number) != number)
        return jsThrow(realm, PrJsErrorKind_RangeError, "the number is not an integer, which a BigInt must be");
    if (number >= double(kJsInlineBigIntMin) && number <= double(kJsInlineBigIntMax)) {
        *out = jsInlineBigInt(int64_t(number));
        return true;
    }
    uint64_t limbs[17] = {};
    uint32_t length = numberLimbs(number, limbs);
    *out = make(realm->heap, number < 0, limbs, length);
    return true;
}

bool jsStringToBigInt(JsHeap* heap, const JsString* string, PrJsValue* out) {
    return parseStringInteger(heap, jsStringView(string), out);
}

bool jsToBigInt(JsRealm* realm, PrJsValue value, PrJsValue* out) {
    PrJsValue primitive = kJsUndefined;
    if (!jsToPrimitive(realm, value, PrJsPreferredType_Number, &primitive))
        return false;
    if (jsIsBigInt(primitive)) {
        *out = primitive;
        return true;
    }
    if (jsIsBool(primitive)) {
        *out = jsInlineBigInt(primitive.bits == kJsTrueBits ? 1 : 0);
        return true;
    }
    if (const JsString* string = jsStringOf(primitive)) {
        if (!jsStringToBigInt(realm->heap, string, out))
            return jsThrow(realm, PrJsErrorKind_SyntaxError, "the string is not a BigInt");
        return true;
    }
    if (jsIsNumber(primitive))
        return jsThrow(realm, PrJsErrorKind_TypeError, "cannot convert a number to a BigInt, use BigInt() instead");
    return jsThrow(realm, PrJsErrorKind_TypeError, "cannot convert the value to a BigInt");
}

PrJsValue jsBigIntFromDigits(JsHeap* heap, PrStringView digits, uint32_t radix) {
    Limbs limbs;
    parseMagnitude(digits, radix, &limbs);
    return fromLimbs(heap, false, &limbs);
}

double jsBigIntDigitsToNumber(PrStringView digits, uint32_t radix) {
    Limbs limbs;
    parseMagnitude(digits, radix, &limbs);
    double number = magnitudeToNumber(limbs.data, limbs.length);
    limbs.reset();
    return number;
}

void jsBigIntDigitsToDecimal(PrStringView digits, uint32_t radix, PrTextBuffer* out) {
    Limbs limbs;
    parseMagnitude(digits, radix, &limbs);
    Steps steps = {.realm = nullptr, .work = 0};
    appendMagnitude(limbs.data, limbs.length, 10, out, &steps);
    limbs.reset();
}

void jsBigIntInit(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    JsObject* prototype = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    realm->bigIntPrototype = prototype;
    JsObject* constructor = jsNativeCreate(realm, "BigInt", 1, bigIntConstruct);
    constructor->isConstructor = true;
    jsDefineOwn(heap, constructor, jsKeyName(heap->namePrototype), jsCellValue(prototype), 0);
    jsDefineOwn(heap, prototype, jsKeyName(heap->nameConstructor), jsCellValue(constructor), JsPropertyFlag_Hidden);
    jsDefineNamed(realm, realm->global, "BigInt", jsCellValue(constructor), JsPropertyFlag_Hidden);
    JsNativeObject* asIntN = jsNativeCreate(realm, "asIntN", 2, bigIntAsN);
    asIntN->magic = 1;
    jsDefineNamed(realm, constructor, "asIntN", jsCellValue(asIntN), JsPropertyFlag_Hidden);
    jsDefineNamed(realm, constructor, "asUintN", jsCellValue(jsNativeCreate(realm, "asUintN", 2, bigIntAsN)),
        JsPropertyFlag_Hidden);
    jsDefineNamed(realm, prototype, "toString", jsCellValue(jsNativeCreate(realm, "toString", 0, bigIntToString)),
        JsPropertyFlag_Hidden);
    jsDefineNamed(realm, prototype, "toLocaleString",
        jsCellValue(jsNativeCreate(realm, "toLocaleString", 0, bigIntToLocaleString)), JsPropertyFlag_Hidden);
    jsDefineNamed(realm, prototype, "valueOf", jsCellValue(jsNativeCreate(realm, "valueOf", 0, bigIntValueOf)),
        JsPropertyFlag_Hidden);
    jsDefineOwn(heap, prototype, jsWellKnownKey(heap, JsWellKnown_ToStringTag),
        jsCellValue(jsStringFromText(heap, "BigInt")), JsPropertyFlag_Configurable);
}

} // namespace pr_impl
