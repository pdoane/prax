// Keyframes: the values that a keyframe effect moves through, whether a @keyframes rule gives them or a script does.
//
// css-animations-1 - https://drafts.csswg.org/css-animations-1/
// css-animations-2 - https://drafts.csswg.org/css-animations-2/
// scroll-animations-1 - https://drafts.csswg.org/scroll-animations-1/
// web-animations-1 - https://drafts.csswg.org/web-animations-1/

#include "css/src/css_keyframes.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/text_buffer.h"

#include "css/src/css_parse.h"
#include "css/src/css_shorthand.h"
#include "css/src/css_style.h"
#include "css/src/css_syntax.h"

namespace pr_impl {

namespace {

// Returns the value that the block declares for `property`, or an empty run if it declares none.
CssValueRun declared(const CssDeclarationBlock* block, PrCssProperty property) {
    const CssDeclaration* declarations = cssDeclarations(block);
    for (uint32_t i = block->count; i-- != 0;) {
        if (declarations[i].property == property)
            return cssDeclarationValue(block, &declarations[i]);
    }
    return CssValueRun{};
}

CssKeyframes* newKeyframes() {
    CssKeyframes* keyframes = allocZeroed<CssKeyframes>();
    keyframes->references = 1;
    return keyframes;
}

// Returns true if the keyframe of a @keyframes rule is at `offset`, or the timeline offset `range` and `offset` if
// `range` is not normal, with the easing `easing` and the composite operation `composite`. `offset` is a timeline
// offset's percentage.
bool sameGroup(const CssKeyframeRecord& frame, PrCssKeyword range, double offset, CssValueRun easing,
        PrCssComposite composite) {
    bool at = frame.range == range && (range == PrCssKeyword_Normal ? frame.offset == offset : frame.rangeOffset == offset);
    return at && frame.composite == composite && cssValueRunEquals(cssValueListRun(&frame.easing), easing);
}

// The precedence of a script keyframe's property where the longhands that it sets, once flow-relative ones map to
// physical ones, are those of another: a longhand overrides a shorthand, a physical property a flow-relative one, and a
// shorthand of fewer longhands one of more. web-animations-1/#calculating-computed-keyframes ranks the number of
// longhands before the physical properties, but the web platform tests (css/css-logical/animation-001.html) rank them
// as here, so that margin overrides margin-inline. A custom property sets no longhand.
struct Precedence {
    bool longhand;
    bool physical;
    uint32_t longhands;                 // of a shorthand
};

Precedence precedenceOf(PrStringView name) {
    PrCssProperty property = cssPropertyFromText(name);
    if (property >= PrCssProperty_Count)
        return Precedence{.longhand = true, .physical = true, .longhands = 0};
    CssPropertyList longhands = cssPropertyLonghands(property);
    bool physical = !cssIsFlowRelative(property);
    for (uint32_t l = 0; l < longhands.count; ++l)
        physical = physical && !cssIsFlowRelative(longhands.data[l]);
    return Precedence{.longhand = longhands.count == 0, .physical = physical, .longhands = longhands.count};
}

// Returns true if the IDL attribute name of the property `a` sorts before that of `b` by code points: the name that
// cssom-1/#css-property-to-idl-attribute gives without its lowercase first flag, as -webkit-line-clamp is
// WebkitLineClamp (web-animations-1/#animation-property-name-to-idl-attribute-name).
bool idlBefore(PrStringView a, PrStringView b) {
    // Returns the code point of the IDL name at `*at` in `name`, and moves `*at` past it, or returns 0 at its end.
    auto next = [](PrStringView name, size_t* at) -> uint32_t {
        bool upper = false;
        while (*at < name.size && name.data[*at] == '-') {
            upper = true;
            ++*at;
        }
        if (*at == name.size)
            return 0;
        char c = name.data[(*at)++];
        return uint32_t(uint8_t(upper && c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c));
    };
    size_t i = 0;
    size_t k = 0;
    for (;;) {
        uint32_t x = next(a, &i);
        uint32_t y = next(b, &k);
        if (x != y || x == 0)
            return x < y;
    }
}

// Returns true if the property `a` of a script keyframe gives way to `b` where both set a longhand, and so declares it
// before `b`, where the later declaration wins.
bool yields(PrStringView a, PrStringView b) {
    Precedence x = precedenceOf(a);
    Precedence y = precedenceOf(b);
    if (x.longhand != y.longhand)
        return y.longhand;
    if (x.physical != y.physical)
        return y.physical;
    if (x.longhands != y.longhands)
        return x.longhands > y.longhands;
    // Of two shorthands of as many longhands, the one whose IDL name sorts first wins.
    return idlBefore(b, a);
}

} // namespace

PrCssComposite cssKeyframeComposite(PrCssComposite composite, PrCssComposite effect) {
    switch (composite) {
        case PrCssComposite_Replace: return PrCssComposite_Replace;
        case PrCssComposite_Add: return PrCssComposite_Add;
        case PrCssComposite_Accumulate: return PrCssComposite_Accumulate;
        default: return effect;
    }
}

CssKeyframes* cssKeyframesCompile(const CssRuleData* rule, PrStringView base, const PrDomNode* PR_NULLABLE tree) {
    CssKeyframes* keyframes = newKeyframes();
    keyframes->tree = tree;
    if (base.data != nullptr)
        keyframes->base = prRawStringCopy(base);
    for (uint32_t c = 0; c < rule->children.count; ++c) {
        const CssRuleData* frame = rule->children.data[c];
        if (frame->kind != CssRuleDataKind_Keyframe)
            continue;
        const CssDeclarationBlock* block = &frame->style;
        CssValueRun easing = declared(block, PrCssProperty_AnimationTimingFunction);
        CssValueRun composite = declared(block, PrCssProperty_AnimationComposition);
        PrCssComposite operation = composite.count != 0 ? cssCompositeFromValue(composite) : PrCssComposite_Auto;
        // The selectors are the percentages and keywords anywhere in the prelude's productions. A range name and the
        // percentage after it are one timeline offset.
        CssValueRun offsets = cssValueListRun(&frame->prelude);
        PrCssKeyword range = PrCssKeyword_Normal;
        for (uint32_t i = 0; i < offsets.count; ++i) {
            const CssValueNode* offset = &offsets.values[i];
            double at = -1;
            PrCssKeyword named = PrCssKeyword_Normal;
            if (offset->kind == PrCssValueKind_Keyword) {
                PrCssKeyword keyword = cssValueKeyword(offset);
                at = keyword == PrCssKeyword_From ? 0 : keyword == PrCssKeyword_To ? 1 : -1;
                range = at < 0 ? keyword : PrCssKeyword_Normal;
            } else if (offset->kind == PrCssValueKind_Percentage) {
                named = range;
                at = named == PrCssKeyword_Normal ? offset->number / 100 : offset->number;
                range = PrCssKeyword_Normal;
            }
            if (named == PrCssKeyword_Normal && !(at >= 0 && at <= 1))
                continue;
            // A keyframe rule with the same selector, easing and composite operation as an earlier one adds its block
            // to that keyframe, which moves to the later rule's place.
            uint32_t group = 0;
            while (group < keyframes->frames.count &&
                    !sameGroup(keyframes->frames.data[group], named, at, easing, operation))
                ++group;
            cssRuleDataRetain(const_cast<CssRuleData*>(frame));
            if (group != keyframes->frames.count) {
                CssKeyframeRecord merged = keyframes->frames.data[group];
                merged.later.push(frame);
                keyframes->frames.erase(group);
                keyframes->frames.push(merged);
                continue;
            }
            CssKeyframeRecord& made = keyframes->frames.emplace();
            made = CssKeyframeRecord{};
            made.offset = named == PrCssKeyword_Normal ? at : kPrF64Nan;
            made.computedOffset = made.offset;
            made.range = named;
            made.rangeOffset = named == PrCssKeyword_Normal ? 0 : at;
            made.style = block;
            made.easing = easing.count != 0 ? cssValueListCopy(easing) : CssValueList{};
            made.composite = operation;
            made.rule = frame;
        }
    }
    return keyframes;
}

CssKeyframesError cssKeyframesFromInput(const CssKeyframeInput* inputs, uint32_t count,
        CssKeyframes* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    // The given offsets are each in [0, 1], and in order. Timeline offsets are in any order.
    double last = 0;
    for (uint32_t i = 0; i < count; ++i) {
        double offset = inputs[i].offset;
        if (prF64IsNan(offset) || inputs[i].range != PrCssKeyword_Normal)
            continue;
        if (!(offset >= 0 && offset <= 1) || offset < last)
            return CssKeyframesError_Offset;
        last = offset;
    }
    CssKeyframes* keyframes = newKeyframes();
    for (uint32_t i = 0; i < count; ++i) {
        const CssKeyframeInput& input = inputs[i];
        CssKeyframeRecord& made = keyframes->frames.emplace();
        made = CssKeyframeRecord{};
        bool timeline = input.range != PrCssKeyword_Normal;
        made.offset = timeline ? kPrF64Nan : input.offset;
        made.range = input.range;
        made.rangeOffset = timeline ? input.rangeOffset : 0;
        made.composite = input.composite;
        if (input.easing.data != nullptr && !cssParseEasing(input.easing, &made.easing)) {
            cssKeyframesRelease(keyframes);
            return CssKeyframesError_Easing;
        }
        // The properties parse as one block, in which a value that does not parse is dropped as it would be in a style
        // attribute. Of the block's declarations that set a longhand, or that map to one physical longhand as the
        // effect computes them, the last wins, so that the properties are declared in the order of their precedence.
        RawArray<uint32_t> order;
        for (uint32_t k = 0; k < input.propertyCount; ++k) {
            const PrCssKeyframeProperty& property = input.properties[k];
            made.given.push(CssKeyframeGiven{prRawStringCopy(property.name), prRawStringCopy(property.value)});
            uint32_t at = order.count;
            order.push(k);
            for (; at != 0 && yields(property.name, input.properties[order.data[at - 1]].name); --at)
                order.data[at] = order.data[at - 1];
            order.data[at] = k;
        }
        PrTextBuffer text{};
        for (uint32_t k : order) {
            const PrCssKeyframeProperty& property = input.properties[k];
            prTextBufferAppend(&text, property.name);
            prTextBufferAppend(&text, ":");
            prTextBufferAppend(&text, property.value);
            prTextBufferAppend(&text, ";");
        }
        cssDeclarationBlockParse(&made.owned, prTextBufferView(&text), nullptr, CssOrigin_Author);
        prTextBufferReset(&text);
        order.reset();
    }
    // The blocks are in place once the array no longer grows.
    for (uint32_t i = 0; i < keyframes->frames.count; ++i)
        keyframes->frames.data[i].style = &keyframes->frames.data[i].owned;

    // web-animations-1/#compute-missing-keyframe-offsets: the first keyframe is at 0 and the last at 1 unless they say
    // otherwise, and the keyframes between two with offsets are spaced evenly between them. The keyframes with timeline
    // offsets take no part (web-animations-2/#keyframe-offset-type), and keep NaN until their animation resolves them.
    RawArray<CssKeyframeRecord*> spaced;
    for (uint32_t i = 0; i < count; ++i) {
        CssKeyframeRecord& frame = keyframes->frames.data[i];
        if (frame.range != PrCssKeyword_Normal) {
            frame.computedOffset = kPrF64Nan;
            continue;
        }
        frame.computedOffset = !prF64IsNan(inputs[i].computedOffset) ? inputs[i].computedOffset : frame.offset;
        spaced.push(&frame);
    }
    CssKeyframeRecord** frames = spaced.data;
    uint32_t n = spaced.count;
    if (n > 1 && prF64IsNan(frames[0]->computedOffset))
        frames[0]->computedOffset = 0;
    if (n > 0 && prF64IsNan(frames[n - 1]->computedOffset))
        frames[n - 1]->computedOffset = 1;
    uint32_t previous = 0;
    for (uint32_t i = 1; i < n; ++i) {
        if (prF64IsNan(frames[i]->computedOffset))
            continue;
        double from = frames[previous]->computedOffset;
        double to = frames[i]->computedOffset;
        for (uint32_t k = previous + 1; k < i; ++k)
            frames[k]->computedOffset = from + (to - from) * double(k - previous) / double(i - previous);
        previous = i;
    }
    spaced.reset();
    *out = keyframes;
    return CssKeyframesError_None;
}

void cssKeyframesRetain(CssKeyframes* keyframes) {
    ++keyframes->references;
}

void cssKeyframesRelease(CssKeyframes* PR_NULLABLE keyframes) {
    if (keyframes == nullptr || --keyframes->references != 0)
        return;
    for (uint32_t i = 0; i < keyframes->frames.count; ++i) {
        CssKeyframeRecord& frame = keyframes->frames.data[i];
        cssValueListReset(&frame.easing);
        cssDeclarationBlockReset(&frame.owned);
        for (uint32_t k = 0; k < frame.given.count; ++k) {
            prRawStringReset(&frame.given.data[k].name);
            prRawStringReset(&frame.given.data[k].value);
        }
        frame.given.reset();
        cssRuleDataRelease(const_cast<CssRuleData*>(frame.rule));
        for (uint32_t k = 0; k < frame.later.count; ++k)
            cssRuleDataRelease(const_cast<CssRuleData*>(frame.later.data[k]));
        frame.later.reset();
    }
    keyframes->frames.reset();
    prRawStringReset(&keyframes->base);
    prMemoryFree(keyframes);
}

uint32_t cssKeyframeBlockCount(const CssKeyframeRecord& frame) {
    return 1 + frame.later.count;
}

const CssDeclarationBlock* cssKeyframeBlock(const CssKeyframeRecord& frame, uint32_t index) {
    return index == 0 ? frame.style : &frame.later.data[index - 1]->style;
}

bool cssKeyframeOverridden(const CssKeyframeRecord& frame, uint32_t index, PrCssProperty property, PrStringView name) {
    for (uint32_t b = index + 1; b < cssKeyframeBlockCount(frame); ++b) {
        const CssDeclarationBlock* block = cssKeyframeBlock(frame, b);
        const CssDeclaration* declarations = cssDeclarations(block);
        for (uint32_t d = 0; d < block->count; ++d) {
            const CssDeclaration& declaration = declarations[d];
            if (declaration.important || declaration.descriptor != PrCssDescriptor_None)
                continue;
            if (property == PrCssProperty_Count) {
                if (declaration.property == PrCssProperty_Count && cssDeclarationName(block, &declaration) == name)
                    return true;
                continue;
            }
            if (declaration.property == property)
                return true;
            if (declaration.property >= PrCssProperty_Count)
                continue;
            CssPropertyList longhands = cssPropertyLonghands(declaration.property);
            for (uint32_t l = 0; l < longhands.count; ++l) {
                if (longhands.data[l] == property)
                    return true;
            }
        }
    }
    return false;
}

bool cssKeyframesDeclare(const CssKeyframes* keyframes, PrCssProperty property) {
    for (uint32_t i = 0; i < keyframes->frames.count; ++i) {
        const CssKeyframeRecord& frame = keyframes->frames.data[i];
        for (uint32_t b = 0; b < cssKeyframeBlockCount(frame); ++b) {
            const CssDeclarationBlock* block = cssKeyframeBlock(frame, b);
            const CssDeclaration* declarations = cssDeclarations(block);
            for (uint32_t d = 0; d < block->count; ++d) {
                if (declarations[d].property == property)
                    return true;
            }
        }
    }
    return false;
}

bool cssKeyframesHaveRanges(const CssKeyframes* keyframes) {
    for (uint32_t i = 0; i < keyframes->frames.count; ++i) {
        if (keyframes->frames.data[i].range != PrCssKeyword_Normal)
            return true;
    }
    return false;
}

bool cssIsTimelineRangeName(PrCssKeyword keyword) {
    switch (keyword) {
        case PrCssKeyword_Cover:
        case PrCssKeyword_Contain:
        case PrCssKeyword_Entry:
        case PrCssKeyword_Exit:
        case PrCssKeyword_EntryCrossing:
        case PrCssKeyword_ExitCrossing:
        case PrCssKeyword_Scroll:
            return true;
        default:
            return false;
    }
}

bool cssParseTimelineOffset(PrStringView text, PrCssKeyword* range, double* percent) {
    // A timeline offset is the form of a <keyframe-selector> with a range name and a percentage.
    CssTokenScratch scratch{};
    CssTokenArray tokens{};
    cssTokenize(&tokens, &scratch, text);
    CssTokenStream all = cssStream(&tokens);
    CssTokenStream ts = cssSubStream(&all, cssStreamTrimmed(&all));
    CssParseContext context{nullptr};
    CssValuePool pool{};
    CssMatchState state{};
    CssValueSpan span{};
    bool found = false;
    if (cssParseProduction(CssValueDef_KeyframeSelector, &ts, &context, &pool, &state, &span)) {
        CssValueRun run = cssValuePoolRun(&pool, span);
        *range = PrCssKeyword_Normal;
        for (uint32_t i = 0; i < run.count; ++i) {
            if (run.values[i].kind == PrCssValueKind_Keyword)
                *range = cssValueKeyword(&run.values[i]);
            else if (run.values[i].kind == PrCssValueKind_Percentage)
                *percent = run.values[i].number;
        }
        found = cssIsTimelineRangeName(*range) && prF64IsFinite(*percent);
    }
    cssMatchStateReset(&state);
    cssValuePoolReset(&pool);
    cssTokenArrayReset(&tokens);
    cssTokenScratchReset(&scratch);
    return found;
}

bool cssParseEasing(PrStringView text, CssValueList* out) {
    // animation-timing-function takes a list of easing functions, whose single item is one.
    PrTextBuffer declaration{};
    prTextBufferAppend(&declaration, "animation-timing-function:");
    prTextBufferAppend(&declaration, text);
    CssDeclarationBlock block{};
    cssDeclarationBlockParse(&block, prTextBufferView(&declaration), nullptr, CssOrigin_Author);
    prTextBufferReset(&declaration);
    CssValueRun value = declared(&block, PrCssProperty_AnimationTimingFunction);
    bool one = value.count != 0 && cssListItems(value).count == 1;
    // A CSS-wide keyword is a valid declaration but no easing function.
    if (one && value.count == 1 && value.values[0].kind == PrCssValueKind_Keyword &&
            cssIsCssWideKeyword(cssValueKeyword(value.values)))
        one = false;
    if (one)
        *out = cssValueListCopy(value);
    cssDeclarationBlockReset(&block);
    return one;
}

} // namespace pr_impl
