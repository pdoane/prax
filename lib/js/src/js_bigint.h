// BigInt: arbitrary-precision integers (ecma262/#sec-ecmascript-language-types-bigint-type), their operators and
// conversions, and the BigInt constructor and prototype.
//
// ecma262 - https://tc39.es/ecma262/#sec-bigint-objects

#pragma once

#include "pr/text_buffer.h"

#include "js/src/js_heap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The most bits that a BigInt's magnitude may have. An operator whose result would have more throws a RangeError. Its
// binary text with a sign is as long as the longest string (kPrJsMaxStringLength).
constexpr uint32_t kJsBigIntMaxBits = kPrJsMaxStringLength - 1;

// The binary operators of BigInt (ecma262/#sec-ecmascript-language-types-bigint-type), each of which takes two BigInts.
enum {
    JsBigIntOp_Add,
    JsBigIntOp_Sub,
    JsBigIntOp_Mul,
    JsBigIntOp_Div,
    JsBigIntOp_Mod,
    JsBigIntOp_Exp,
    JsBigIntOp_Shl,
    JsBigIntOp_Shr,
    JsBigIntOp_Ushr,
    JsBigIntOp_BitAnd,
    JsBigIntOp_BitOr,
    JsBigIntOp_BitXor,
};
typedef uint8_t JsBigIntOp;

// The BigInts of 64-bit integers.
PrJsValue jsBigIntFromInt64(JsHeap* heap, int64_t value);
PrJsValue jsBigIntFromUint64(JsHeap* heap, uint64_t value);

// BigInt::asIntN(64, value) and BigInt::asUintN(64, value) of a BigInt, as ToBigInt64 (ecma262/#sec-tobigint64) and
// ToBigUint64 (ecma262/#sec-tobiguint64) give them.
int64_t jsBigIntToInt64(PrJsValue bigint);
uint64_t jsBigIntToUint64(PrJsValue bigint);

// The result of a binary operator on two BigInts. Returns false with an exception pending: a RangeError for a division
// by zero, a negative exponent or a result past kJsBigIntMaxBits, and a TypeError for >>>.
bool jsBigIntBinary(JsRealm* realm, JsBigIntOp op, PrJsValue a, PrJsValue b, PrJsValue* out);

// -a, ~a, a + 1 and a - 1.
PrJsValue jsBigIntNegate(JsHeap* heap, PrJsValue a);
PrJsValue jsBigIntNot(JsHeap* heap, PrJsValue a);
PrJsValue jsBigIntIncrement(JsHeap* heap, PrJsValue a, int64_t step);

// Compares two BigInts: negative if a < b, zero if they are equal, positive if a > b.
int jsBigIntCompare(PrJsValue a, PrJsValue b);

// Compares a BigInt with a number exactly: negative if a < b, zero if equal, positive if a > b, and kJsUnordered if b
// is NaN.
constexpr int kJsUnordered = 2;
int jsBigIntCompareNumber(PrJsValue a, double b);

// Returns true if two BigInts are the same integer.
bool jsBigIntEquals(PrJsValue a, PrJsValue b);

// A hash of a BigInt, the same for equal BigInts.
uint32_t jsBigIntHash(PrJsValue bigint);

// Returns true if a BigInt is zero, which is falsy.
inline bool jsBigIntIsZero(PrJsValue bigint) {
    return bigint.bits == kJsBigIntOffset;
}

// The digits of a BigInt in `radix`, from 2 to 36, with a minus sign if it is negative (ecma262/#sec-numeric-types-
// bigint-tostring).
JsString* PR_NULLABLE jsBigIntToString(JsRealm* realm, PrJsValue bigint, uint32_t radix);

// BigInt::toNumber: the number nearest the BigInt, ties to even.
double jsBigIntToNumber(PrJsValue bigint);

// NumberToBigInt (ecma262/#sec-numbertobigint): the BigInt of an integral number, or a RangeError.
bool jsNumberToBigInt(JsRealm* realm, double number, PrJsValue* out);

// StringToBigInt (ecma262/#sec-stringtobigint): the BigInt that a string spells as a StringIntegerLiteral. Returns
// false if it spells none, which is no error by itself.
bool jsStringToBigInt(JsHeap* heap, const JsString* string, PrJsValue* out);

// ToBigInt (ecma262/#sec-tobigint). Returns false with an exception pending.
bool jsToBigInt(JsRealm* realm, PrJsValue value, PrJsValue* out);

// The BigInt of a literal's digits in `radix`, without its prefix, its separators or its suffix, as the compiler makes
// each BigInt literal (ecma262/#sec-static-semantics-mv).
PrJsValue jsBigIntFromDigits(JsHeap* heap, PrStringView digits, uint32_t radix);

// The number nearest the integer that `digits` spell in `radix`, ties to even, as a literal in a radix other than ten
// has (ecma262/#sec-numericvalue).
double jsBigIntDigitsToNumber(PrStringView digits, uint32_t radix);

// Appends the decimal digits of the integer that `digits` spell in `radix`, as a BigInt literal that names a property
// names it by its decimal string.
void jsBigIntDigitsToDecimal(PrStringView digits, uint32_t radix, PrTextBuffer* out);

// Defines BigInt and its prototype.
void jsBigIntInit(JsRealm* realm);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
