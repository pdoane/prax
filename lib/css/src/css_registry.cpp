#include "css/src/css_registry.h"

#include "pr/string_ops.h"

#include "css/src/css_parser.h"
#include "css/src/css_rule.h"
#include "css/src/css_serialize.h"
#include "css/src/css_unit.h"

namespace pr_impl {
namespace {

// Returns the font-relative units of a length unit (CssFontUnits), or none for any other unit.
CssFontUnits fontUnitsOf(PrCssUnit unit) {
    switch (unit) {
        case PrCssUnit_Em:
        case PrCssUnit_Ex:
        case PrCssUnit_Cap:
        case PrCssUnit_Ch:
        case PrCssUnit_Ic:
            return CssFontUnit_Element;
        case PrCssUnit_Lh:
            return CssFontUnit_LineHeight;
        case PrCssUnit_Rem:
        case PrCssUnit_Rex:
        case PrCssUnit_Rcap:
        case PrCssUnit_Rch:
        case PrCssUnit_Ric:
            return CssFontUnit_Root;
        case PrCssUnit_Rlh:
            return CssFontUnit_RootLineHeight;
        default:
            return 0;
    }
}

// Returns true if a value of `run` is relative to the viewport, at any depth.
bool readsViewport(CssValueRun run) {
    for (uint32_t i = 0; i < run.count; ++i) {
        if (run.values[i].kind == PrCssValueKind_Dimension && cssUnitViewportRelative(run.values[i].unit))
            return true;
    }
    return false;
}

// Writes the item separator of `component`'s multiplier.
void writeSeparator(const CssSyntaxComponent* component, PrTextBuffer* out) {
    prTextBufferAppend(out, component->multiplier == CssSyntaxMultiplier_Comma ? ", " : " ");
}

// Writes the computed value of the parsed `value` in `context`: each item computed by the type of its component and
// serialized, separated as its multiplier writes them.
void writeComputed(const CssSyntaxValue& value, const CssStyleContext& context, PrTextBuffer* out) {
    CssValuePool computed{};
    for (uint32_t i = 0; i < value.items.count; ++i) {
        if (i != 0)
            writeSeparator(value.component, out);
        CssValueRun item = cssValuePoolRun(&value.pool, value.items.data[i]);
        if (value.component->type == CssValueDef_Count) {
            cssSerializeValues(out, item);
            continue;
        }
        computed.values.count = 0;
        computed.text.count = 0;
        cssStyleComputeTyped(&computed, value.component->type, item, context);
        cssSerializeValues(out, cssValuePoolRun(&computed, CssValueSpan{0, computed.values.count}));
    }
    cssValuePoolReset(&computed);
}

// Makes `out`, which is empty, the value that `combine` makes of each pair of items of the parsed values `a` and `b`,
// item by item, and returns true. `combine` appends the item that a pair gives to `out`'s pool, or returns false if the
// pair does not combine. Leaves `out` empty, and returns false, unless both values match one component, of a type that
// interpolates, with as many items, and every pair combines.
template <typename Combine>
bool combineItems(const CssSyntaxValue& a, const CssSyntaxValue& b, CssSyntaxValue* out, Combine combine) {
    if (a.component == nullptr || a.component != b.component || !cssTypeInterpolates(a.component->type) ||
            a.items.count != b.items.count)
        return false;
    out->component = a.component;
    for (uint32_t i = 0; i < a.items.count; ++i) {
        uint32_t start = out->pool.values.count;
        if (!combine(&out->pool, a.component->type, cssValuePoolRun(&a.pool, a.items.data[i]),
                cssValuePoolRun(&b.pool, b.items.data[i]))) {
            cssSyntaxValueReset(out);
            return false;
        }
        out->items.push(CssValueSpan{start, out->pool.values.count - start});
    }
    return true;
}

// Removes the registration at `index`, moving the last into its place, and updates the index.
void removeAt(CssRegistry* registry, uint32_t index) {
    CssRegistration& removed = registry->registrations.data[index];
    registry->byName.erase(removed.hash, index);
    prRawStringReset(&removed.name);
    prRawStringReset(&removed.initial);
    cssSyntaxDefinitionReset(&removed.syntax);
    uint32_t last = registry->registrations.count - 1;
    if (index != last) {
        registry->byName.relocate(registry->registrations.data[last].hash, last, index);
        removed = registry->registrations.data[last];
    }
    registry->registrations.count = last;
}

// Adds `registration`, which the registry takes, in place of any registration of its name.
void put(CssRegistry* registry, const CssRegistration& registration) {
    PrStringView name = prRawStringView(&registration.name);
    auto named = [&](uint32_t k) { return prRawStringView(&registry->registrations.data[k].name) == name; };
    uint32_t at = registry->byName.find(registration.hash, named);
    if (at != kHashMissing)
        removeAt(registry, at);
    registry->byName.insert(registration.hash, registry->registrations.count);
    registry->registrations.push(registration);
}

// The descriptors of an @property rule, as text.
struct PropertyRule {
    PrTextBuffer name = {};
    PrStringView syntax;
    PrTextBuffer initial = {};
    bool hasInitial;
    bool inherits;
};

// Reads the descriptors of the @property rule `rule` into `out`. Returns false if the rule does not declare the syntax
// and the inheritance, which are required (css-properties-values-api-1/#at-property-rule).
bool readPropertyRule(const CssRuleData* rule, PropertyRule* out) {
    const CssDeclarationBlock* block = &rule->style;
    uint32_t syntax = cssDeclarationBlockFind(block, cssDescriptorDeclaredName(PrCssDescriptor_PropertySyntax));
    uint32_t inherits = cssDeclarationBlockFind(block, cssDescriptorDeclaredName(PrCssDescriptor_PropertyInherits));
    uint32_t initial = cssDeclarationBlockFind(block, cssDescriptorDeclaredName(PrCssDescriptor_PropertyInitialValue));
    if (syntax == block->count || inherits == block->count)
        return false;
    CssValueRun syntaxValue = cssDeclarationValue(block, &cssDeclarations(block)[syntax]);
    out->syntax = cssValueText(syntaxValue, syntaxValue.values);
    CssValueRun inheritsValue = cssDeclarationValue(block, &cssDeclarations(block)[inherits]);
    out->inherits = cssValueKeyword(inheritsValue.values) == PrCssKeyword_True;
    out->hasInitial = initial != block->count;
    if (out->hasInitial)
        cssSerializeDeclarationValue(&out->initial, block, &cssDeclarations(block)[initial]);
    cssSerializePrelude(&out->name, rule);
    return true;
}

// Returns the initial value of a read rule, which is the null view for none, and the empty view for an empty value.
PrStringView initialOf(const PropertyRule& rule) {
    if (!rule.hasInitial)
        return PrStringView{};
    PrStringView initial = prTextBufferView(&rule.initial);
    return initial.data != nullptr ? initial : "";
}

} // namespace

void cssRegistryReset(CssRegistry* registry) {
    for (uint32_t i = 0; i < registry->registrations.count; ++i) {
        CssRegistration& registration = registry->registrations.data[i];
        prRawStringReset(&registration.name);
        prRawStringReset(&registration.initial);
        cssSyntaxDefinitionReset(&registration.syntax);
    }
    registry->registrations.reset();
    registry->byName.reset();
}

const CssRegistration* PR_NULLABLE cssRegistryFind(const CssRegistry* registry, PrStringView name, uint32_t hash) {
    if (registry->registrations.count == 0)
        return nullptr;
    auto named = [&](uint32_t k) { return prRawStringView(&registry->registrations.data[k].name) == name; };
    uint32_t at = registry->byName.find(hash, named);
    return at == kHashMissing ? nullptr : &registry->registrations.data[at];
}

bool cssRegistryAdd(CssRegistry* registry, CssParser* parser, PrStringView name, PrStringView syntax,
        PrStringView initial, bool inherits) {
    if (!cssRegistrationValid(parser, syntax, initial))
        return false;
    CssRegistration registration{};
    registration.name = prRawStringCopy(name);
    registration.hash = cssCustomHash(name);
    registration.inherits = inherits;
    cssSyntaxDefinitionParse(parser, syntax, &registration.syntax);
    if (initial.data != nullptr && registration.syntax.universal) {
        registration.initial = prRawStringCopy(prStringTrim(initial));
    } else if (initial.data != nullptr) {
        // A computationally independent value reads no font, so it computes once, unless it reads the viewport.
        CssSyntaxValue parsed{};
        cssSyntaxValueParse(parser, &registration.syntax, initial, &parsed);
        registration.initialReadsViewport =
            readsViewport(cssValuePoolRun(&parsed.pool, CssValueSpan{0, parsed.pool.values.count}));
        PrTextBuffer computed{};
        if (registration.initialReadsViewport) {
            prTextBufferAppend(&computed, prStringTrim(initial));
        } else {
            CssStyleContext context{};
            context.font = kCssInitialFontBases;
            context.root = kCssInitialFontBases;
            writeComputed(parsed, context, &computed);
        }
        registration.initial = prRawStringCopy(prTextBufferView(&computed));
        prTextBufferReset(&computed);
        cssSyntaxValueReset(&parsed);
    }
    put(registry, registration);
    return true;
}

void cssRegistryAddAll(CssRegistry* registry, const CssRegistry* from) {
    for (uint32_t i = 0; i < from->registrations.count; ++i) {
        const CssRegistration& source = from->registrations.data[i];
        CssRegistration registration = source;
        registration.name = prRawStringCopy(prRawStringView(&source.name));
        registration.initial = prRawStringCopy(prRawStringView(&source.initial));
        registration.syntax = CssSyntaxDefinition{};
        cssSyntaxDefinitionCopy(&registration.syntax, &source.syntax);
        put(registry, registration);
    }
}

bool cssRegistrationValid(CssParser* parser, PrStringView syntax, PrStringView initial) {
    CssSyntaxDefinition definition{};
    bool valid = cssSyntaxDefinitionParse(parser, syntax, &definition);
    if (valid && initial.data == nullptr)
        valid = definition.universal;
    else if (valid)
        valid = cssSyntaxInitialValueValid(parser, &definition, initial);
    cssSyntaxDefinitionReset(&definition);
    return valid;
}

bool cssPropertyRuleValid(CssParser* parser, const CssRuleData* rule) {
    PropertyRule read{};
    bool valid = readPropertyRule(rule, &read) && cssRegistrationValid(parser, read.syntax, initialOf(read));
    prTextBufferReset(&read.name);
    prTextBufferReset(&read.initial);
    return valid;
}

void cssRegistryAddRule(CssRegistry* registry, CssParser* parser, const CssRuleData* rule) {
    PropertyRule read{};
    if (readPropertyRule(rule, &read)) {
        cssRegistryAdd(registry, parser, prStringTrim(prTextBufferView(&read.name)), read.syntax, initialOf(read),
            read.inherits);
    }
    prTextBufferReset(&read.name);
    prTextBufferReset(&read.initial);
}

CssFontUnits cssFontUnitsOf(CssValueRun run) {
    CssFontUnits units = 0;
    for (uint32_t i = 0; i < run.count; ++i) {
        if (run.values[i].kind == PrCssValueKind_Dimension)
            units |= fontUnitsOf(run.values[i].unit);
    }
    return units;
}

CssRegisteredValue cssRegistrationCompute(CssParser* parser, const CssRegistration* registration, PrStringView value,
        PrStringView base, const CssStyleContext& context, CssFontUnits deferred, CssFontUnits* units, PrTextBuffer* out) {
    *units = 0;
    CssSyntaxValue parsed{};
    if (!cssSyntaxValueParse(parser, &registration->syntax, value, &parsed))
        return CssRegisteredValue_Invalid;
    CssRegisteredValue result = CssRegisteredValue_Computed;
    if (registration->syntax.universal) {
        prTextBufferAppend(out, prStringTrim(value));
    } else {
        CssValueSpan whole{0, parsed.pool.values.count};
        *units = cssFontUnitsOf(cssValuePoolRun(&parsed.pool, whole));
        if ((*units & deferred) != 0) {
            prTextBufferAppend(out, prStringTrim(value));
            result = CssRegisteredValue_Deferred;
        } else {
            if (base.data != nullptr && cssValueRunHasNonLocalUrl(cssValuePoolRun(&parsed.pool, whole)))
                cssValueResolveUrls(&parsed.pool, whole, base);
            writeComputed(parsed, context, out);
        }
    }
    cssSyntaxValueReset(&parsed);
    return result;
}

bool cssRegistrationHasUrl(const CssRegistration* registration) {
    for (uint32_t i = 0; i < registration->syntax.components.count; ++i) {
        if (registration->syntax.components.data[i].type == CssValueDef_Url)
            return true;
    }
    return false;
}

bool cssRegistrationInitial(CssParser* parser, const CssRegistration* registration, const CssStyleContext& context,
        PrTextBuffer* out) {
    if (prRawStringIsNull(&registration->initial))
        return false;
    if (!registration->initialReadsViewport) {
        prTextBufferAppend(out, prRawStringView(&registration->initial));
        return true;
    }
    CssFontUnits units = 0;
    cssRegistrationCompute(parser, registration, prRawStringView(&registration->initial), PrStringView{}, context, 0,
        &units, out);
    return true;
}

bool cssRegisteredParse(CssParser* parser, const CssRegistration* registration, PrStringView value, CssSyntaxValue* out) {
    if (registration->syntax.universal || !cssSyntaxValueParse(parser, &registration->syntax, value, out))
        return false;
    if (cssTypeInterpolates(out->component->type))
        return true;
    cssSyntaxValueReset(out);
    return false;
}

void cssRegisteredWrite(const CssSyntaxValue& value, PrTextBuffer* out) {
    for (uint32_t i = 0; i < value.items.count; ++i) {
        if (i != 0)
            writeSeparator(value.component, out);
        cssSerializeValues(out, cssValuePoolRun(&value.pool, value.items.data[i]));
    }
}

bool cssRegisteredInterpolate(const CssSyntaxValue& from, const CssSyntaxValue& to, double progress,
        const CssInterpolationContext& context, CssSyntaxValue* out) {
    return combineItems(from, to, out, [&](CssValuePool* item, CssValueDef type, CssValueRun a, CssValueRun b) {
        return cssInterpolateTyped(item, type, a, b, progress, context);
    });
}

bool cssRegisteredComposite(const CssSyntaxValue& underlying, const CssSyntaxValue& value, PrCssComposite composite,
        const CssInterpolationContext& context, CssSyntaxValue* out) {
    return combineItems(underlying, value, out, [&](CssValuePool* item, CssValueDef type, CssValueRun a, CssValueRun b) {
        return cssCompositeTyped(item, type, a, b, composite, context);
    });
}

bool cssRegisteredAccumulate(const CssSyntaxValue& value, const CssSyntaxValue& final, uint64_t iteration,
        const CssInterpolationContext& context, CssSyntaxValue* out) {
    return combineItems(value, final, out, [&](CssValuePool* item, CssValueDef type, CssValueRun a, CssValueRun b) {
        return cssAccumulateTyped(item, type, a, b, iteration, context);
    });
}

bool cssRegistrationInterpolate(CssParser* parser, const CssRegistration* registration, PrStringView from,
        PrStringView to, double progress, const CssInterpolationContext& context, PrTextBuffer* out) {
    CssSyntaxValue a{};
    CssSyntaxValue b{};
    CssSyntaxValue between{};
    bool interpolates = cssRegisteredParse(parser, registration, from, &a) && cssRegisteredParse(parser, registration, to, &b) &&
        cssRegisteredInterpolate(a, b, progress, context, &between);
    if (interpolates)
        cssRegisteredWrite(between, out);
    cssSyntaxValueReset(&a);
    cssSyntaxValueReset(&b);
    cssSyntaxValueReset(&between);
    return interpolates;
}

} // namespace pr_impl
