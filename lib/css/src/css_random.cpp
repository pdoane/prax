#include "css/src/css_random.h"

#include "pr/float.h"
#include "pr/hash.h"
#include "pr/integer.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "css/src/css_keyword.h"
#include "css/src/css_math.h"

namespace pr_impl {
namespace {

// Seeds of the parts of a random cache name, which keep a part from standing for another.
constexpr uint64_t kDashedSeed = 0x243f6a8885a308d3ull;
constexpr uint64_t kNamedSeed = 0x13198a2e03707344ull;
constexpr uint64_t kElementSeed = 0xa4093822299f31d0ull;
constexpr uint64_t kDocumentSeed = 0x082efa98ec4e6c89ull;

// Returns the next index of the scope's property-index-scoped count, from 1.
uint32_t nextIndex(const CssRandomScope& scope) {
    return scope.index != nullptr ? ++*scope.index : 1;
}

// Appends the values of `run` from `begin` to `end` with their random functions' keys resolved (cssResolveRandom). Each
// container is given the size of its copy, and each calculation whose key it resolved is simplified again, so that it
// folds as one written with a `fixed` key does. Returns true if it resolved a key.
bool resolveRange(CssValuePool* out, CssValueRun run, uint32_t begin, uint32_t end, const CssRandomScope& scope,
        CssMathScratch* math) {
    bool resolved = false;
    for (uint32_t i = begin; i < end;) {
        const CssValueNode* value = &run.values[i];
        uint32_t size = value->next > 1 ? value->next : 1;
        uint32_t at = out->values.count;
        cssValuePoolAddRun(out, CssValueRun{value, 1, run.text});
        uint32_t first = i + 1;
        bool own = false;
        if (cssValueIsFunction(value, PrCssKeyword_Random)) {
            uint32_t keyEnd = first;
            while (keyEnd < i + size && cssIsRandomKeyPart(&run.values[keyEnd]))
                keyEnd += run.values[keyEnd].next > 1 ? run.values[keyEnd].next : 1;
            if (keyEnd < i + size && cssValueIsKeyword(&run.values[keyEnd], PrCssKeyword_Fixed)) {
                nextIndex(scope);
                // The value of `fixed` is the base itself, in [0, 1), once a random function within it resolves.
                uint32_t number = keyEnd + 1;
                uint32_t numberEnd = number + (run.values[number].next > 1 ? run.values[number].next : 1);
                cssValuePoolAddRun(out, CssValueRun{run.values + keyEnd, 1, run.text});
                uint32_t held = out->values.count;
                if (resolveRange(out, run, number, numberEnd, scope, math)) {
                    double base = cssRandomFixedBase(&out->values.data[held]);
                    if (!prF64IsNan(base)) {
                        out->values.count = held;
                        cssValuePoolAdd(out, cssNumberValue(PrCssValueKind_Number, PrCssUnit_Number, base));
                    }
                    own = true;
                }
                first = numberEnd;
            } else {
                double base = cssRandomKeyBase(CssValueRun{run.values + first, keyEnd - first, run.text}, scope);
                cssValuePoolAdd(out, cssKeywordValue(PrCssKeyword_Fixed));
                cssValuePoolAdd(out, cssNumberValue(PrCssValueKind_Number, PrCssUnit_Number, base));
                first = keyEnd;
                own = true;
            }
        }
        bool inner = false;
        if (size > 1 || own) {
            inner = resolveRange(out, run, first, i + size, scope, math);
            out->values.data[at].next = out->values.count - at;
        }
        if (inner && value->kind == PrCssValueKind_Math) {
            // The calculation is simplified in the place where it was parsed, and keeps the range that the place gave
            // it.
            CssValueAuxFlags aux = out->values.data[at].aux;
            const CssValueNode* held = &out->values.data[at];
            CssMathSlot slot{
                .category = cssValueMathCategory(held),
                .percentages = cssValueMathPercentages(held),
                .integer = cssValueMathInteger(held),
            };
            if (cssMathAdopt(out, at, slot, math))
                out->values.data[at].aux = aux;
        }
        resolved = resolved || own || inner;
        i += size;
    }
    return resolved;
}

} // namespace

bool cssIsRandomKeyPart(const CssValueNode* value) {
    if (value->kind == PrCssValueKind_Ident)
        return true;
    if (value->kind != PrCssValueKind_Keyword)
        return false;
    switch (cssValueKeyword(value)) {
        case PrCssKeyword_Auto:
        case PrCssKeyword_ElementScoped:
        case PrCssKeyword_PropertyScoped:
        case PrCssKeyword_PropertyIndexScoped:
            return true;
        default:
            return false;
    }
}

bool cssIsRandomKey(CssValueRun key) {
    bool dashed = false;
    bool named = false;
    for (uint32_t i = 0; i < key.count; i += key.values[i].next > 1 ? key.values[i].next : 1) {
        const CssValueNode* part = &key.values[i];
        if (part->kind != PrCssValueKind_Ident)
            continue;
        PrStringView text = cssValueText(key, part);
        if (!dashed && prStringStartsWith(text, "--")) {
            dashed = true;
        } else {
            if (named || !prStringStartsWith(text, "ua-"))
                return false;
            named = true;
        }
    }
    return true;
}

double cssRandomBase(const CssRandomScope& scope, PrStringView dashed, PrStringView named, bool element) {
    uint64_t name = prHashString(dashed, kDashedSeed);
    name = prHashFold(name ^ kNamedSeed, prHashString(named, kNamedSeed) | 1);
    if (element) {
        if (scope.readsElement != nullptr)
            *scope.readsElement = true;
        uint64_t id = uint64_t(reinterpret_cast<uintptr_t>(scope.element)) ^ uint64_t(scope.pseudo) << 56;
        name = prHashFold(name ^ kElementSeed, id | 1);
    }
    name = prHashFold(name ^ kDocumentSeed, uint64_t(reinterpret_cast<uintptr_t>(scope.document)) | 1);
    // The top 53 bits of a final mix are the base's fraction.
    return double(prHashFold(name, 0x2545f4914f6cdd1dull) >> 11) * 0x1.0p-53;
}

double cssRandomKeyBase(CssValueRun key, const CssRandomScope& scope) {
    PrStringView dashed{};
    PrStringView named{};
    bool element = key.count == 0;
    PrCssKeyword scoped = key.count == 0 ? PrCssKeyword_PropertyIndexScoped : PrCssKeyword_Unknown;
    for (uint32_t i = 0; i < key.count; i += key.values[i].next > 1 ? key.values[i].next : 1) {
        const CssValueNode* part = &key.values[i];
        if (part->kind == PrCssValueKind_Ident) {
            PrStringView text = cssValueText(key, part);
            if (prStringStartsWith(text, "--"))
                dashed = text;
            else
                named = text;
            continue;
        }
        switch (cssValueKeyword(part)) {
            case PrCssKeyword_Auto:
                element = true;
                scoped = PrCssKeyword_PropertyIndexScoped;
                break;
            case PrCssKeyword_ElementScoped:
                element = true;
                break;
            default:
                scoped = cssValueKeyword(part);
                break;
        }
    }
    uint32_t index = nextIndex(scope);
    if (scoped == PrCssKeyword_Unknown || named.size != 0)
        return cssRandomBase(scope, dashed, named, element);
    // The <random-ua-ident> that the key names, as simplifying it would (css-values-5/#random-simplify).
    PrTextBuffer ident{};
    prTextBufferAppend(&ident, scope.prefix);
    prTextBufferAppend(&ident, scope.property);
    if (scoped == PrCssKeyword_PropertyIndexScoped) {
        char digits[kPrU64TextMaxBytes];
        prTextBufferAppendChar(&ident, '-');
        prTextBufferAppend(&ident, PrStringView{digits, prU64Format(index, digits, 10)});
    }
    double base = cssRandomBase(scope, dashed, prTextBufferView(&ident), element);
    prTextBufferReset(&ident);
    return base;
}

double cssRandomFixedBase(const CssValueNode* number) {
    const CssValueNode* value = number->kind == PrCssValueKind_Math ? number + 1 : number;
    if (value->kind != PrCssValueKind_Number && value->kind != PrCssValueKind_Integer)
        return kPrF64Nan;
    return prF64Clamp(value->number, 0, 1 - 0x1.0p-53);
}

bool cssHoldsRandom(CssValueRun run) {
    for (uint32_t i = 0; i < run.count; ++i) {
        if (!cssValueIsFunction(&run.values[i], PrCssKeyword_Random))
            continue;
        uint32_t end = i + run.values[i].next;
        uint32_t k = i + 1;
        while (k < end && cssIsRandomKeyPart(&run.values[k]))
            k += run.values[k].next > 1 ? run.values[k].next : 1;
        if (k == end || !cssValueIsKeyword(&run.values[k], PrCssKeyword_Fixed))
            return true;
    }
    return false;
}

void cssResolveRandom(CssValuePool* out, CssValueRun run, const CssRandomScope& scope) {
    CssMathScratch math{};
    resolveRange(out, run, 0, run.count, scope, &math);
    cssMathScratchReset(&math);
}

} // namespace pr_impl
