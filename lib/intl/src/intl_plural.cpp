// Plural rules, by CLDR's rules of each locale compiled to programs (tools/gen/gen_intl.py). The operands of a number
// come from its digits as they are formatted (UTS #35, "Plural Operand Meanings").

#include "pr/intl_plural.h"
#include "intl/src/intl_plural.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/text_buffer.h"

#include "intl/src/intl_decimal.h"
#include "intl/src/intl_locale_data.h"
#include "intl/src/intl_number_format.h"
#include "intl/src/intl_plural_data.h"

namespace pr_impl {

// Plural rules: the rules' locale and type, the options that round the numbers, the number format that finds the
// exponent of a notation other than the standard one, and the storage of the rounding.
struct IntlPluralRules {
    PrIntlLocale locale;
    PrIntlPluralType type;
    const IntlPluralRuleSet* set;
    PrIntlNumberFormatOptions options;
    IntlNumberFormat notation;
    IntlRounder rounder;
};

namespace {

constexpr const char* kNames[] = {"zero", "one", "two", "few", "many", "other"};
static_assert(countOf(kNames) == PrIntlPluralCategory_Count);

// The most digits of an operand's value: an integer of more keeps its low digits, which are all that a rule's modulus
// reads, and it can equal no range.
constexpr size_t kOperandDigits = 18;

// The value of an operand, and whether it is an integer of at most kOperandDigits digits, which a range can hold.
struct Operand {
    uint64_t value;
    bool exact;
};

// The operands of a number, by IntlPluralOperand.
struct Operands {
    Operand values[8];
};

// Returns the operand of the `count` ASCII digits at `digits`: their integer, exact where it has at most kOperandDigits
// digits, and otherwise its low kOperandDigits digits, whose remainder by any modulus of the rules is its own.
Operand operandOf(const char* digits, size_t count) {
    while (count > 0 && *digits == '0') {
        ++digits;
        --count;
    }
    Operand out = {0, count <= kOperandDigits};
    if (!out.exact) {
        digits += count - kOperandDigits;
        count = kOperandDigits;
    }
    for (size_t k = 0; k < count; ++k)
        out.value = out.value * 10 + uint64_t(digits[k] - '0');
    return out;
}

// The powers of ten that an operand holds.
constexpr uint64_t kPowersOfTen[kOperandDigits + 1] = {
    1ull, 10ull, 100ull, 1000ull, 10000ull, 100000ull, 1000000ull,
    10000000ull, 100000000ull, 1000000000ull, 10000000000ull, 100000000000ull, 1000000000000ull, 10000000000000ull,
    100000000000000ull, 1000000000000000ull, 10000000000000000ull, 100000000000000000ull, 1000000000000000000ull,
};

// Returns the operand of the `count` ASCII digits at `digits` followed by `zeros` zeros, as operandOf reads their text.
Operand operandOfRun(const char* digits, size_t count, size_t zeros) {
    while (count > 0 && *digits == '0') {
        ++digits;
        --count;
    }
    if (count == 0)
        return Operand{0, true};
    Operand out = {0, count + zeros <= kOperandDigits};
    if (!out.exact) {
        if (zeros >= kOperandDigits)
            return out;
        size_t keep = kOperandDigits - zeros;
        if (count > keep) {
            digits += count - keep;
            count = keep;
        }
    }
    for (size_t k = 0; k < count; ++k)
        out.value = out.value * 10 + uint64_t(digits[k] - '0');
    out.value *= kPowersOfTen[zeros];
    return out;
}

// Returns the operands of a rounded number, as operandsOf reads its text and compact exponent `exponent`: the text
// writes the value's digits, and as many fraction digits as the rounding says, the zeros past the value's own.
Operands operandsOfRounded(const IntlRounded& rounded, int32_t exponent) {
    const IntlDecimal& value = rounded.value;
    int32_t shift = exponent > 0 ? exponent : 0;
    int32_t v = rounded.fractionDigits - shift > 0 ? rounded.fractionDigits - shift : 0;
    Operand i = {0, true};
    Operand f = {0, true};
    Operand t = {0, true};
    int32_t w = 0;
    if (!value.isZero()) {
        const char* digits = value.digits.data;
        int32_t count = int32_t(value.digits.count);
        int32_t power = value.exponent + shift;
        // The value's digits at and above 10^0 are its integer, and those below its fraction.
        int32_t integers = count + power;
        if (power >= 0)
            i = operandOfRun(digits, size_t(count), size_t(power));
        else if (integers > 0)
            i = operandOfRun(digits, size_t(integers), 0);
        if (power < 0) {
            w = -power;
            int32_t first = integers > 0 ? integers : 0;
            PR_ASSERT(v >= w);
            t = operandOfRun(digits + first, size_t(count - first), 0);
            // f is t with the zeros that pad it to v digits, which t's run of digits gives again where that overflows.
            size_t padding = size_t(v - w);
            if (padding <= kOperandDigits && t.exact && t.value < kPowersOfTen[kOperandDigits - padding])
                f = Operand{t.value * kPowersOfTen[padding], true};
            else
                f = operandOfRun(digits + first, size_t(count - first), padding);
        }
    }
    Operands out = {};
    out.values[IntlPluralOperand_N] = i;
    out.values[IntlPluralOperand_I] = i;
    out.values[IntlPluralOperand_V] = {uint64_t(v), true};
    out.values[IntlPluralOperand_W] = {uint64_t(w), true};
    out.values[IntlPluralOperand_F] = f;
    out.values[IntlPluralOperand_T] = t;
    out.values[IntlPluralOperand_C] = {uint64_t(shift), true};
    out.values[IntlPluralOperand_E] = {uint64_t(shift), true};
    return out;
}

// Sets `*out` to the operands of a number rounded in integer arithmetic, as operandsOfRounded gives them, and returns
// whether each fits an operand exactly; otherwise the caller reads them from the digits.
bool operandsOfInteger(const IntlRoundedInteger& rounded, Operands* out) {
    uint64_t i = 0;
    uint64_t t = 0;
    uint64_t f = 0;
    int32_t w = 0;
    int32_t v = rounded.fractionDigits;
    if (rounded.digits != 0) {
        if (rounded.exponent >= 0) {
            if (rounded.exponent > int32_t(kOperandDigits) ||
                    rounded.digits >= kPowersOfTen[kOperandDigits - size_t(rounded.exponent)])
                return false;
            i = rounded.digits * kPowersOfTen[rounded.exponent];
        } else {
            w = -rounded.exponent;
            if (w <= int32_t(kOperandDigits)) {
                i = rounded.digits / kPowersOfTen[w];
                t = rounded.digits % kPowersOfTen[w];
            } else {
                t = rounded.digits;
            }
            // f is t with the zeros that pad it to v digits.
            size_t padding = size_t(v - w);
            if (padding > kOperandDigits || t >= kPowersOfTen[kOperandDigits - padding])
                return false;
            f = t * kPowersOfTen[padding];
        }
    }
    *out = {};
    out->values[IntlPluralOperand_N] = {i, true};
    out->values[IntlPluralOperand_I] = {i, true};
    out->values[IntlPluralOperand_V] = {uint64_t(v), true};
    out->values[IntlPluralOperand_W] = {uint64_t(w), true};
    out->values[IntlPluralOperand_F] = {f, true};
    out->values[IntlPluralOperand_T] = {t, true};
    out->values[IntlPluralOperand_C] = {0, true};
    out->values[IntlPluralOperand_E] = {0, true};
    return true;
}

// Returns the operands of the number written `written` with the compact exponent `exponent`, which are those of the
// number that it stands for, the digits with the decimal separator moved right by the exponent: 1.5 with 6 is 1500000
// (UTS #35, "Plural Operand Meanings", c).
Operands operandsOf(PrStringView written, int32_t exponent) {
    PrTextBuffer expanded = {};
    PrStringView digits = written;
    if (exponent > 0) {
        size_t point = 0;
        while (point < written.size && written.data[point] != '.')
            ++point;
        prTextBufferAppend(&expanded, PrStringView{written.data, point});
        size_t fraction = point < written.size ? written.size - point - 1 : 0;
        size_t moved = fraction < size_t(exponent) ? fraction : size_t(exponent);
        if (moved > 0)
            prTextBufferAppend(&expanded, PrStringView{written.data + point + 1, moved});
        for (size_t k = moved; k < size_t(exponent); ++k)
            prTextBufferAppendChar(&expanded, '0');
        if (moved < fraction) {
            prTextBufferAppendChar(&expanded, '.');
            prTextBufferAppend(&expanded, PrStringView{written.data + point + 1 + moved, fraction - moved});
        }
        digits = prTextBufferView(&expanded);
    }
    size_t at = 0;
    while (at < digits.size && prAsciiIsDigit(digits.data[at]))
        ++at;
    Operand i = operandOf(digits.data, at);
    Operand f = {0, true};
    Operand t = {0, true};
    uint64_t v = 0;
    uint64_t w = 0;
    if (at < digits.size && digits.data[at] == '.') {
        size_t start = ++at;
        size_t end = start;
        while (end < digits.size && prAsciiIsDigit(digits.data[end]))
            ++end;
        size_t significant = end;
        while (significant > start && digits.data[significant - 1] == '0')
            --significant;
        f = operandOf(digits.data + start, end - start);
        t = operandOf(digits.data + start, significant - start);
        v = end - start;
        w = significant - start;
    }
    Operands out = {};
    // n is i where the fraction has no digit but zeros, and no integer otherwise (holds).
    out.values[IntlPluralOperand_N] = i;
    out.values[IntlPluralOperand_I] = i;
    out.values[IntlPluralOperand_V] = {v, true};
    out.values[IntlPluralOperand_W] = {w, true};
    out.values[IntlPluralOperand_F] = f;
    out.values[IntlPluralOperand_T] = t;
    uint64_t e = exponent > 0 ? uint64_t(exponent) : 0;
    out.values[IntlPluralOperand_C] = {e, true};
    out.values[IntlPluralOperand_E] = {e, true};
    prTextBufferReset(&expanded);
    return out;
}

// Runs the program at `at`, and returns whether its condition holds.
bool holds(const Operands& operands, uint32_t at) {
    uint32_t alternatives = kIntlPluralCode[at++];
    bool any = false;
    for (uint32_t a = 0; a < alternatives; ++a) {
        uint32_t relations = kIntlPluralCode[at++];
        bool all = true;
        for (uint32_t r = 0; r < relations; ++r) {
            uint32_t head = kIntlPluralCode[at++];
            uint32_t modulus = kIntlPluralCode[at++];
            uint32_t ranges = head >> 8;
            const Operand& operand = operands.values[head & 0xf];
            bool negated = (head & 0x10) != 0;
            // n with a fraction is no integer, nor is its remainder, so no range holds it. A modulus reads the low
            // digits of an integer, which a large integer keeps, and without one a large integer is in no range.
            bool fractional = (head & 0xf) == IntlPluralOperand_N && operands.values[IntlPluralOperand_W].value != 0;
            bool integer = !fractional && (operand.exact || modulus != 0);
            uint64_t value = modulus != 0 ? operand.value % modulus : operand.value;
            bool inRange = false;
            for (uint32_t k = 0; k < ranges; ++k) {
                uint64_t low = kIntlPluralCode[at + 2 * k];
                uint64_t high = kIntlPluralCode[at + 2 * k + 1];
                inRange = inRange || (integer && value >= low && value <= high);
            }
            at += 2 * ranges;
            all = all && (negated ? !inRange : inRange);
        }
        any = any || all;
    }
    return any;
}

const IntlPluralRuleSet& ruleSet(PrIntlLocale locale, PrIntlPluralType type) {
    PR_ASSERT(locale < kIntlAvailableLocaleCount);
    const IntlPluralLocale& rules = kIntlPluralLocales[kIntlAvailableLocales[locale].data];
    return kIntlPluralRuleSets[type == PrIntlPluralType_Ordinal ? rules.ordinal : rules.cardinal];
}

// Returns the first category of the rules whose condition the operands meet, or Other.
PrIntlPluralCategory categoryOf(const IntlPluralRuleSet& rules, const Operands& operands) {
    for (uint32_t c = 0; c < PrIntlPluralCategory_Other; ++c) {
        if (rules.programs[c] != 0 && holds(operands, rules.programs[c] - 1u))
            return PrIntlPluralCategory(c);
    }
    return PrIntlPluralCategory_Other;
}

// Returns the category of `number` as the rules select it once their options round it, in their notation. A double
// rounds by its shortest digits, and by its exact digits where those cannot say how its exact value rounds.
PrIntlPluralCategory select(IntlPluralRules* rules, const IntlNumberSource& number) {
    if (number.kind != PrIntlNumberKind_Finite)
        return PrIntlPluralCategory_Other;
    // A double of the standard notation rounds in integer arithmetic where it can.
    if (number.number == nullptr && rules->options.notation == PrIntlNotation_Standard) {
        IntlRoundedInteger rounded = {};
        Operands operands = {};
        if (intlDecimalRoundInteger(number.magnitude, 0, number.negative, rules->options.digits, &rounded) &&
                operandsOfInteger(rounded, &operands))
            return categoryOf(*rules->set, operands);
    }
    // A notation writes the number scaled by its exponent, and the rules read the digits written, with the exponent of
    // a compact notation as their operand e.
    int32_t exponent = 0;
    for (bool shortest = number.number == nullptr;; shortest = false) {
        IntlDigits scaled = intlNumberSourceDigits(number, shortest, &rules->rounder);
        bool exact = true;
        if (rules->options.notation != PrIntlNotation_Standard) {
            exponent = intlNumberFormatExponent(rules->notation, scaled, number.negative, &rules->rounder, &exact);
            if (!scaled.isZero())
                scaled.scale(-exponent);
        }
        exact = intlDecimalRoundChecked(scaled, number.negative, rules->options.digits, &rules->rounder) && exact;
        if (exact)
            break;
        PR_ASSERT(shortest);
    }
    const IntlRounded& rounded = rules->rounder.result;
    int32_t operand = rules->options.notation == PrIntlNotation_Compact ? exponent : 0;
    return categoryOf(*rules->set, operandsOfRounded(rounded, operand));
}

} // namespace

bool intlPluralSelectInteger(PrIntlLocale locale, PrIntlPluralType type, const IntlRoundedInteger& rounded,
        PrIntlPluralCategory* out) {
    Operands operands = {};
    if (!operandsOfInteger(rounded, &operands))
        return false;
    *out = categoryOf(ruleSet(locale, type), operands);
    return true;
}

PrIntlPluralCategory intlPluralSelectRounded(PrIntlLocale locale, PrIntlPluralType type, const IntlRounded& rounded,
        int32_t exponent) {
    return categoryOf(ruleSet(locale, type), operandsOfRounded(rounded, exponent));
}

} // namespace pr_impl

using namespace pr_impl;

struct PrIntlPluralRules : IntlPluralRules {};

PrStringView prIntlPluralCategoryName(PrIntlPluralCategory category) {
    PR_ASSERT(category < PrIntlPluralCategory_Count);
    return kNames[category];
}

uint32_t prIntlPluralCategories(PrIntlLocale locale, PrIntlPluralType type, PrIntlPluralCategory* PR_NULLABLE out,
        uint32_t capacity) {
    uint8_t categories = ruleSet(locale, type).categories;
    uint32_t total = 0;
    for (uint32_t c = 0; c < PrIntlPluralCategory_Count; ++c) {
        if ((categories & (1u << c)) == 0)
            continue;
        if (out != nullptr && total < capacity)
            out[total] = PrIntlPluralCategory(c);
        ++total;
    }
    return total;
}

PrIntlPluralCategory prIntlPluralSelect(PrIntlLocale locale, PrIntlPluralType type, PrStringView digits,
        int32_t exponent) {
    return categoryOf(ruleSet(locale, type), operandsOf(digits, exponent));
}

PrIntlPluralRules* prIntlPluralRulesCreate(PrIntlLocale locale, PrIntlPluralType type, const PrIntlNumberFormatOptions* options) {
    PR_ASSERT(locale < kIntlAvailableLocaleCount);
    PrIntlPluralRules* rules = allocZeroed<PrIntlPluralRules>();
    rules->locale = locale;
    rules->type = type;
    rules->set = &ruleSet(locale, type);
    rules->options = *options;
    // The rules read the rounded number's operands, and not its text.
    rules->rounder.withoutText = true;
    if (options->notation != PrIntlNotation_Standard)
        intlNumberFormatInit(&rules->notation, locale, options);
    return rules;
}

void prIntlPluralRulesDestroy(PrIntlPluralRules* PR_NULLABLE rules) {
    if (rules == nullptr)
        return;
    if (rules->options.notation != PrIntlNotation_Standard)
        intlNumberFormatReset(&rules->notation);
    rules->rounder.reset();
    prMemoryFree(rules);
}

PrIntlPluralCategory prIntlPluralRulesSelect(PrIntlPluralRules* rules, const PrIntlNumber* number) {
    return select(rules, intlNumberSourceOf(*number));
}

PrIntlPluralCategory prIntlPluralRulesSelectDouble(PrIntlPluralRules* rules, double value) {
    return select(rules, intlNumberSourceOfDouble(value));
}

PrIntlPluralCategory prIntlPluralSelectRange(PrIntlLocale locale, PrIntlPluralCategory start, PrIntlPluralCategory end) {
    PR_ASSERT(locale < kIntlAvailableLocaleCount);
    PR_ASSERT(start < PrIntlPluralCategory_Count && end < PrIntlPluralCategory_Count);
    const IntlPluralLocale& rules = kIntlPluralLocales[kIntlAvailableLocales[locale].data];
    return PrIntlPluralCategory(kIntlPluralRangeSets[rules.ranges].results[start * PrIntlPluralCategory_Count + end]);
}
