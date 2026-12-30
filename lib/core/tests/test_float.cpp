#include "pr/bit_cast.h"
#include "pr/float.h"
#include "pr/float_convert.h"
#include "pr/string.h"
#include "pr/string_view.h"

#include "tools/harness/test.h"

using namespace pr;

namespace pr_impl {

namespace {

double parse(PrStringView text) {
    return prF64Parse(text.data, text.size);
}

String formatted(double value) {
    char text[kPrF64TextMaxBytes];
    return String(PrStringView(text, prF64Format(value, text)));
}

String significant(double value, uint32_t digits) {
    char text[kPrF64TextMaxBytes];
    return String(PrStringView(text, prF64FormatSignificant(value, digits, text)));
}

String shortestFloat(float value) {
    char text[kPrF64TextMaxBytes];
    return String(PrStringView(text, prF32Format(value, text)));
}

String fixed(double value, uint32_t decimals) {
    char text[kPrF64FixedMaxBytes];
    return String(PrStringView(text, prF64FormatFixed(value, decimals, text)));
}

String padded(double value, uint32_t decimals) {
    char text[kPrF64FixedMaxBytes];
    return String(PrStringView(text, prF64FormatPadded(value, decimals, text)));
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a sign, a fraction and an exponent are each optional") {
    CHECK(parse("0") == 0.0);
    CHECK(parse("1") == 1.0);
    CHECK(parse("1.5") == 1.5);
    CHECK(parse("-3") == -3.0);
    CHECK(parse("+2") == 2.0);
    CHECK(parse(".5") == 0.5);
    CHECK(parse("1e2") == 100.0);
    CHECK(parse("1E+2") == 100.0);
    CHECK(parse("1e-2") == 0.01);
    CHECK(parse("00012.50") == 12.5);
}

TEST_CASE("correctly rounded, not merely close") {
    // Each of these differs by an ulp or more from the product of a significand and a power of ten, so they pass only
    // with a correctly rounding converter.
    CHECK(parse("0.1") == 0.1);
    CHECK(parse("2.2250738585072011e-308") == 2.2250738585072011e-308);
    CHECK(parse("1.7976931348623157e308") == 1.7976931348623157e308);
    CHECK(parse("4.9406564584124654e-324") == 4.9406564584124654e-324);
    CHECK(parse("123456789012345678901234567890") == 123456789012345678901234567890.0);
    CHECK(parse("0.000000000000000000000000001") == 1e-27);
}

TEST_CASE("ties go to even") {
    CHECK(parse("9007199254740993") == 9007199254740992.0);   // 2^53 + 1
    CHECK(parse("1.0000000000000002") == 1.0000000000000002);
}

TEST_CASE("the extremes saturate") {
    CHECK(parse("1e400") > 1e308);          // infinity
    CHECK(parse("1e-400") == 0.0);
    CHECK(parse("-1e-400") == 0.0);
}

TEST_CASE("a formatted value is the shortest text that parses back to it") {
    CHECK(formatted(0.0) == "0");
    CHECK(formatted(-0.0) == "0");
    CHECK(formatted(1.0) == "1");
    CHECK(formatted(-1.5) == "-1.5");
    CHECK(formatted(0.1) == "0.1");
    CHECK(formatted(1.0 / 3.0) == "0.3333333333333333");
    CHECK(parse(formatted(0.1)) == 0.1);
    CHECK(parse(formatted(1e100)) == 1e100);
}

TEST_CASE("an exponent appears outside the places positional notation covers") {
    CHECK(formatted(1e-6) == "0.000001");
    CHECK(formatted(1e-7) == "1e-7");
    CHECK(formatted(1e20) == "100000000000000000000");
    CHECK(formatted(1e21) == "1e+21");
    CHECK(formatted(1.5e22) == "1.5e+22");
}

TEST_CASE("what has no decimal text is named instead") {
    double huge = 1e308 * 10.0;
    CHECK(formatted(huge) == "Infinity");
    CHECK(formatted(-huge) == "-Infinity");
    CHECK(formatted(huge - huge) == "NaN");
}

TEST_CASE("the shortest text holds at the ends of the range and at powers of two") {
    // A power of two's interval is shorter below than above.
    CHECK(formatted(1024.0) == "1024");
    CHECK(formatted(0x1p-1022) == "2.2250738585072014e-308");
    CHECK(formatted(0x1p-1074) == "5e-324");
    CHECK(formatted(0x1p1023) == "8.98846567431158e+307");
    CHECK(formatted(1.7976931348623157e308) == "1.7976931348623157e+308");
    CHECK(formatted(2.2250738585072009e-308) == "2.225073858507201e-308");
    // Trailing zeros are removed past a multiple of 10^8.
    CHECK(formatted(1e15) == "1000000000000000");
    CHECK(formatted(1234.5) == "1234.5");
    CHECK(formatted(9007199254740993.0) == "9007199254740992");
}

TEST_CASE("a float formats as the shortest text that parses back to it") {
    CHECK(shortestFloat(1.57f) == "1.57");
    CHECK(shortestFloat(1.27f) == "1.27");
    CHECK(shortestFloat(0.1f) == "0.1");
    CHECK(shortestFloat(16777216.0f) == "16777216");
    CHECK(shortestFloat(3.4028235e38f) == "3.4028235e+38");
    CHECK(shortestFloat(1e-45f) == "1e-45");
    CHECK(shortestFloat(-0.0f) == "0");
    CHECK(shortestFloat(0x1p-126f) == "1.1754944e-38");
}

TEST_CASE("a float's text read as a double rounds back to it") {
    // The one float whose shortest text, held as a double, lies past the midpoint to its neighbor.
    float value = 7.0385307e-26f;
    CHECK(shortestFloat(value) == "7.0385307e-26");
    CHECK(shortestFloat(-value) == "-7.0385307e-26");
    String text = shortestFloat(value);
    CHECK(float(parse(text)) == value);
}

TEST_CASE("rounded digits are exact, and ties go to even") {
    char digits[kPrF64MaxExactDigits + 1];
    PrF64Digits d{};
    auto text = [&] { return String(PrStringView(digits, d.count)); };

    // 0.125, 0.375, 2.5 and 3.5 are exact, so they are ties, which go to the even digit.
    d = prF64SignificantDigits(0.125, 2, PrF64Rounding_TiesToEven, digits, sizeof(digits));
    CHECK(text() == "12");
    CHECK(d.exponent == 0);
    d = prF64SignificantDigits(0.375, 2, PrF64Rounding_TiesToEven, digits, sizeof(digits));
    CHECK(text() == "38");
    d = prF64FixedDigits(2.5, 0, PrF64Rounding_TiesToEven, digits, sizeof(digits));
    CHECK(text() == "2");
    CHECK(d.exponent == 1);
    d = prF64FixedDigits(3.5, 0, PrF64Rounding_TiesToEven, digits, sizeof(digits));
    CHECK(text() == "4");

    // A tie away rounds each of them to the greater magnitude, as ECMAScript's toFixed does.
    d = prF64SignificantDigits(0.125, 2, PrF64Rounding_TiesAway, digits, sizeof(digits));
    CHECK(text() == "13");
    d = prF64FixedDigits(2.5, 0, PrF64Rounding_TiesAway, digits, sizeof(digits));
    CHECK(text() == "3");
    d = prF64FixedDigits(0.5, 0, PrF64Rounding_TiesAway, digits, sizeof(digits));
    CHECK(text() == "1");
    CHECK(d.exponent == 1);
    d = prF64FixedDigits(0.5, 0, PrF64Rounding_TiesToEven, digits, sizeof(digits));
    CHECK(d.count == 0);

    // 0.15 is a little below its decimal, so it rounds down, which no tie rule decides.
    d = prF64SignificantDigits(0.15, 1, PrF64Rounding_TiesToEven, digits, sizeof(digits));
    CHECK(text() == "1");

    // A carry out of every digit raises the exponent.
    d = prF64SignificantDigits(9.96, 2, PrF64Rounding_TiesToEven, digits, sizeof(digits));
    CHECK(text() == "10");
    CHECK(d.exponent == 2);

    // A value below half of the place rounds away.
    d = prF64FixedDigits(0.0004, 3, PrF64Rounding_TiesToEven, digits, sizeof(digits));
    CHECK(d.count == 0);

    // Exact expansions, past the 17 digits that tell a double apart: one inside the table's exact range of powers, and
    // others outside it.
    d = prF64SignificantDigits(0.1, 25, PrF64Rounding_TiesToEven, digits, sizeof(digits));
    CHECK(text() == "1000000000000000055511151");
    CHECK(d.exponent == 0);
    d = prF64SignificantDigits(1e300, 19, PrF64Rounding_TiesToEven, digits, sizeof(digits));
    CHECK(text() == "1000000000000000053");
    CHECK(d.exponent == 301);
    d = prF64FixedDigits(0x1p-1074, 330, PrF64Rounding_TiesToEven, digits, sizeof(digits));
    CHECK(text() == "4940656");

    // The exact expansion ends at its last digit that is not a zero.
    d = prF64ExactDigits(0.1, digits, sizeof(digits));
    CHECK(text() == "1000000000000000055511151231257827021181583404541015625");
    CHECK(d.exponent == 0);
    d = prF64ExactDigits(1234500, digits, sizeof(digits));
    CHECK(text() == "12345");
    CHECK(d.exponent == 7);
    d = prF64ExactDigits(1234.5, digits, sizeof(digits));
    CHECK(text() == "12345");
    CHECK(d.exponent == 4);
    d = prF64ExactDigits(0.5, digits, sizeof(digits));
    CHECK(text() == "5");
    CHECK(d.exponent == 0);
    d = prF64ExactDigits(0x1p-20, digits, sizeof(digits));
    CHECK(text() == "95367431640625");
    CHECK(d.exponent == -6);
    d = prF64ExactDigits(0x1p63, digits, sizeof(digits));
    CHECK(text() == "9223372036854775808");
    CHECK(d.exponent == 19);
    d = prF64ExactDigits(0x1p-1074, digits, sizeof(digits));
    CHECK(d.count == 751);
    CHECK(d.exponent == -323);
    d = prF64ExactDigits(1e300, digits, sizeof(digits));
    CHECK(d.count == 300);
    d = prF64ExactDigits(0x1.fffffffffffffp+1023, digits, sizeof(digits));
    CHECK(text() == "179769313486231570814527423731704356798070567525844996598917476803157260780028538760589558632766878171540458953514382464234321326889464182768467546703537516986049910576551282076245490090389328944075868508455133942304583236903222948165808559332123348274797826204144723168738177180919299881250404026184124858368");
    CHECK(d.exponent == 309);
    // The longest expansion, the greatest subnormal's.
    d = prF64ExactDigits(0x0.fffffffffffffp-1022, digits, sizeof(digits));
    CHECK(d.count == 767);
    CHECK(d.exponent == -307);
    d = prF64ExactDigits(12345.67, digits, sizeof(digits));
    CHECK(text() == "12345670000000000072759576141834259033203125");
    CHECK(d.exponent == 5);
}

TEST_CASE("a value's exact digits are its significant digits of that count") {
    // Random finite values across every exponent, checked against the digit generation of prF64SignificantDigits, which
    // divides big integers rather than printing one.
    uint64_t state = 0x9e3779b97f4a7c15ull;
    char exact[kPrF64MaxExactDigits + 1];
    char significant[kPrF64MaxExactDigits + 1];
    for (uint32_t i = 0; i < 4000; ++i) {
        state += 0x9e3779b97f4a7c15ull;
        uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        z ^= z >> 31;
        double value = bitCast<double>(z & 0x7fefffffffffffffull);
        if (value == 0)
            continue;
        PrF64Digits a = prF64ExactDigits(value, exact, sizeof(exact));
        PrF64Digits b =
            prF64SignificantDigits(value, a.count, PrF64Rounding_TiesToEven, significant, sizeof(significant));
        REQUIRE(a.count == b.count);
        CHECK(a.exponent == b.exponent);
        CHECK(String(PrStringView(exact, a.count)) == String(PrStringView(significant, b.count)));
    }
}

TEST_CASE("a value to a number of significant digits rounds half away from zero") {
    CHECK(significant(73.33859777674978, 6) == "73.3386");
    CHECK(significant(-0.08000000000000002, 6) == "-0.08");
    CHECK(significant(0.1234565, 6) == "0.123457");
    CHECK(significant(-0.1234565, 6) == "-0.123457");
    CHECK(significant(999999.5, 6) == "1000000");
    CHECK(significant(1234567, 6) == "1234570");
    CHECK(significant(1.0 / 3.0, 6) == "0.333333");
    CHECK(significant(0.5, 6) == "0.5");
    CHECK(significant(-0.0, 6) == "0");
    CHECK(significant(1e-7 / 3.0, 6) == "3.33333e-8");
}

TEST_CASE("a value to a number of places is positional, rounds half away from zero and drops trailing zeros") {
    CHECK(fixed(0.12345, 4) == "0.1235");
    CHECK(fixed(-0.12345, 4) == "-0.1235");
    CHECK(fixed(2.5, 0) == "3");
    CHECK(fixed(1.5, 2) == "1.5");
    CHECK(fixed(0.00001, 4) == "0");
    CHECK(fixed(-0.00004, 4) == "0");
    CHECK(fixed(0.00005, 4) == "0.0001");
    CHECK(fixed(0.0105, 2) == "0.01");
    CHECK(fixed(9.99996, 4) == "10");
    CHECK(fixed(1e20, 4) == "100000000000000000000");
    CHECK(fixed(123456.789, 1) == "123456.8");
    CHECK(fixed(1e-30, 17) == "0");
    CHECK(fixed(0.0, 3) == "0");
    CHECK(fixed(-0.0, 3) == "0");
    CHECK(fixed(-999999999999999999999.0 / 10, 0) == "-100000000000000000000");
}

TEST_CASE("the next value toward another, and the error function") {
    CHECK(prF32NextAfter(0.5f, 0.0f) == 0x1.fffffep-2f);
    CHECK(prF32NextAfter(1.0f, 1.0f) == 1.0f);
    CHECK(prF64NextAfter(1.0, 2.0) == 0x1.0000000000001p0);
    CHECK(prF64Erf(0.0) == 0.0);
    CHECK(prF64Erf(1.0) == doctest::Approx(0.8427007929497149));
}

TEST_CASE("a value at a fraction of a range is a multiple of its step past the minimum, if it has one") {
    CHECK(prF64RangeAt(0.5, 10, 20, 0) == 15);
    // A maximum below the minimum is the minimum.
    CHECK(prF64RangeAt(0.5, 10, 5, 0) == 10);
    // A step picks one of the multiples in the range, and a last step within a thousandth of it reaches the maximum.
    CHECK(prF64RangeAt(0.5, 0, 10, 3) == 6);
    CHECK(prF64RangeAt(0.99, 0, 10, 3) == 9);
    CHECK(prF64RangeAt(0.99, 0, 1, 0.1) == 1);
    // A step that is not positive is ignored, and an infinite one gives the minimum.
    CHECK(prF64RangeAt(0.5, 10, 20, -1) == 15);
    CHECK(prF64RangeAt(0.5, 10, 20, kPrF64Infinity) == 10);
    CHECK(prF64IsNan(prF64RangeAt(0.5, 10, kPrF64Nan, 0)));
    CHECK(prF64IsNan(prF64RangeAt(0.5, 0, kPrF64Infinity, 0)));
    CHECK(prF64RangeAt(0.5, -kPrF64Infinity, 0, 0) == -kPrF64Infinity);
}

TEST_CASE("a padded format writes every place that it is asked for") {
    CHECK(padded(0, 0) == "0");
    CHECK(padded(0, 2) == "0.00");
    CHECK(padded(1.5, 2) == "1.50");
    CHECK(padded(3, 2) == "3.00");
    CHECK(padded(-12.345, 1) == "-12.3");
    CHECK(padded(0.05, 3) == "0.050");
    CHECK(padded(999.996, 2) == "1000.00");
    CHECK(padded(-0.001, 2) == "0.00");
    CHECK(padded(0.1, 12) == "0.100000000000");
    CHECK(padded(12e19, 1) == "120000000000000000000.0");
}

TEST_CASE("a padded format rounds as the fixed format does") {
    CHECK(padded(0.125, 2) == "0.13");
    CHECK(padded(-2.5, 0) == "-3");
    CHECK(padded(1.005, 2) == "1.01");
    CHECK(padded(1099511627776.25, 1) == "1099511627776.3");
    for (uint32_t i = 0; i < 20000; ++i) {
        double value = double(i) * 0.005 - 31;
        for (uint32_t decimals = 0; decimals < 4; ++decimals) {
            String expected = fixed(value, decimals);
            String text = padded(value, decimals);
            CHECK(parse(text) == parse(expected));
            CHECK(PrStringView(text).size >= PrStringView(expected).size);
        }
    }
}
