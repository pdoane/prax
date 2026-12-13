#include "css/src/css_style_query.h"

#include "pr/string_ops.h"

#include "css/src/css_parse.h"
#include "css/src/css_parser.h"
#include "css/src/css_unit.h"

namespace pr_impl {
namespace {

// A value that a style query reads or names: the guaranteed-invalid value unless `valid`.
struct QueryValue {
    PrTextBuffer text;
    bool valid;
};

// Reads the computed value of the custom property `name` into `out`. Returns false if the read found a cycle.
bool readValue(CssStyleQuerySource* source, PrStringView name, QueryValue* out) {
    CssStyleRead read = source->readFn(source->context, name, &out->text);
    out->valid = read == CssStyleRead_Value;
    if (read == CssStyleRead_Cycle)
        source->cycle = true;
    return read != CssStyleRead_Cycle;
}

// Writes the computed initial value of `registration` to `out`: the guaranteed-invalid value for an unregistered
// property.
void initialValue(CssStyleQuerySource* source, const CssRegistration* PR_NULLABLE registration, QueryValue* out) {
    out->valid = registration != nullptr &&
        cssRegistrationInitial(source->parser, registration, source->style, &out->text);
}

// Writes the value that `name` inherits to `out`: the parent's, or for the root, the initial value.
void inheritedValue(CssStyleQuerySource* source, PrStringView name, const CssRegistration* PR_NULLABLE registration,
        QueryValue* out) {
    if (source->parent == nullptr) {
        initialValue(source, registration, out);
        return;
    }
    source->readParent = true;
    PrStringView inherited{};
    out->valid = cssCustomValue(source->parent, name, &inherited);
    prTextBufferAppend(&out->text, inherited);
}

// Writes the tokens of `text` to `out`, each as its kind, its size and its bytes, apart from whitespace, whose bytes
// are left out, and the whitespace around them.
void tokenKey(CssParser* parser, PrStringView text, PrTextBuffer* out) {
    CssTokenStream ts = cssParserTokenize(parser, prStringTrim(text));
    for (uint32_t i = 0; i < cssTokenCount(ts.tokens); ++i) {
        CssTokenKind kind = cssTokenKind(ts.tokens, i);
        PrStringView bytes = kind == CssTokenKind_Whitespace ? PrStringView{} : cssTokenText(ts.tokens, i);
        uint32_t size = uint32_t(bytes.size);
        prTextBufferAppendChar(out, char(kind));
        prTextBufferAppend(out, PrStringView{reinterpret_cast<const char*>(&size), sizeof(size)});
        prTextBufferAppend(out, bytes);
    }
}

// Returns true if `a` and `b` are the same value: the same tokens, where runs of whitespace are alike
// (css-conditional-5/#style-container). That is their computed value once a registered property has computed them.
bool sameValue(CssStyleQuerySource* source, const QueryValue& a, const QueryValue& b) {
    if (!a.valid || !b.valid)
        return a.valid == b.valid;
    PrTextBuffer x{};
    PrTextBuffer y{};
    tokenKey(source->parser, prTextBufferView(&a.text), &x);
    tokenKey(source->parser, prTextBufferView(&b.text), &y);
    bool same = prTextBufferView(&x) == prTextBufferView(&y);
    prTextBufferReset(&x);
    prTextBufferReset(&y);
    return same;
}

// Evaluates a <style-feature-boolean>: whether the property named by the ident at `index` has a value other than its
// initial value.
CssTruth booleanFeature(CssValueRun run, uint32_t index, CssStyleQuerySource* source) {
    PrStringView name = cssValueText(run, &run.values[index]);
    if (!prStringStartsWith(name, "--"))
        return CssTruth_Unknown;
    QueryValue current{};
    QueryValue initial{};
    readValue(source, name, &current);
    initialValue(source, cssRegistryFind(source->registry, name, cssCustomHash(name)), &initial);
    CssTruth truth = cssTruthOf(!sameValue(source, current, initial));
    prTextBufferReset(&current.text);
    prTextBufferReset(&initial.text);
    return truth;
}

// Evaluates a <style-feature-plain> whose children start at `index`: whether the property's computed value equals the
// value that the feature gives it, computed as the property computes it. A CSS-wide keyword gives the value that it
// would give the property: initial its initial value, inherit the parent's, and unset either as the property inherits.
// The revert keywords give no value that the feature can compare.
CssTruth plainFeature(CssValueRun run, uint32_t index, CssStyleQuerySource* source) {
    PrStringView name = cssValueText(run, &run.values[index]);
    if (!prStringStartsWith(name, "--"))
        return CssTruth_Unknown;
    uint32_t at = index + run.values[index].next;
    if (cssValueIsLiteral(&run.values[at], ':'))
        at += run.values[at].next;
    // A value that holds a function whose substitution had no value gives none.
    if ((run.values[at].aux & CssValueAuxFlag_Substitutes) != 0)
        return CssTruth_False;
    PrStringView given = prStringTrim(cssValueText(run, &run.values[at]));
    const CssRegistration* registration = cssRegistryFind(source->registry, name, cssCustomHash(name));
    bool inherits = registration == nullptr || registration->inherits;
    PrCssKeyword keyword = cssWideKeywordOfText(given);
    if (keyword == PrCssKeyword_Revert || keyword == PrCssKeyword_RevertLayer || keyword == PrCssKeyword_RevertRule)
        return CssTruth_False;
    QueryValue expected{};
    if (keyword == PrCssKeyword_Initial || (keyword == PrCssKeyword_Unset && !inherits)) {
        initialValue(source, registration, &expected);
    } else if (keyword == PrCssKeyword_Inherit || keyword == PrCssKeyword_Unset) {
        inheritedValue(source, name, registration, &expected);
    } else if (registration != nullptr && !registration->syntax.universal) {
        CssFontUnits units = 0;
        expected.valid = cssRegistrationCompute(source->parser, registration, given, PrStringView{}, source->style, 0,
            &units, &expected.text) != CssRegisteredValue_Invalid;
        source->fontUnits |= units;
    } else {
        expected.valid = true;
        prTextBufferAppend(&expected.text, given);
    }
    QueryValue current{};
    readValue(source, name, &current);
    CssTruth truth = cssTruthOf(sameValue(source, current, expected));
    prTextBufferReset(&current.text);
    prTextBufferReset(&expected.text);
    return truth;
}

// A comparison of a style range, as orders of its left operand relative to its right one that it accepts.
enum {
    Order_Less = 1 << 0,
    Order_Equal = 1 << 1,
    Order_Greater = 1 << 2,
};
typedef uint8_t Order;

// Returns the comparison of the <mf-lt>, <mf-gt> or <mf-eq> at `index`.
Order comparison(CssValueRun run, uint32_t index) {
    Order order = 0;
    uint32_t end = index + run.values[index].next;
    for (uint32_t at = index + 1; at < end; ++at) {
        switch (cssValueLiteral(&run.values[at])) {
            case '<': order |= Order_Less; break;
            case '>': order |= Order_Greater; break;
            case '=': order |= Order_Equal; break;
            default: break;
        }
    }
    return order;
}

// A computed operand of a style range: a number in the canonical unit of its category.
struct Operand {
    CssUnitCategory category;
    double number;
};

// Computes the <style-range-value> at `index`: a custom property, whose computed value it takes, or a numeric value.
// Returns false if it does not compute to one number, a percentage or a dimension.
bool operandOf(CssValueRun run, uint32_t index, CssStyleQuerySource* source, Operand* out) {
    // The operand's node holds an ident that names a custom property, or the value's tokens.
    const CssValueNode* value = &run.values[index];
    if (value->kind == PrCssValueKind_Production)
        value = &run.values[index + 1];
    PrTextBuffer read{};
    PrStringView text = prStringTrim(cssValueText(run, value));
    if (value->kind != PrCssValueKind_Tokens) {
        QueryValue current{};
        bool valid = readValue(source, text, &current) && current.valid;
        read = current.text;
        if (!valid) {
            prTextBufferReset(&read);
            return false;
        }
        text = prStringTrim(prTextBufferView(&read));
    }
    CssParser* parser = source->parser;
    CssTokenStream ts = cssParserTokenize(parser, text);
    CssValuePool parsed{};
    CssValueSpan span{};
    bool computed = false;
    if (cssParseNumericValue(&ts, &parsed, &parser->match, &span)) {
        source->fontUnits |= cssFontUnitsOf(cssValuePoolRun(&parsed, span));
        CssValuePool pool{};
        cssStyleComputeTyped(&pool, CssValueDef_Number, cssValuePoolRun(&parsed, span), source->style);
        const CssValueNode* node = pool.values.count == 1 ? pool.values.data : nullptr;
        if (node != nullptr && cssValueIsNumeric(node->kind) && node->kind != PrCssValueKind_Math) {
            PrCssUnit unit = node->kind == PrCssValueKind_Dimension ? node->unit : PrCssUnit_Number;
            out->category = node->kind == PrCssValueKind_Percentage ? CssUnitCategory_Percent : cssUnitCategory(unit);
            out->number = node->number;
            if (node->kind == PrCssValueKind_Dimension)
                out->number = cssUnitToCanonical(node->number, unit);
            computed = out->category != CssUnitCategory_Unknown;
        }
        cssValuePoolReset(&pool);
    }
    cssValuePoolReset(&parsed);
    prTextBufferReset(&read);
    return computed;
}

// Returns true if `operand` is a zero that a dimension may be written as (css-values-4/#zero-value).
bool isZero(Operand operand) {
    return operand.category == CssUnitCategory_Number && operand.number == 0;
}

// Returns true if `operand` is a dimension.
bool isDimension(Operand operand) {
    return operand.category != CssUnitCategory_Number && operand.category != CssUnitCategory_Percent;
}

// Returns whether `a` and `b` compare in an order that `order` accepts. Operands of different categories are unknown,
// but a zero number compares with a dimension as a zero of its category.
CssTruth compare(Operand a, Order order, Operand b) {
    if (a.category != b.category && !(isZero(a) && isDimension(b)) && !(isZero(b) && isDimension(a)))
        return CssTruth_Unknown;
    Order found = a.number < b.number ? Order_Less : a.number > b.number ? Order_Greater : Order_Equal;
    return cssTruthOf((found & order) != 0);
}

// Evaluates the <style-range> at `index` (css-conditional-5/#style-range): each comparison of an operand with the next.
// An operand that does not compute to a number makes the range unknown.
CssTruth styleRange(CssValueRun run, uint32_t index, CssStyleQuerySource* source) {
    uint32_t end = index + run.values[index].next;
    Operand operands[3];
    Order orders[2];
    uint32_t count = 0;
    uint32_t comparisons = 0;
    for (uint32_t at = index + 1; at < end; at += run.values[at].next) {
        const CssValueNode* value = &run.values[at];
        if (cssValueIsProduction(value, CssValueDef_StyleRangeValue)) {
            if (count == 3 || !operandOf(run, at, source, &operands[count]))
                return CssTruth_Unknown;
            ++count;
        } else if (value->kind == PrCssValueKind_Production && comparisons < 2) {
            // <mf-comparison> holds the <mf-lt>, <mf-gt> or <mf-eq> that it is.
            uint32_t op = cssValueIsProduction(value, CssValueDef_MfComparison) ? at + 1 : at;
            orders[comparisons++] = comparison(run, op);
        }
    }
    if (count < 2 || comparisons != count - 1)
        return CssTruth_Unknown;
    CssTruth truth = compare(operands[0], orders[0], operands[1]);
    if (count == 3)
        truth = cssTruthAnd(truth, compare(operands[1], orders[1], operands[2]));
    return truth;
}

// Returns the truth of the node at `index`: a <style-query>, a <style-in-parens>, a <style-feature> or one of its
// forms, or <general-enclosed>, which is unknown.
CssTruth evaluate(CssValueRun run, uint32_t index, CssStyleQuerySource* source) {
    const CssValueNode* value = &run.values[index];
    if (value->kind == PrCssValueKind_Ident)
        return booleanFeature(run, index, source);
    if (value->kind != PrCssValueKind_Production)
        return CssTruth_Unknown;
    switch (cssValueProduction(value)) {
        case CssValueDef_StyleQuery:
            return cssTruthCombine(run, index, [&](uint32_t at) { return evaluate(run, at, source); });
        case CssValueDef_StyleInParens:
        case CssValueDef_StyleFeature:
        case CssValueDef_StyleFeatureBoolean: {
            // The node holds one query or feature, in parentheses for <style-in-parens>.
            uint32_t at = index + 1;
            if (cssValueIsLiteral(&run.values[at], '('))
                at += run.values[at].next;
            return evaluate(run, at, source);
        }
        case CssValueDef_StyleFeaturePlain:
            return plainFeature(run, index + 1, source);
        case CssValueDef_StyleRange:
            return styleRange(run, index, source);
        default:
            return CssTruth_Unknown;
    }
}

} // namespace

CssTruth cssStyleQueryEvaluate(CssValueRun query, CssStyleQuerySource* source) {
    return evaluate(query, 0, source);
}

} // namespace pr_impl
