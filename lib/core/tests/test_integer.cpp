#include "pr/integer.h"
#include "pr/string.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

String formatted(uint64_t value, uint32_t radix = 10) {
    char text[kPrU64TextMaxBytes];
    return String(PrStringView(text, prU64Format(value, text, radix)));
}

String repeated(char c, uint32_t count) {
    String out("");
    out.append(count, c);
    return out;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an unsigned integer is its digits, most significant first") {
    CHECK(formatted(0) == "0");
    CHECK(formatted(7) == "7");
    CHECK(formatted(1234567890) == "1234567890");
    CHECK(formatted(0xffffffffffffffffull) == "18446744073709551615");
}

TEST_CASE("a digit above nine is a lowercase letter") {
    CHECK(formatted(255, 16) == "ff");
    CHECK(formatted(0x2603, 16) == "2603");
    CHECK(formatted(5, 2) == "101");
    CHECK(formatted(35, 36) == "z");
}

TEST_CASE("a prefix parse reads the digits a text starts with, and says how many") {
    uint64_t value = 99;
    CHECK(prU64ParsePrefix("12px", 4, &value, 10) == 2);
    CHECK(value == 12);
    CHECK(prU64ParsePrefix("ffz", 3, &value, 16) == 2);
    CHECK(value == 255);
    CHECK(prU64ParsePrefix("x1", 2, &value, 10) == 0);
    CHECK(value == 255);
    CHECK(prU64ParsePrefix("99999999999999999999999", 23, &value, 10) == 23);
    CHECK(value == UINT64_MAX);
}

TEST_CASE("a signed parse reads a sign before the digits, and saturates to the range of int64_t") {
    int64_t value = 7;
    CHECK(prI64Parse("-500", 4, &value, 10));
    CHECK(value == -500);
    CHECK(prI64Parse("+12", 3, &value, 10));
    CHECK(value == 12);
    CHECK(prI64Parse("-ff", 3, &value, 16));
    CHECK(value == -255);
    CHECK(prI64Parse("-9223372036854775808", 20, &value, 10));
    CHECK(value == INT64_MIN);
    CHECK(prI64Parse("-99999999999999999999", 21, &value, 10));
    CHECK(value == INT64_MIN);
    CHECK(prI64Parse("9999999999999999999", 19, &value, 10));
    CHECK(value == INT64_MAX);
    value = 7;
    CHECK(!prI64Parse("-", 1, &value, 10));
    CHECK(!prI64Parse("--1", 3, &value, 10));
    CHECK(!prI64Parse("1-", 2, &value, 10));
    CHECK(value == 7);
    CHECK(prI64ParsePrefix("-12px", 5, &value, 10) == 3);
    CHECK(value == -12);
    CHECK(prI64ParsePrefix("-px", 3, &value, 10) == 0);
    CHECK(value == -12);
}

TEST_CASE("every count of decimal digits writes whole, at each power of ten and below it") {
    uint64_t power = 1;
    for (uint32_t digits = 1; digits <= 20; ++digits) {
        String expected = repeated('1', 1);
        expected.append(digits - 1, '0');
        CHECK(formatted(power) == expected);
        CHECK(prU64DecimalDigits(power) == digits);
        if (digits > 1) {
            CHECK(formatted(power - 1) == repeated('9', digits - 1));
            CHECK(prU64DecimalDigits(power - 1) == digits - 1);
        }
        if (digits < 20)
            power *= 10;
    }
    CHECK(prU64DecimalDigits(0) == 1);
    CHECK(prU64DecimalDigits(UINT64_MAX) == 20);
    CHECK(prU64Pow10(0) == 1);
    CHECK(prU64Pow10(kPrU64MaxPow10) == 10000000000000000000ull);
}

TEST_CASE("a power of two radix writes its digits from the bits") {
    CHECK(formatted(0, 16) == "0");
    CHECK(formatted(UINT64_MAX, 16) == "ffffffffffffffff");
    CHECK(formatted(UINT64_MAX, 2) == repeated('1', 64));
    CHECK(formatted(UINT64_MAX, 8) == "1777777777777777777777");
    CHECK(formatted(8, 8) == "10");
    CHECK(formatted(UINT64_MAX, 36) == "3w5e11264sgsf");
    CHECK(prU64HighestBit(1) == 0);
    CHECK(prU64HighestBit(UINT64_MAX) == 63);
}

TEST_CASE("a parse saturates past the largest value, and reads letters of either case") {
    uint64_t value = 0;
    CHECK(prU64Parse("18446744073709551615", 20, &value, 10));
    CHECK(value == UINT64_MAX);
    CHECK(prU64Parse("18446744073709551614", 20, &value, 10));
    CHECK(value == UINT64_MAX - 1);
    CHECK(prU64Parse("18446744073709551616", 20, &value, 10));
    CHECK(value == UINT64_MAX);
    CHECK(prU64Parse("000000000000000000000000000042", 30, &value, 10));
    CHECK(value == 42);
    CHECK(prU64Parse("FfFf", 4, &value, 16));
    CHECK(value == 0xffff);
    CHECK(prU64Parse("Zz", 2, &value, 36));
    CHECK(value == 35 * 36 + 35);
    CHECK_FALSE(prU64Parse("12a", 3, &value, 10));
    CHECK_FALSE(prU64Parse("", 0, &value, 10));
}

TEST_CASE("a power of two has one bit set, and its lowest bit is the number of zeros below it") {
    CHECK(prU64IsPowerOfTwo(1));
    CHECK(prU64IsPowerOfTwo(uint64_t(1) << 63));
    CHECK_FALSE(prU64IsPowerOfTwo(0));
    CHECK_FALSE(prU64IsPowerOfTwo(6));
    CHECK(prU64LowestBit(1) == 0);
    CHECK(prU64LowestBit(40) == 3);
}

TEST_CASE("a 128-bit integer divides by a 64-bit divisor above its high half") {
    uint64_t remainder = 0;
    CHECK(prU64Div128(0, 7, 2, &remainder) == 3);
    CHECK(remainder == 1);
    CHECK(prU64Div128(1, 0, 10000000000000000000ull, &remainder) == 1);
    CHECK(remainder == 8446744073709551616ull);
    CHECK(prU64Div128(~0ull - 1, ~0ull, ~0ull, &remainder) == ~0ull);
    CHECK(remainder == ~0ull - 1);
#if defined(__SIZEOF_INT128__)
    // Random operands against the compiler's 128-bit division, across divisor widths, as the estimate's corrections
    // depend on them.
    uint64_t state = 0x243f6a8885a308d3ull;
    auto next = [&] {
        state += 0x9e3779b97f4a7c15ull;
        uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    };
    for (uint32_t i = 0; i < 100000; ++i) {
        uint64_t divisor = next() >> (i % 64);
        if (divisor == 0)
            divisor = 1;
        uint64_t high = next() % divisor;
        uint64_t low = next();
        unsigned __int128 n = (unsigned __int128)high << 64 | low;
        uint64_t q = prU64Div128(high, low, divisor, &remainder);
        REQUIRE(q == uint64_t(n / divisor));
        REQUIRE(remainder == uint64_t(n % divisor));
    }
#endif
}
