// Number formats: a number written in its layers, and ranges, which share the layers that their ends write alike
// (ECMA-402 #sec-partitionnumberpattern, ECMA-402 #sec-partitionnumberrangepattern).
//
// ECMA-402 - https://tc39.es/ecma402/

#include "intl/src/intl_number_format.h"

#include "pr/assert.h"
#include "pr/search.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/utf8.h"

#include "intl/src/intl_locale_data.h"
#include "intl/src/intl_plural.h"

namespace pr_impl {

namespace {

// The layers of a formatted number, from the outside in on each side of its digits.
enum {
    Layer_OuterPrefix,
    Layer_MiddlePrefix,
    Layer_InnerPrefix,
    Layer_Number,
    Layer_InnerSuffix,
    Layer_MiddleSuffix,
    Layer_OuterSuffix,
    Layer_Count,
};
typedef uint8_t Layer;

static_assert(Layer_Count == kIntlNumberLayerCount);

struct Layers {
    PrIntlFormatted parts[Layer_Count];

    void reset() {
        for (PrIntlFormatted& part : parts)
            prIntlFormattedReset(&part);
    }
};

// The affix tokens of a pattern (tools/gen/gen_intl.py).
enum {
    Affix_Minus = 1,
    Affix_Plus = 2,
    Affix_Percent = 3,
    Affix_PerMille = 4,
    Affix_Currency = 5,
};
typedef char Affix;

// The sign that a number is written with (ECMA-402 #sec-getnumberformatpattern).
enum {
    Sign_None,
    Sign_Minus,
    Sign_Plus,
};
typedef uint8_t Sign;

Sign signOf(PrIntlSignDisplay display, bool negative, bool zero, bool nan) {
    switch (display) {
        case PrIntlSignDisplay_Never: return Sign_None;
        case PrIntlSignDisplay_Always: return negative && !nan ? Sign_Minus : Sign_Plus;
        case PrIntlSignDisplay_ExceptZero:
            if (nan || zero)
                return Sign_None;
            return negative ? Sign_Minus : Sign_Plus;
        case PrIntlSignDisplay_Negative: return negative && !zero && !nan ? Sign_Minus : Sign_None;
        default: return negative && !nan ? Sign_Minus : Sign_None;
    }
}

PrStringView symbolOf(const IntlNumberFormat& format, IntlNumberSymbol symbol) {
    return intlNumberText(format.symbols->symbols[symbol]);
}

// Appends the ASCII digits of `text` in the format's digits as a part of `kind`.
void appendDigits(PrIntlFormatted* out, PrIntlPartKind kind, Span<const char> text, PrNumberingSystem numbering) {
    PrTextBuffer digits = {};
    for (char c : text) {
        uint32_t codePoint = kIntlNumberingDigits[numbering][c - '0'];
        prTextBufferAppendCodePoint(&digits, codePoint != 0 ? codePoint : uint32_t(c));
    }
    prIntlFormattedAppend(out, kind, prTextBufferView(&digits));
    prTextBufferReset(&digits);
}

// Returns true if an affix places the minus sign.
bool hasMinus(PrStringView affix) {
    for (char c : affix) {
        if (c == Affix_Minus)
            return true;
    }
    return false;
}

// Appends an affix of a pattern, with its symbols, as parts. A minus token writes the number's sign, after the
// approximately sign where `approximately` is set. `prefix` says which side of the number the affix is on, which a
// currency's spacing reads.
void appendAffix(PrIntlFormatted* out, const IntlNumberFormat& format, PrStringView affix, Sign sign,
        bool approximately, bool prefix) {
    size_t literal = 0;
    for (size_t i = 0; i <= affix.size; ++i) {
        char c = i < affix.size ? affix.data[i] : 0;
        if (i < affix.size && (c < Affix_Minus || c > Affix_Currency))
            continue;
        prIntlFormattedAppend(out, PrIntlPartKind_Literal, prStringSlice(affix, literal, i - literal));
        literal = i + 1;
        if (i == affix.size)
            break;
        switch (c) {
            case Affix_Minus:
                if (approximately)
                    prIntlFormattedAppend(out, PrIntlPartKind_ApproximatelySign,
                        symbolOf(format, IntlNumberSymbol_ApproximatelySign));
                if (sign == Sign_Minus)
                    prIntlFormattedAppend(out, PrIntlPartKind_MinusSign, symbolOf(format, IntlNumberSymbol_MinusSign));
                else if (sign == Sign_Plus)
                    prIntlFormattedAppend(out, PrIntlPartKind_PlusSign, symbolOf(format, IntlNumberSymbol_PlusSign));
                break;
            case Affix_Plus:
                prIntlFormattedAppend(out, PrIntlPartKind_PlusSign, symbolOf(format, IntlNumberSymbol_PlusSign));
                break;
            case Affix_Percent:
                prIntlFormattedAppend(out, PrIntlPartKind_PercentSign, symbolOf(format, IntlNumberSymbol_PercentSign));
                break;
            case Affix_PerMille:
                prIntlFormattedAppend(out, PrIntlPartKind_Literal, symbolOf(format, IntlNumberSymbol_PerMille));
                break;
            default: {
                bool last = i + 1 == affix.size;
                bool first = i == 0;
                if (!prefix && first && format.spaceBeforeCurrency)
                    prIntlFormattedAppend(out, PrIntlPartKind_Literal, " ");
                prIntlFormattedAppend(out, PrIntlPartKind_Currency, prRawStringView(&format.currency));
                if (prefix && last && format.spaceAfterCurrency)
                    prIntlFormattedAppend(out, PrIntlPartKind_Literal, " ");
                break;
            }
        }
    }
}

// Returns the size of the space at the start of `text` that sets a word apart from its number, or zero.
size_t spaceAt(PrStringView text) {
    uint32_t codePoint = 0;
    size_t size = prWtf8Decode(text, 0, &codePoint);
    bool space = codePoint == ' ' || codePoint == 0xa0 || codePoint == 0x202f || codePoint == 0x2009;
    return size > 0 && space ? size : 0;
}

// Appends a run of text around a number: the spaces at its ends as literals, and what they hold, its spaces among it,
// as one part of `kind`, such as the unit "kilometers per hour".
void appendRun(PrIntlFormatted* out, PrStringView text, PrIntlPartKind kind) {
    size_t first = 0;
    while (first < text.size && spaceAt(prStringFrom(text, first)) > 0)
        first += spaceAt(prStringFrom(text, first));
    size_t last = first;
    for (size_t at = first; at < text.size;) {
        size_t space = spaceAt(prStringFrom(text, at));
        if (space == 0) {
            ++at;
            last = at;
        } else {
            at += space;
        }
    }
    prIntlFormattedAppend(out, PrIntlPartKind_Literal, prStringSlice(text, 0, first));
    prIntlFormattedAppend(out, kind, prStringSlice(text, first, last - first));
    prIntlFormattedAppend(out, PrIntlPartKind_Literal, prStringFrom(text, last));
}

// Appends text around a number, as runs of `kind` (appendRun) on each side of a currency token, which writes the
// format's currency.
void appendWords(PrIntlFormatted* out, const IntlNumberFormat& format, PrStringView text, PrIntlPartKind kind) {
    size_t start = 0;
    for (size_t at = 0; at <= text.size; ++at) {
        if (at < text.size && text.data[at] != Affix_Currency)
            continue;
        appendRun(out, prStringSlice(text, start, at - start), kind);
        if (at < text.size)
            prIntlFormattedAppend(out, PrIntlPartKind_Currency, prRawStringView(&format.currency));
        start = at + 1;
    }
}

// Appends the integer digits of `integer`, grouped as the pattern and the grouping strategy say.
void appendInteger(PrIntlFormatted* out, const IntlNumberFormat& format, Span<const char> integer) {
    uint32_t primary = format.pattern->primaryGroup;
    uint32_t secondary = format.pattern->secondaryGroup != 0 ? format.pattern->secondaryGroup : primary;
    PrIntlGrouping grouping = format.options.grouping;
    uint32_t least = 1;
    if (grouping == PrIntlGrouping_Auto)
        least = format.minimumGrouping;
    else if (grouping == PrIntlGrouping_Min2)
        least = 2;
    bool grouped = grouping != PrIntlGrouping_Never && primary > 0 && integer.count() >= primary + least;
    if (!grouped) {
        appendDigits(out, PrIntlPartKind_Integer, integer, format.numbering);
        return;
    }
    // The groups from the left: the first holds what is left over once the others take their sizes.
    uint32_t rest = integer.count() - primary;
    uint32_t first = rest % secondary == 0 ? secondary : rest % secondary;
    uint32_t at = 0;
    uint32_t size = first;
    while (at < integer.count()) {
        appendDigits(out, PrIntlPartKind_Integer, Span<const char>(integer.data() + at, size), format.numbering);
        at += size;
        if (at < integer.count())
            prIntlFormattedAppend(out, PrIntlPartKind_Group, symbolOf(format, IntlNumberSymbol_Group));
        size = at + primary == integer.count() ? primary : secondary;
    }
}

// Appends the exponent of scientific notation: its separator, its sign and its digits.
void appendExponent(PrIntlFormatted* out, const IntlNumberFormat& format, int32_t exponent) {
    prIntlFormattedAppend(out, PrIntlPartKind_ExponentSeparator, symbolOf(format, IntlNumberSymbol_Exponential));
    if (exponent < 0)
        prIntlFormattedAppend(out, PrIntlPartKind_ExponentMinusSign, symbolOf(format, IntlNumberSymbol_MinusSign));
    char text[16];
    uint32_t size = 0;
    uint32_t magnitude = uint32_t(exponent < 0 ? -int64_t(exponent) : exponent);
    do {
        text[size++] = char('0' + magnitude % 10);
        magnitude /= 10;
    } while (magnitude > 0);
    while (size < format.pattern->exponentDigits && size < sizeof(text))
        text[size++] = '0';
    for (uint32_t i = 0; i < size / 2; ++i) {
        char swap = text[i];
        text[i] = text[size - 1 - i];
        text[size - 1 - i] = swap;
    }
    appendDigits(out, PrIntlPartKind_ExponentInteger, Span<const char>(text, size), format.numbering);
}

// Writes `number` in the layers `layers`, each empty, with the approximately sign where `approximately` is set.
void render(IntlNumberFormat& format, const IntlNumberSource& number, bool approximately,
        PrIntlFormatted layers[Layer_Count]) {
    bool nan = number.kind == PrIntlNumberKind_Nan;
    bool zero = number.kind == PrIntlNumberKind_Finite;
    int32_t exponent = 0;
    // The rounded number's digits, `.` its decimal separator, which the format's rounder holds.
    IntlRounder& rounder = format.rounder;
    Span<const char> digits;
    const IntlCompactPattern* compact = nullptr;
    PrIntlPluralCategory category = PrIntlPluralCategory_Other;
    IntlRoundedInteger integer = {};
    if (number.kind == PrIntlNumberKind_Finite && number.number == nullptr &&
            format.options.notation == PrIntlNotation_Standard &&
            intlDecimalRoundInteger(number.magnitude, format.percent ? 2 : 0, number.negative, format.options.digits,
                &integer)) {
        // A double of the standard notation rounds in integer arithmetic where it can, as plural rules round it.
        intlRoundedIntegerText(integer, format.options.digits.minimumIntegerDigits, &rounder.result.text);
        zero = integer.digits == 0;
        digits = rounder.result.text.span();
        if (!intlPluralSelectInteger(format.locale, PrIntlPluralType_Cardinal, integer, &category))
            category = prIntlPluralSelect(format.locale, PrIntlPluralType_Cardinal,
                PrStringView{digits.data(), digits.count()}, 0);
    } else if (number.kind == PrIntlNumberKind_Finite) {
        // A double rounds by its shortest digits, and by its exact digits where those cannot say how its exact value
        // rounds.
        for (bool shortest = number.number == nullptr;; shortest = false) {
            IntlDigits x = intlNumberSourceDigits(number, shortest, &rounder);
            if (format.percent && !x.isZero())
                x.scale(2);
            bool exact = true;
            exponent = 0;
            if (format.options.notation != PrIntlNotation_Standard)
                exponent = intlNumberFormatExponent(format, x, number.negative, &rounder, &exact);
            if (!x.isZero())
                x.scale(-exponent);
            exact = intlDecimalRoundChecked(x, number.negative, format.options.digits, &rounder) && exact;
            if (exact)
                break;
            PR_ASSERT(shortest);
        }
        const IntlRounded& result = rounder.result;
        zero = result.value.isZero();
        digits = result.text.span();
        PrStringView text{digits.data(), digits.count()};
        bool compactNotation = format.options.notation == PrIntlNotation_Compact;
        category = intlPluralSelectRounded(format.locale, PrIntlPluralType_Cardinal, result, compactNotation ? exponent : 0);
        if (compactNotation && !zero) {
            compact = intlCompactPattern(*format.compact, result.value.leading() + exponent, category);
            if (compact != nullptr && compact->zeros == 0)
                compact = nullptr;
        }
    }

    Sign sign = signOf(format.options.signDisplay, number.negative, zero, nan);
    // A sign other than the minus takes the place of the negative pattern's minus. A negative pattern without one, such
    // as accounting's parentheses, writes only negative numbers, and the other signs go before the positive pattern.
    PrStringView negativePrefix = intlNumberText(format.pattern->negativePrefix);
    PrStringView negativeSuffix = intlNumberText(format.pattern->negativeSuffix);
    bool minusToken = hasMinus(negativePrefix) || hasMinus(negativeSuffix);
    bool marked = approximately || sign == Sign_Plus;
    bool negative = sign == Sign_Minus || (marked && minusToken);
    PrStringView prefix = negative ? negativePrefix : intlNumberText(format.pattern->prefix);
    PrStringView suffix = negative ? negativeSuffix : intlNumberText(format.pattern->suffix);
    if (!minusToken && marked) {
        PrIntlFormatted& middle = layers[Layer_MiddlePrefix];
        if (approximately)
            prIntlFormattedAppend(&middle, PrIntlPartKind_ApproximatelySign,
                symbolOf(format, IntlNumberSymbol_ApproximatelySign));
        if (sign == Sign_Plus && !negative)
            prIntlFormattedAppend(&middle, PrIntlPartKind_PlusSign, symbolOf(format, IntlNumberSymbol_PlusSign));
    }
    appendAffix(&layers[Layer_MiddlePrefix], format, prefix, sign, approximately, true);
    appendAffix(&layers[Layer_MiddleSuffix], format, suffix, sign, approximately, false);
    if (compact != nullptr) {
        appendWords(&layers[Layer_InnerPrefix], format, intlNumberText(compact->prefix), PrIntlPartKind_Compact);
        appendWords(&layers[Layer_InnerSuffix], format, intlNumberText(compact->suffix), PrIntlPartKind_Compact);
    }
    PrIntlFormatted& body = layers[Layer_Number];
    if (nan) {
        prIntlFormattedAppend(&body, PrIntlPartKind_Nan, symbolOf(format, IntlNumberSymbol_Nan));
    } else if (number.kind == PrIntlNumberKind_Infinity) {
        prIntlFormattedAppend(&body, PrIntlPartKind_Infinity, symbolOf(format, IntlNumberSymbol_Infinity));
    } else {
        uint32_t point = 0;
        while (point < digits.count() && digits.data()[point] != '.')
            ++point;
        appendInteger(&body, format, Span<const char>(digits.data(), point));
        if (point < digits.count()) {
            prIntlFormattedAppend(&body, PrIntlPartKind_Decimal, symbolOf(format, IntlNumberSymbol_Decimal));
            appendDigits(&body, PrIntlPartKind_Fraction,
                Span<const char>(digits.data() + point + 1, digits.count() - point - 1), format.numbering);
        }
        PrIntlNotation notation = format.options.notation;
        if (notation == PrIntlNotation_Scientific || notation == PrIntlNotation_Engineering)
            appendExponent(&layers[Layer_InnerSuffix], format, exponent);
    }
    PrStringView outer = prRawStringView(&format.outer[category]);
    if (outer.data == nullptr)
        outer = prRawStringView(&format.outer[PrIntlPluralCategory_Other]);
    size_t placeholder = prStringFind(outer, "{0}");
    if (outer.size > 0 && placeholder < outer.size) {
        appendWords(&layers[Layer_OuterPrefix], format, prStringSlice(outer, 0, placeholder), format.outerKind);
        appendWords(&layers[Layer_OuterSuffix], format, prStringFrom(outer, placeholder + 3), format.outerKind);
    }
}

PrStringView textOf(const PrIntlFormatted& formatted) {
    return prTextBufferView(&formatted.text);
}

// Returns true if two numbers' layers from `first` through `last` write alike.
bool sameLayers(const Layers& a, const Layers& b, Layer first, Layer last) {
    for (uint32_t layer = first; layer <= last; ++layer) {
        if (!(textOf(a.parts[layer]) == textOf(b.parts[layer])))
            return false;
    }
    return true;
}

// Returns the number of code points of a layer's text.
uint32_t codePoints(const PrIntlFormatted& formatted) {
    PrStringView text = textOf(formatted);
    uint32_t count = 0;
    for (char c : text) {
        if ((uint8_t(c) & 0xc0) != 0x80)
            ++count;
    }
    return count;
}

bool isSpace(PrStringView text, bool atEnd) {
    if (text.size == 0)
        return false;
    if (!atEnd)
        return spaceAt(text) > 0;
    size_t last = text.size - 1;
    while (last > 0 && (uint8_t(text.data[last]) & 0xc0) == 0x80)
        --last;
    return spaceAt(prStringFrom(text, last)) > 0;
}

} // namespace

PrStringView intlNumberText(IntlText text) {
    return PrStringView{kIntlNumberStrings + (text >> 8), text & 0xff};
}

uint16_t intlNumberComponent(uint16_t locale, PrNumberingSystem numbering, IntlNumberComponent component) {
    const IntlNumberLocale& own = kIntlNumberLocales[locale];
    if (numbering == PrNumberingSystem_Latn)
        return own.components[component];
    uint32_t at = partitionPoint(0, kIntlNumberOverrideCount, [&](uint32_t i) {
        const IntlNumberOverride& o = kIntlNumberOverrides[i];
        if (o.locale != locale)
            return o.locale < locale;
        if (o.numbering != numbering)
            return o.numbering < numbering;
        return o.component < component;
    });
    if (at < kIntlNumberOverrideCount) {
        const IntlNumberOverride& o = kIntlNumberOverrides[at];
        if (o.locale == locale && o.numbering == numbering && o.component == component)
            return o.index;
    }
    uint16_t rule = kIntlNumberRoot[numbering][component];
    return rule == kIntlNumberLatin ? own.components[component] : rule;
}

const IntlCompactPattern* PR_NULLABLE intlCompactPattern(const IntlCompactSet& set, int32_t magnitude,
        PrIntlPluralCategory category) {
    // The set is in order of magnitude: the patterns of the greatest magnitude no greater than `magnitude` end before
    // the first of a greater one.
    uint32_t end =
        partitionPoint(0, set.count, [&](uint32_t i) { return int32_t(set.patterns[i].magnitude) <= magnitude; });
    if (end == 0)
        return nullptr;
    uint8_t chosen = set.patterns[end - 1].magnitude;
    const IntlCompactPattern* other = nullptr;
    for (uint32_t i = end; i-- > 0 && set.patterns[i].magnitude == chosen;) {
        const IntlCompactPattern& p = set.patterns[i];
        if (p.category == category)
            return &p;
        if (p.category == PrIntlPluralCategory_Other)
            other = &p;
    }
    return other;
}

void intlNumberFormatInit(IntlNumberFormat* format, PrIntlLocale locale, const PrIntlNumberFormatOptions* options) {
    *format = {};
    format->locale = locale;
    format->options = *options;
    uint16_t data = intlDataLocale(locale);
    format->numbering = prIntlNumberingSystem(locale, options->numbering);
    format->options.numbering = format->numbering;
    format->symbols = &kIntlNumberSymbols[intlNumberComponent(data, format->numbering, IntlNumberComponent_Symbols)];
    format->patterns = kIntlNumberPatterns[intlNumberComponent(data, format->numbering, IntlNumberComponent_Patterns)];
    IntlNumberComponent compact = IntlNumberComponent_CompactShort;
    if (options->compactDisplay == PrIntlCompactDisplay_Long)
        compact = IntlNumberComponent_CompactLong;
    format->compact = &kIntlCompactSets[intlNumberComponent(data, format->numbering, compact)];
    format->minimumGrouping = kIntlNumberLocales[data].minimumGrouping;
    format->percent = options->style == PrIntlNumberStyle_Percent;
    bool scientific = options->notation == PrIntlNotation_Scientific || options->notation == PrIntlNotation_Engineering;
    if (format->percent)
        format->pattern = &format->patterns->percent;
    else if (scientific)
        format->pattern = &format->patterns->scientific;
    else
        format->pattern = &format->patterns->decimal;
    format->outerKind = PrIntlPartKind_Literal;
}

void intlNumberFormatReset(IntlNumberFormat* format) {
    prRawStringReset(&format->currency);
    for (PrRawString& outer : format->outer)
        prRawStringReset(&outer);
    format->rounder.reset();
    for (PrIntlFormatted& layer : format->layers)
        prIntlFormattedReset(&layer);
}

int32_t intlNumberFormatExponentForMagnitude(const IntlNumberFormat& format, int32_t magnitude) {
    switch (format.options.notation) {
        case PrIntlNotation_Scientific: return magnitude;
        case PrIntlNotation_Engineering: return magnitude >= 0 ? magnitude / 3 * 3 : -((2 - magnitude) / 3 * 3);
        case PrIntlNotation_Compact: {
            const IntlCompactPattern* pattern =
                intlCompactPattern(*format.compact, magnitude, PrIntlPluralCategory_Other);
            if (pattern == nullptr || pattern->zeros == 0)
                return 0;
            return int32_t(pattern->magnitude) - int32_t(pattern->zeros) + 1;
        }
        default: return 0;
    }
}

int32_t intlNumberFormatExponent(const IntlNumberFormat& format, const IntlDigits& x, bool negative,
        IntlRounder* rounder, bool* exact) {
    if (x.isZero())
        return 0;
    int32_t magnitude = x.leading();
    int32_t exponent = intlNumberFormatExponentForMagnitude(format, magnitude);
    IntlDigits scaled = x;
    scaled.scale(-exponent);
    if (!intlDecimalRoundChecked(scaled, negative, format.options.digits, rounder))
        *exact = false;
    const IntlRounded& result = rounder->result;
    int32_t chosen = exponent;
    if (!result.value.isZero() && result.value.leading() != magnitude - exponent)
        chosen = intlNumberFormatExponentForMagnitude(format, magnitude + 1);
    return chosen;
}

IntlNumberSource intlNumberSourceOf(const PrIntlNumber& number) {
    return IntlNumberSource{.kind = number.kind, .negative = number.negative, .number = &number};
}

IntlNumberSource intlNumberSourceOfDouble(double value) {
    IntlNumberSource out = {.negative = prF64SignBit(value), .magnitude = prF64Abs(value)};
    if (prF64IsNan(value)) {
        out.kind = PrIntlNumberKind_Nan;
        out.negative = false;
    } else if (!prF64IsFinite(value)) {
        out.kind = PrIntlNumberKind_Infinity;
    } else {
        out.kind = PrIntlNumberKind_Finite;
    }
    return out;
}

IntlDigits intlNumberSourceDigits(const IntlNumberSource& number, bool shortest, IntlRounder* rounder) {
    if (number.number != nullptr)
        return intlDigitsOf(*number.number);
    return intlDigitsOfDouble(number.magnitude, !shortest, rounder);
}

void intlNumberFormatAppend(IntlNumberFormat& format, const IntlNumberSource& number, PrIntlFormatted* out) {
    for (PrIntlFormatted& layer : format.layers)
        prIntlFormattedClear(&layer);
    render(format, number, false, format.layers);
    for (const PrIntlFormatted& layer : format.layers)
        prIntlFormattedAppendParts(out, &layer, PrIntlPartSource_Shared, PrIntlTimeUnit_None);
}

void intlNumberFormatAppendRange(IntlNumberFormat& format, const PrIntlNumber& start, const PrIntlNumber& end,
        PrIntlFormatted* out) {
    Layers first = {};
    Layers second = {};
    render(format, intlNumberSourceOf(start), false, first.parts);
    render(format, intlNumberSourceOf(end), false, second.parts);
    if (sameLayers(first, second, Layer_OuterPrefix, Layer_OuterSuffix)) {
        // Two ends that format alike are one number, approximately (ECMA-402 #sec-formatapproximately).
        Layers approximate = {};
        render(format, intlNumberSourceOf(start), true, approximate.parts);
        for (const PrIntlFormatted& layer : approximate.parts)
            prIntlFormattedAppendParts(out, &layer, PrIntlPartSource_Shared, PrIntlTimeUnit_None);
        approximate.reset();
        first.reset();
        second.reset();
        return;
    }
    // The ends share an outer layer that they write alike, and then a middle layer of more than one character.
    bool shareOuter = sameLayers(first, second, Layer_OuterPrefix, Layer_OuterPrefix) &&
        sameLayers(first, second, Layer_OuterSuffix, Layer_OuterSuffix);
    bool shareMiddle = shareOuter && sameLayers(first, second, Layer_MiddlePrefix, Layer_MiddlePrefix) &&
        sameLayers(first, second, Layer_MiddleSuffix, Layer_MiddleSuffix) &&
        codePoints(first.parts[Layer_MiddlePrefix]) + codePoints(first.parts[Layer_MiddleSuffix]) > 1;
    if (shareOuter)
        prIntlFormattedAppendParts(out, &first.parts[Layer_OuterPrefix], PrIntlPartSource_Shared, PrIntlTimeUnit_None);
    if (shareMiddle)
        prIntlFormattedAppendParts(out, &first.parts[Layer_MiddlePrefix], PrIntlPartSource_Shared, PrIntlTimeUnit_None);
    Layer from = shareMiddle ? Layer_InnerPrefix : shareOuter ? Layer_MiddlePrefix : Layer_OuterPrefix;
    Layer to = shareMiddle ? Layer_InnerSuffix : shareOuter ? Layer_MiddleSuffix : Layer_OuterSuffix;
    for (uint32_t layer = from; layer <= to; ++layer)
        prIntlFormattedAppendParts(out, &first.parts[layer], PrIntlPartSource_StartRange, PrIntlTimeUnit_None);
    // The separator is what the range pattern writes between its ends, set apart by spaces where each end repeats a
    // layer around its number.
    PrStringView pattern = intlNumberText(format.patterns->range);
    size_t open = prStringFind(pattern, "{0}");
    size_t close = prStringFind(pattern, "{1}");
    PrStringView separator = "–";
    if (open < close && close < pattern.size)
        separator = prStringSlice(pattern, open + 3, close - open - 3);
    bool repeats = false;
    for (uint32_t layer = from; layer <= to; ++layer)
        repeats = repeats || (layer != Layer_Number && first.parts[layer].text.size > 0);
    PrIntlFormatted between = {};
    if (repeats && !isSpace(separator, false))
        prIntlFormattedAppend(&between, PrIntlPartKind_Literal, " ");
    prIntlFormattedAppend(&between, PrIntlPartKind_Literal, separator);
    if (repeats && !isSpace(separator, true))
        prIntlFormattedAppend(&between, PrIntlPartKind_Literal, " ");
    prIntlFormattedAppendParts(out, &between, PrIntlPartSource_Shared, PrIntlTimeUnit_None);
    prIntlFormattedReset(&between);
    for (uint32_t layer = from; layer <= to; ++layer)
        prIntlFormattedAppendParts(out, &second.parts[layer], PrIntlPartSource_EndRange, PrIntlTimeUnit_None);
    if (shareMiddle)
        prIntlFormattedAppendParts(out, &first.parts[Layer_MiddleSuffix], PrIntlPartSource_Shared, PrIntlTimeUnit_None);
    if (shareOuter)
        prIntlFormattedAppendParts(out, &first.parts[Layer_OuterSuffix], PrIntlPartSource_Shared, PrIntlTimeUnit_None);
    first.reset();
    second.reset();
}

} // namespace pr_impl
