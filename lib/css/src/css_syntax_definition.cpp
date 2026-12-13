#include "css/src/css_syntax_definition.h"

#include "pr/string_ops.h"

#include "css/src/css_parser.h"

namespace pr_impl {
namespace {

// The data type names that a syntax component may use (css-properties-values-api-1/#supported-names).
struct SupportedName {
    PrStringView name;
    CssValueDef type;
};

constexpr SupportedName kSupportedNames[] = {
    {"angle", CssValueDef_Angle},
    {"color", CssValueDef_Color},
    {"custom-ident", CssValueDef_CustomIdent},
    {"image", CssValueDef_Image},
    {"integer", CssValueDef_Integer},
    {"length", CssValueDef_Length},
    {"length-percentage", CssValueDef_LengthPercentage},
    {"number", CssValueDef_Number},
    {"percentage", CssValueDef_Percentage},
    {"resolution", CssValueDef_Resolution},
    {"string", CssValueDef_String},
    {"time", CssValueDef_Time},
    {"url", CssValueDef_Url},
    {"transform-function", CssValueDef_TransformFunction},
    {"transform-list", CssValueDef_TransformList},
};

// Returns true if a token follows the one before it with nothing between them, not even a comment.
bool adjacent(const CssTokenArray* tokens, uint32_t index) {
    return (cssTokenFlags(tokens, index) & CssTokenFlag_Contiguous) != 0;
}

bool isDelim(const CssTokenArray* tokens, uint32_t index, uint32_t codePoint) {
    return cssTokenKind(tokens, index) == CssTokenKind_Delim && cssTokenDelim(tokens, index) == codePoint;
}

// Consumes a data type name from the '<' at `*pos` (css-properties-values-api-1/#consume-a-data-type-name).
bool consumeDataTypeName(const CssTokenArray* tokens, uint32_t* pos, uint32_t end, CssValueDef* out) {
    uint32_t at = *pos + 1;
    if (at + 1 >= end || cssTokenKind(tokens, at) != CssTokenKind_Ident || !adjacent(tokens, at) ||
            (cssTokenFlags(tokens, at) & CssTokenFlag_PlainText) == 0 ||
            !isDelim(tokens, at + 1, '>') || !adjacent(tokens, at + 1))
        return false;
    PrStringView name = cssTokenValueText(tokens, at);
    for (const SupportedName& supported : kSupportedNames) {
        if (name == supported.name) {
            *out = supported.type;
            *pos = at + 2;
            return true;
        }
    }
    return false;
}

// Consumes a syntax component at `*pos` (css-properties-values-api-1/#consume-a-syntax-component).
bool consumeComponent(const CssTokenArray* tokens, uint32_t* pos, uint32_t end, CssSyntaxDefinition* out) {
    CssSyntaxComponent component = {CssValueDef_Count, CssSyntaxMultiplier_None, 0, 0};
    if (isDelim(tokens, *pos, '<')) {
        if (!consumeDataTypeName(tokens, pos, end, &component.type))
            return false;
    } else if (cssTokenKind(tokens, *pos) == CssTokenKind_Ident) {
        // A CSS-wide keyword and `default` cannot name a component.
        PrCssKeyword keyword = cssTokenKeyword(tokens, *pos);
        if (cssIsCssWideKeyword(keyword) || keyword == PrCssKeyword_Default)
            return false;
        component.identStart = out->idents.size;
        cssValueAppend(&out->idents, cssTokenValueText(tokens, *pos));
        component.identSize = out->idents.size - component.identStart;
        ++*pos;
    } else {
        return false;
    }
    if (*pos < end && adjacent(tokens, *pos) && (isDelim(tokens, *pos, '+') || isDelim(tokens, *pos, '#'))) {
        // A list type is already multiplied (css-properties-values-api-1/#pre-multiplied-data-type-name).
        if (component.type == CssValueDef_TransformList)
            return false;
        component.multiplier = isDelim(tokens, *pos, '+') ? CssSyntaxMultiplier_Space : CssSyntaxMultiplier_Comma;
        ++*pos;
    }
    out->components.push(component);
    return true;
}

// Returns true if the tokens of `span` are a value that does not depend on the element for any registration
// (css-properties-values-api-1/#computationally-independent). Such a value has no substitution function, no length
// relative to a font or a container, and no random(), whose value depends on the element that it is used on
// (css-values-5/#random).
bool computationallyIndependent(const CssTokenArray* tokens, CssTokenSpan span) {
    for (uint32_t i = span.start; i < span.start + span.count; ++i) {
        CssTokenKind kind = cssTokenKind(tokens, i);
        if (kind == CssTokenKind_Function) {
            PrCssKeyword keyword = cssTokenKeyword(tokens, i);
            if (keyword == PrCssKeyword_Var || keyword == PrCssKeyword_Attr || keyword == PrCssKeyword_Random)
                return false;
        } else if (kind == CssTokenKind_Dimension) {
            PrCssUnit unit = cssTokenUnit(tokens, i);
            if ((unit >= PrCssUnit_Em && unit <= PrCssUnit_Rlh) || (unit >= PrCssUnit_Cqw && unit <= PrCssUnit_Cqmax))
                return false;
        }
    }
    return true;
}

// Parses the whole of `span` as one `component`, matched once, and adds its values to `pool`: an ident component's
// ident as an Ident, and a data type as a property's value of the type parses. Returns false, leaving the pool as it
// was, if the span does not match.
bool parseOnce(CssParser* parser, const CssSyntaxDefinition* definition, const CssSyntaxComponent& component,
        CssTokenSpan span, CssValuePool* pool) {
    const CssTokenArray* tokens = &parser->tokens;
    if (span.count == 0)
        return false;
    if (component.type == CssValueDef_Count) {
        if (span.count != 1 || cssTokenKind(tokens, span.start) != CssTokenKind_Ident)
            return false;
        uint32_t text = pool->text.count;
        CssTokenStream ts = {tokens, span.start, span.start + 1};
        uint32_t length = 0;
        uint32_t start = cssValuePoolAddTokenText(pool, &ts, span.start, &length);
        PrStringView ident = {definition->idents.data + component.identStart, component.identSize};
        if (PrStringView{pool->text.data + start, length} != ident) {
            pool->text.count = text;
            return false;
        }
        CssValueNode node{};
        node.kind = PrCssValueKind_Ident;
        node.next = 1;
        node.text.start = start;
        node.text.length = length;
        cssValuePoolAdd(pool, node);
        return true;
    }
    // The data type parses as a property's value does (css-values-5/#parse-with-a-syntax), with no node of its own.
    CssTokenStream stream = {tokens, span.start, span.start + span.count};
    uint32_t values = pool->values.count;
    uint32_t text = pool->text.count;
    CssValueSpan out = {};
    if (cssParseValue(kCssValueDefGrammarRoot[component.type], CssValueOwner_Element, &stream, pool, &parser->match, &out))
        return true;
    pool->values.count = values;
    pool->text.count = text;
    return false;
}

// Parses the whole of `span` as `component` under its multiplier, adding the span of each item's values to `items` and
// the values to `pool`. Returns false, leaving both as they were, if the span does not match.
bool parse(CssParser* parser, const CssSyntaxDefinition* definition, const CssSyntaxComponent& component,
        CssTokenSpan span, CssValuePool* pool, RawArray<CssValueSpan>* items) {
    const CssTokenArray* tokens = &parser->tokens;
    uint32_t values = pool->values.count;
    uint32_t text = pool->text.count;
    uint32_t count = items->count;
    auto item = [&](CssTokenSpan at) {
        uint32_t start = pool->values.count;
        if (!parseOnce(parser, definition, component, at, pool))
            return false;
        items->push(CssValueSpan{start, pool->values.count - start});
        return true;
    };
    auto fail = [&]() {
        pool->values.count = values;
        pool->text.count = text;
        items->count = count;
        return false;
    };
    if (component.multiplier == CssSyntaxMultiplier_None)
        return item(span) || fail();
    CssTokenStream ts = {tokens, span.start, span.start + span.count};
    while (true) {
        cssSkipWhitespace(&ts);
        if (ts.pos >= ts.end)
            return items->count != count || fail();
        CssTokenSpan at = {};
        if (component.multiplier == CssSyntaxMultiplier_Space) {
            if (!cssConsumeComponentValue(&ts, &at))
                return fail();
        } else {
            uint32_t comma = ts.end;
            if (!cssNextComma(&ts, &comma))
                comma = ts.end;
            at = cssTrimWhitespace(tokens, CssTokenSpan{ts.pos, comma - ts.pos});
            ts.pos = comma;
            if (comma < ts.end) {
                ++ts.pos;
                cssSkipWhitespace(&ts);
                if (ts.pos >= ts.end)
                    return fail();
            }
        }
        if (!item(at))
            return fail();
    }
}

// Tokenizes `value` into the parser's tokens and returns the span of the value without the whitespace around it.
CssTokenSpan tokenizeValue(CssParser* parser, PrStringView value) {
    cssTokenize(&parser->tokens, &parser->scratch, value);
    return cssTrimWhitespace(&parser->tokens, CssTokenSpan{0, cssTokenCount(&parser->tokens)});
}

// Returns true if the tokens of `span` are one CSS-wide keyword, which no syntax definition accepts.
bool isWideKeyword(const CssTokenArray* tokens, CssTokenSpan span) {
    return span.count == 1 && cssTokenKind(tokens, span.start) == CssTokenKind_Ident &&
        cssIsCssWideKeyword(cssTokenKeyword(tokens, span.start));
}

// Returns true if the tokens of `span` are a <declaration-value>?: no bad token and no unmatched bracket
// (css-syntax-3/#typedef-declaration-value).
bool isDeclarationValue(const CssTokenArray* tokens, CssTokenSpan span) {
    CssTokenStream ts = {tokens, span.start, span.start + span.count};
    CssTokenSpan consumed = {};
    if (span.count != 0 && (!cssConsumeDeclarationValue(&ts, &consumed) || ts.pos != ts.end))
        return false;
    for (uint32_t i = span.start; i < span.start + span.count; ++i) {
        CssTokenKind kind = cssTokenKind(tokens, i);
        if (kind == CssTokenKind_BadString || kind == CssTokenKind_BadUrl ||
                (cssTokenFlags(tokens, i) & CssTokenFlag_Unmatched) != 0)
            return false;
    }
    return true;
}

// Parses the tokens of `span` by `definition` into `out`, which is empty (cssSyntaxValueParse).
bool parseValue(CssParser* parser, const CssSyntaxDefinition* definition, CssTokenSpan span, CssSyntaxValue* out) {
    const CssTokenArray* tokens = &parser->tokens;
    if (isWideKeyword(tokens, span))
        return false;
    if (definition->universal)
        return isDeclarationValue(tokens, span);
    for (uint32_t i = 0; i < definition->components.count; ++i) {
        if (parse(parser, definition, definition->components.data[i], span, &out->pool, &out->items)) {
            out->component = &definition->components.data[i];
            return true;
        }
    }
    return false;
}

} // namespace

void cssSyntaxDefinitionReset(CssSyntaxDefinition* definition) {
    definition->components.reset();
    prTextBufferReset(&definition->idents);
    definition->universal = false;
}

void cssSyntaxDefinitionCopy(CssSyntaxDefinition* out, const CssSyntaxDefinition* definition) {
    out->components.append(definition->components.span());
    prTextBufferAppend(&out->idents, prTextBufferView(&definition->idents));
    out->universal = definition->universal;
}

bool cssSyntaxDefinitionParse(CssParser* parser, PrStringView text, CssSyntaxDefinition* out) {
    cssSyntaxDefinitionReset(out);
    cssTokenize(&parser->tokens, &parser->scratch, text);
    const CssTokenArray* tokens = &parser->tokens;
    CssTokenSpan span = cssTrimWhitespace(tokens, CssTokenSpan{0, cssTokenCount(tokens)});
    if (span.count == 0)
        return false;
    if (span.count == 1 && isDelim(tokens, span.start, '*')) {
        out->universal = true;
        return true;
    }
    uint32_t pos = span.start;
    uint32_t end = span.start + span.count;
    for (;;) {
        if (!consumeComponent(tokens, &pos, end, out))
            break;
        if (pos < end && cssTokenKind(tokens, pos) == CssTokenKind_Whitespace)
            ++pos;
        if (pos == end)
            return true;
        if (!isDelim(tokens, pos, '|'))
            break;
        ++pos;
        if (pos < end && cssTokenKind(tokens, pos) == CssTokenKind_Whitespace)
            ++pos;
        if (pos == end)
            break;
    }
    cssSyntaxDefinitionReset(out);
    return false;
}

bool cssSyntaxInitialValueValid(CssParser* parser, const CssSyntaxDefinition* definition, PrStringView value) {
    CssTokenSpan span = tokenizeValue(parser, value);
    if (!computationallyIndependent(&parser->tokens, span))
        return false;
    CssSyntaxValue parsed{};
    bool valid = parseValue(parser, definition, span, &parsed);
    cssSyntaxValueReset(&parsed);
    return valid;
}

bool cssSyntaxValueMatches(CssParser* parser, const CssSyntaxDefinition* definition, PrStringView value) {
    CssSyntaxValue parsed{};
    bool matched = cssSyntaxValueParse(parser, definition, value, &parsed);
    cssSyntaxValueReset(&parsed);
    return matched;
}

bool cssSyntaxValueParse(CssParser* parser, const CssSyntaxDefinition* definition, PrStringView value, CssSyntaxValue* out) {
    cssSyntaxValueReset(out);
    if (parseValue(parser, definition, tokenizeValue(parser, value), out))
        return true;
    cssSyntaxValueReset(out);
    return false;
}

void cssSyntaxValueReset(CssSyntaxValue* value) {
    cssValuePoolReset(&value->pool);
    value->items.reset();
    value->component = nullptr;
}

} // namespace pr_impl
