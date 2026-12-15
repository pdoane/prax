// Container Queries

#include "css/src/css_container.h"

#include "pr/float.h"

#include "css/src/css_math.h"
#include "css/src/css_parse.h"
#include "css/src/css_parser.h"
#include "css/src/css_value_def.h"

namespace pr_impl {
namespace {

// Returns the axes that the container feature `feature` reads, or 0 for a feature that is not a size feature.
CssContainerAxisFlags axesOf(PrCssDescriptor feature) {
    switch (feature) {
        case PrCssDescriptor_ContainerWidth:
            return CssContainerAxisFlag_Width;
        case PrCssDescriptor_ContainerHeight:
            return CssContainerAxisFlag_Height;
        case PrCssDescriptor_ContainerInlineSize:
            return CssContainerAxisFlag_Inline;
        case PrCssDescriptor_ContainerBlockSize:
            return CssContainerAxisFlag_Block;
        case PrCssDescriptor_ContainerAspectRatio:
        case PrCssDescriptor_ContainerOrientation:
            return CssContainerAxisFlag_Width | CssContainerAxisFlag_Height;
        default:
            return 0;
    }
}

// Records what the <container-query> at `index` of `prelude` reads in `condition`.
void analyze(CssValueRun prelude, uint32_t index, CssContainerClause* condition) {
    const CssValueNode* values = prelude.values;
    for (uint32_t i = index; i < index + values[index].next; ++i) {
        const CssValueNode* value = &values[i];
        if (value->kind == PrCssValueKind_Function) {
            PrCssKeyword function = cssValueKeyword(value);
            if (function == PrCssKeyword_Style) {
                // A style query names no container feature.
                i += value->next - 1;
            } else if (function == PrCssKeyword_ScrollState || function == PrCssKeyword_Anchored) {
                condition->unsupported = true;
                i += value->next - 1;
            }
            continue;
        }
        if (cssValueIsProduction(value, CssValueDef_MfName))
            condition->axes |= axesOf(cssValueFeature(&values[i + 1]));
        else if (cssValueIsProduction(value, CssValueDef_GeneralEnclosed))
            condition->unsupported = true;
    }
}

// Returns true if `style`'s computed container-name holds `name` (css-conditional-5/#container-name).
bool named(const CssComputedStyle* style, PrStringView name) {
    CssValueRun names = cssComputedValue(style, PrCssProperty_ContainerName);
    for (uint32_t i = 0; i < names.count; i += names.values[i].next) {
        if (names.values[i].kind == PrCssValueKind_Ident && cssValueText(names, &names.values[i]) == name)
            return true;
    }
    return false;
}

// Returns true if a writing mode lays out lines horizontally, so that the inline axis is the horizontal one.
bool horizontal(const CssComputedStyle* style) {
    return cssComputedFirstKeyword(style, PrCssProperty_WritingMode) == PrCssKeyword_HorizontalTb;
}

// Returns true if the ancestor `at` is an eligible query container for `condition`: it has the condition's name, and
// establishes a container for the size queries of every axis that the condition reads
// (css-conditional-5/#container-rule). Any element is a container for style queries.
bool eligible(const CssContainerClause& condition, const CssContainerAncestor& at) {
    if (condition.name.size != 0 && !named(at.style, condition.name))
        return false;
    return condition.axes == 0 || (condition.axes & ~cssContainerSizeAxes(at.style)) == 0;
}

// A query container that a condition evaluates against.
struct Container {
    const CssContainerAncestor* at;
    const CssContainerContext* context;
};

// Returns the value of a size feature of the container (css-conditional-5/#size-container), with a NaN number if the
// container has no size there.
CssMediaValue featureValue(const void* PR_NULLABLE context, PrCssDescriptor feature) {
    const Container* c = static_cast<const Container*>(context);
    CssContainerAxisFlags sized = c->at->sized & cssContainerSizeAxes(c->at->style);
    double width = (sized & CssContainerAxisFlag_Width) != 0 ? double(c->at->size.x) : kPrF64Nan;
    double height = (sized & CssContainerAxisFlag_Height) != 0 ? double(c->at->size.y) : kPrF64Nan;
    bool across = horizontal(c->at->style);
    switch (feature) {
        case PrCssDescriptor_ContainerWidth:
            return CssMediaValue{width, PrCssKeyword_Unknown};
        case PrCssDescriptor_ContainerHeight:
            return CssMediaValue{height, PrCssKeyword_Unknown};
        case PrCssDescriptor_ContainerInlineSize:
            return CssMediaValue{across ? width : height, PrCssKeyword_Unknown};
        case PrCssDescriptor_ContainerBlockSize:
            return CssMediaValue{across ? height : width, PrCssKeyword_Unknown};
        case PrCssDescriptor_ContainerAspectRatio:
            return CssMediaValue{width / height, PrCssKeyword_Unknown};
        case PrCssDescriptor_ContainerOrientation: {
            // css-conditional-5/#orientation: portrait if the height is at least the width.
            if (prF64IsNan(width) || prF64IsNan(height))
                return CssMediaValue{kPrF64Nan, PrCssKeyword_Unknown};
            PrCssKeyword orientation = height >= width ? PrCssKeyword_Portrait : PrCssKeyword_Landscape;
            return CssMediaValue{0, orientation};
        }
        default:
            return CssMediaValue{kPrF64Nan, PrCssKeyword_Unknown};
    }
}

// Gives a container-relative length in a query of the container the size of the container's own query container in one
// physical axis (CssContainerLengths), and records what that read.
bool containerLengthOf(void* PR_NULLABLE context, bool vertical, double* px) {
    const Container* c = static_cast<const Container*>(context);
    CssContainerAncestor first = *c->at;
    first.self = false;
    CssContainerAxisFlags axis = vertical ? CssContainerAxisFlag_Height : CssContainerAxisFlag_Width;
    return cssContainerLengthSelect(*c->context->source, first, axis, c->context->first.element, c->context->reads, px);
}

// Returns the context that the container's own computed values resolve in: font-relative lengths against its font, with
// each metric's fallback, viewport-relative lengths against the viewport, and container-relative lengths against its
// own query containers (`lengths`), in its writing mode.
CssStyleContext styleOf(const Container& c, const CssContainerLengths* lengths) {
    CssFontBases font = cssStyleFontBases(c.at->style);
    return CssStyleContext{
        .font = cssFontBases(font.em, font.lh, c.at->style),
        .root = c.context->root,
        .viewport = c.context->viewport,
        .readsViewport = c.context->readsViewport,
        .containers = c.context->source != nullptr ? lengths : nullptr,
    };
}

// Computes the px of one `unit` of a relative length in a query of the container (css-conditional-5/#container-rule),
// as the container's own computed values resolve it.
bool lengthOf(const void* PR_NULLABLE context, PrCssUnit unit, double* px) {
    const Container* c = static_cast<const Container*>(context);
    CssContainerLengths lengths{containerLengthOf, const_cast<Container*>(c)};
    return cssAbsoluteLength(1, unit, styleOf(*c, &lengths), px);
}

// Returns true if the <mf-value> at `index` of `run` holds an arbitrary substitution function, kept as tokens
// (<mf-substitution>).
bool substitutes(CssValueRun run, uint32_t index) {
    if (!cssValueIsProduction(&run.values[index], CssValueDef_MfValue))
        return false;
    const CssValueNode* value = &run.values[index + 1];
    return value->kind == PrCssValueKind_Tokens && (value->aux & CssValueAuxFlag_Substitutes) != 0;
}

// Appends the feature `feature`, an <mf-plain> or <mf-range>, to `out` with each of its values that holds an arbitrary
// substitution function substituted against the container and parsed as the feature's grammar reads it. Returns false
// if a substitution is invalid, or its result is not a value of the feature, which makes the feature unknown
// (css-values-5/#invalid-at-computed-value-time).
bool substituteFeature(CssValueRun feature, const Container& c, CssValuePool* out) {
    const CssContainerReader& reader = *c.context->reader;
    PrCssDescriptor descriptor = PrCssDescriptor_None;
    for (uint32_t i = 1; i < feature.count; i += feature.values[i].next) {
        if (cssValueIsProduction(&feature.values[i], CssValueDef_MfName))
            descriptor = cssValueFeature(&feature.values[i + 1]);
    }
    // The parent's custom properties are those that `inherit` reads in the conditions of an if().
    CssContainerAncestor parent = *c.at;
    bool parented = c.context->source->nextFn(c.context->source->context, &parent) && parent.style != nullptr;
    CssContainerLengths lengths{containerLengthOf, const_cast<Container*>(&c)};
    CssStyleContext style = styleOf(c, &lengths);
    PrTextBuffer text{};
    uint32_t root = cssValuePoolAdd(out, feature.values[0]);
    bool valid = true;
    for (uint32_t i = 1; i < feature.count && valid; i += feature.values[i].next) {
        if (!substitutes(feature, i)) {
            cssValuePoolAddRun(out, cssValueSubtree(feature, i));
            continue;
        }
        prTextBufferClear(&text);
        valid = reader.substituteFn(reader.context, *c.at, parented ? parent.style->custom : nullptr, style,
            cssValueText(feature, &feature.values[i + 1]), &text);
        if (!valid)
            break;
        uint32_t node = cssValuePoolAdd(out, feature.values[i]);
        CssTokenStream ts = cssParserTokenize(reader.parser, prTextBufferView(&text));
        CssValueSpan matched{};
        valid = cssParseDescriptorValue(descriptor, CssValueOwner_Element, &ts, out, &reader.parser->match, &matched);
        out->values.data[node].next = out->values.count - node;
    }
    out->values.data[root].next = out->values.count - root;
    prTextBufferReset(&text);
    return valid;
}

// Evaluates the feature at `index` of `prelude`, an <mf-plain>, an <mf-range> or an <mf-name>, against the container.
// Its arbitrary substitution functions are substituted against the container first, and its tree-counting functions
// count the container's siblings (css-values-5/#tree-counting).
CssTruth feature(CssValueRun prelude, uint32_t index, const Container& c) {
    CssFeatureSource source{.valueFn = featureValue, .lengthFn = lengthOf, .context = &c};
    CssValueRun run = cssValueSubtree(prelude, index);
    bool substituting = false;
    for (uint32_t i = 1; i < run.count && !substituting; i += run.values[i].next)
        substituting = substitutes(run, i);
    if (!substituting && !cssHoldsTreeCounting(run))
        return cssFeatureEvaluate(prelude, index, source);
    CssValuePool substituted{};
    CssValuePool counted{};
    CssTruth truth = CssTruth_Unknown;
    if (!substituting || substituteFeature(run, c, &substituted)) {
        if (substituting)
            run = cssValuePoolRun(&substituted, CssValueSpan{0, substituted.values.count});
        if (cssHoldsTreeCounting(run)) {
            struct Counting {
                const Container* c;
            } counting{&c};
            CssTreeCounting count{
                [](void* PR_NULLABLE state, PrCssKeyword function) {
                    const Container& at = *static_cast<Counting*>(state)->c;
                    const CssContainerReader& reader = *at.context->reader;
                    return reader.countFn(reader.context, at.at->element, at.context->tree, function);
                },
                &counting,
            };
            cssResolveTreeCounting(&counted, run, count);
            run = cssValuePoolRun(&counted, CssValueSpan{0, counted.values.count});
        }
        truth = cssFeatureEvaluate(run, 0, source);
    }
    cssValuePoolReset(&counted);
    cssValuePoolReset(&substituted);
    return truth;
}

CssTruth query(CssValueRun prelude, uint32_t index, const Container& container);

// Evaluates the <query-in-parens> at `index`: a query or a size feature in parentheses, a style() query, or anything
// else, which is unknown.
CssTruth inParens(CssValueRun prelude, uint32_t index, const Container& container) {
    const CssValueNode* values = prelude.values;
    for (uint32_t i = index + 1; i < index + values[index].next; i += values[i].next) {
        const CssValueNode* value = &values[i];
        if (value->kind == PrCssValueKind_Function) {
            if (cssValueKeyword(value) != PrCssKeyword_Style)
                return CssTruth_Unknown;
            const CssContainerReader& reader = *container.context->reader;
            CssContainerLengths lengths{containerLengthOf, const_cast<Container*>(&container)};
            return reader.styleFn(reader.context, prelude, i, container.at->style, styleOf(container, &lengths));
        }
        if (value->kind != PrCssValueKind_Production)
            continue;
        switch (cssValueProduction(value)) {
            case CssValueDef_ContainerQuery:
                return query(prelude, i, container);
            case CssValueDef_MfPlain:
            case CssValueDef_MfRange:
            case CssValueDef_MfName:
                return feature(prelude, i, container);
            default:
                return CssTruth_Unknown;
        }
    }
    return CssTruth_Unknown;
}

// Evaluates the <container-query> at `index`: `not` and a <query-in-parens>, or <query-in-parens>s joined by `and` or
// by `or`, in three-valued logic (mediaqueries-5/#evaluating).
CssTruth query(CssValueRun prelude, uint32_t index, const Container& container) {
    const CssValueNode* values = prelude.values;
    bool negate = false;
    bool any = false;
    CssTruth result = CssTruth_Unknown;
    bool first = true;
    for (uint32_t i = index + 1; i < index + values[index].next; i += values[i].next) {
        const CssValueNode* value = &values[i];
        if (value->kind == PrCssValueKind_Keyword) {
            PrCssKeyword keyword = cssValueKeyword(value);
            negate = negate || keyword == PrCssKeyword_Not;
            any = any || keyword == PrCssKeyword_Or;
            continue;
        }
        CssTruth truth = CssTruth_Unknown;
        if (cssValueIsProduction(value, CssValueDef_QueryInParens))
            truth = inParens(prelude, i, container);
        if (first)
            result = truth;
        else if (any)
            result = result > truth ? result : truth;
        else
            result = result < truth ? result : truth;
        first = false;
    }
    return negate ? CssTruth(CssTruth_True - result) : result;
}

} // namespace

void cssContainerConditionsAppend(const CssRuleData* rule, uint32_t index, RawArray<CssContainerClause>* out) {
    CssValueRun prelude = cssValueListRun(&rule->prelude);
    for (uint32_t i = 0; i < prelude.count; i += prelude.values[i].next) {
        if (!cssValueIsProduction(&prelude.values[i], CssValueDef_ContainerCondition))
            continue;
        CssContainerClause condition{.rule = index, .query = kCssContainerNone};
        uint32_t end = i + prelude.values[i].next;
        for (uint32_t k = i + 1; k < end; k += prelude.values[k].next) {
            const CssValueNode* part = &prelude.values[k];
            if (cssValueIsProduction(part, CssValueDef_ContainerName)) {
                condition.name = cssValueText(prelude, part + 1);
            } else if (cssValueIsProduction(part, CssValueDef_ContainerQuery)) {
                condition.query = k;
                analyze(prelude, k, &condition);
            }
        }
        out->push(condition);
    }
}

CssContainerAxisFlags cssContainerSizeAxes(const CssComputedStyle* style) {
    CssValueRun type = cssComputedValue(style, PrCssProperty_ContainerType);
    for (uint32_t i = 0; i < type.count; i += type.values[i].next) {
        if (cssValueIsKeyword(&type.values[i], PrCssKeyword_Size))
            return CssContainerAxisFlag_All;
        if (cssValueIsKeyword(&type.values[i], PrCssKeyword_InlineSize)) {
            CssContainerAxisFlags across = horizontal(style) ? CssContainerAxisFlag_Width : CssContainerAxisFlag_Height;
            return CssContainerAxisFlag_Inline | across;
        }
    }
    return 0;
}

CssTruth cssContainerConditionEvaluate(const CssContainerClause& condition, CssValueRun prelude,
        const CssContainerContext& context, CssContainerAncestor* PR_NULLABLE selected) {
    if (selected != nullptr)
        selected->element = nullptr;
    if (condition.unsupported || context.source == nullptr)
        return CssTruth_Unknown;
    CssContainerAncestor at = context.first;
    while (context.source->nextFn(context.source->context, &at)) {
        if (at.style == nullptr || !eligible(condition, at))
            continue;
        if (selected != nullptr)
            *selected = at;
        return cssContainerQueryEvaluate(condition, prelude, at, context);
    }
    return CssTruth_Unknown;
}

CssTruth cssContainerQueryEvaluate(const CssContainerClause& condition, CssValueRun prelude,
        const CssContainerAncestor& container, const CssContainerContext& context) {
    // A condition of a name alone holds for an ancestor of that name.
    if (condition.query == kCssContainerNone)
        return CssTruth_True;
    return query(prelude, condition.query, Container{&container, &context});
}

bool cssContainerLengthSelect(const CssContainerSource& source, const CssContainerAncestor& first,
        CssContainerAxisFlags axis, const PrDomElement* reader, RawArray<CssContainerRead>* PR_NULLABLE reads, double* px) {
    PR_ASSERT(axis == CssContainerAxisFlag_Width || axis == CssContainerAxisFlag_Height);
    auto record = [&](const PrDomElement* PR_NULLABLE container) {
        if (reads != nullptr) {
            reads->push(CssContainerRead{
                .reader = reader,
                .container = container,
                .condition = kCssContainerNone,
                .truth = CssTruth_Unknown,
                .axis = axis,
            });
        }
    };
    CssContainerAncestor at = first;
    bool passed = false;
    while (source.nextFn(source.context, &at)) {
        if (at.style == nullptr || (cssContainerSizeAxes(at.style) & axis) == 0)
            continue;
        record(at.element);
        passed = true;
        if ((at.sized & axis) != 0) {
            *px = double(axis == CssContainerAxisFlag_Width ? at.size.x : at.size.y);
            return true;
        }
    }
    if (!passed)
        record(nullptr);
    return false;
}

} // namespace pr_impl
