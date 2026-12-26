// How a presentation runs a document's animations: the CSS animations and transitions that its styles name, the
// keyframes of every effect computed for its targets' styles, and the values that the effects apply over those styles.
//
// css-transitions-1 - https://drafts.csswg.org/css-transitions-1/
// css-transitions-2 - https://drafts.csswg.org/css-transitions-2/
// css-animations-1 - https://drafts.csswg.org/css-animations-1/
// css-animations-2 - https://drafts.csswg.org/css-animations-2/
// web-animations-1 - https://drafts.csswg.org/web-animations-1/

#include "css/src/css_animate.h"

#include "pr/alloc.h"
#include "pr/bitset.h"
#include "pr/float.h"
#include "pr/sort.h"
#include "pr/string_ops.h"

#include "css/src/css_animation.h"
#include "css/src/css_cascade.h"
#include "css/src/css_keyword.h"
#include "css/src/css_parse.h"
#include "css/src/css_presentation.h"
#include "css/src/css_property.h"
#include "css/src/css_random.h"
#include "css/src/css_root.h"
#include "css/src/css_serialize.h"
#include "css/src/css_shorthand.h"
#include "dom/src/dom_flat.h"
#include "dom/src/dom_node.h"
#include "dom/src/dom_top_layer.h"

namespace pr_impl {

namespace {

CssValueRun listRun(const CssValueList& list) {
    return cssValueListRun(&list);
}

// Returns the element that originates `target`: the target itself, or the element of a pseudo-element.
const PrDomElement* originOf(const PrDomNode* target) {
    while (target->type == DomTargetType_PseudoElement)
        target = target->parent;
    return static_cast<const PrDomElement*>(target);
}

// Returns the pseudo-element that `target` is, or CssPseudo_None for an element.
CssPseudo pseudoOf(const PrDomNode* target) {
    if (target->type != DomTargetType_PseudoElement)
        return CssPseudo_None;
    return static_cast<const CssPresentationPseudo*>(target)->pseudo;
}

bool displaysNone(const CssComputedStyle* style) {
    CssValueRun display = cssComputedValue(style, PrCssProperty_Display);
    for (uint32_t i = 0; i < display.count; ++i) {
        if (cssValueIsKeyword(&display.values[i], PrCssKeyword_None))
            return true;
    }
    return false;
}

CssAnimations& animationsOf(const PrCssPresentation* presentation) {
    return cssAnimations(presentation->document);
}

// Returns the effects that target `target`, or null if none does.
const RawArray<PrCssKeyframeEffect*>* PR_NULLABLE effectsOf(const PrCssPresentation* presentation, const PrDomNode* target) {
    const CssAnimations& animations = animationsOf(presentation);
    uint32_t at = cssAnimatedTarget(animations, originOf(target), pseudoOf(target));
    return at != kHashMissing ? &animations.targets.data[at].effects : nullptr;
}

// Returns the effects that target `target` that animations play, in composite order, in `out`.
void stackOf(const PrCssPresentation* presentation, const PrDomNode* target, RawArray<PrCssKeyframeEffect*>& out) {
    out.clear();
    if (const RawArray<PrCssKeyframeEffect*>* effects = effectsOf(presentation, target))
        out.append(effects->data, effects->count);
    sortItems(out.span(), [](PrCssKeyframeEffect* x, PrCssKeyframeEffect* y) {
        return cssAnimationBefore(x->animation, y->animation);
    });
}

// Returns the CSS animation or transition that the presentation runs on `target` for which `match` returns true, or
// null.
template <typename Match>
PrCssAnimation* PR_NULLABLE ownedOf(PrCssPresentation* presentation, const PrDomNode* target, Match match) {
    if (const RawArray<PrCssKeyframeEffect*>* effects = effectsOf(presentation, target)) {
        for (uint32_t i = 0; i < effects->count; ++i) {
            PrCssAnimation* a = effects->data[i]->animation;
            if (a->owner == presentation && match(a))
                return a;
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------
// CSS events (css-animations-2/#events, css-transitions-2/#transition-events)

// Queues an event of a CSS animation or transition for the next rendering update, if a window dispatches them.
void queueCssEvent(PrCssAnimation* animation, PrStringView type, double elapsedMilliseconds, double scheduled) {
    CssAnimations& animations = cssAnimations(animation->document);
    if (!animations.recordsEvents || animation->effect == nullptr || animation->effect->target == nullptr)
        return;
    PrDomElement* element = animation->effect->target;
    domNodeHold(element);
    prCssAnimationRetain(animation);
    bool transition = animation->kind == PrCssAnimationKind_Transition;
    animations.events.push(CssAnimateEvent{
        .target = element,
        .animation = animation,
        .type = type,
        .kind = PrDomEventKind(transition ? PrDomEventKind_Transition : PrDomEventKind_Animation),
        .pseudo = animation->effect->pseudo,
        .name = prRawStringCopy(prCssAnimationName(animation)),
        .elapsedTime = elapsedMilliseconds / 1000,
        .currentTime = kPrF64Nan,
        .timelineTime = kPrF64Nan,
        .scheduled = scheduled,
    });
}

// The phase that the event tables compare: idle without a current time, and otherwise the effect's.
AnimationPhase eventPhaseOf(const PrCssAnimation* animation) {
    if (animation->effect == nullptr)
        return AnimationPhase_Idle;
    switch (cssAnimationComputedTiming(animation).phase) {
        case PrLayoutEffectPhase_Before: return AnimationPhase_Before;
        case PrLayoutEffectPhase_Active: return AnimationPhase_Active;
        case PrLayoutEffectPhase_After: return AnimationPhase_After;
        default: return AnimationPhase_Idle;
    }
}

// The start and end of the active interval that elapsed times report, clamped to the active duration.
double intervalStart(const PrLayoutEffectTiming& t, double active) {
    return prF64Max(prF64Min(-t.delay, active), 0);
}

double intervalEnd(const PrLayoutEffectTiming& t, double active) {
    return prF64Max(prF64Min(t.endDelay + active, active), 0);
}

// The time on the document's timeline at which the animation's time is `local`, or NaN.
double timelineAt(const PrCssAnimation* animation, double local) {
    if (prF64IsNan(animation->playback.startTime) || animation->playback.rate == 0)
        return kPrF64Nan;
    return cssAnimationDocumentTime(animation, animation->playback.startTime + local / animation->playback.rate);
}

// Queues the events of a CSS animation or transition whose phase or iteration changed since its events last ran.
void findCssEvents(PrCssAnimation* animation) {
    if (animation->owner == nullptr || animation->effect == nullptr)
        return;
    AnimationPhase now = eventPhaseOf(animation);
    AnimationPhase was = animation->eventPhase;
    double iteration = now == AnimationPhase_Active ? cssAnimationComputedTiming(animation).currentIteration : kPrF64Nan;
    if (now == was && (now != AnimationPhase_Active || iteration == animation->eventIteration))
        return;
    const PrLayoutEffectTiming t = cssEffectUsedTiming(animation->effect);
    PrLayoutComputedTiming computed = cssAnimationComputedTiming(animation);
    double active = computed.activeDuration;
    double from = intervalStart(t, active);
    double to = intervalEnd(t, active);
    double start = timelineAt(animation, t.delay + from);
    double end = timelineAt(animation, t.delay + to);
    if (animation->kind == PrCssAnimationKind_Transition) {
        if (was == AnimationPhase_Idle) {
            queueCssEvent(animation, "transitionrun", from, timelineAt(animation, 0));
            if (now == AnimationPhase_Active || now == AnimationPhase_After)
                queueCssEvent(animation, "transitionstart", from, start);
            if (now == AnimationPhase_After)
                queueCssEvent(animation, "transitionend", to, end);
        } else if (was == AnimationPhase_Before) {
            if (now == AnimationPhase_Active || now == AnimationPhase_After)
                queueCssEvent(animation, "transitionstart", from, start);
            if (now == AnimationPhase_After)
                queueCssEvent(animation, "transitionend", to, end);
        } else if (was == AnimationPhase_Active) {
            if (now == AnimationPhase_After)
                queueCssEvent(animation, "transitionend", to, end);
            else if (now == AnimationPhase_Before)
                queueCssEvent(animation, "transitionend", from, start);
        } else if (was == AnimationPhase_After) {
            if (now == AnimationPhase_Active)
                queueCssEvent(animation, "transitionstart", to, end);
            else if (now == AnimationPhase_Before) {
                queueCssEvent(animation, "transitionstart", to, end);
                queueCssEvent(animation, "transitionend", from, start);
            }
        }
    } else {
        double duration = t.duration;
        bool forwards = animation->playback.rate >= 0;
        if ((was == AnimationPhase_Idle || was == AnimationPhase_Before) && now == AnimationPhase_Active) {
            queueCssEvent(animation, "animationstart", from, start);
        } else if ((was == AnimationPhase_Idle || was == AnimationPhase_Before) && now == AnimationPhase_After) {
            queueCssEvent(animation, "animationstart", from, start);
            queueCssEvent(animation, "animationend", to, end);
        } else if (was == AnimationPhase_Active && now == AnimationPhase_Before) {
            queueCssEvent(animation, "animationend", from, start);
        } else if (was == AnimationPhase_Active && now == AnimationPhase_Active) {
            // An iteration ends: the elapsed time is where the iteration that was current begins.
            double turn = forwards ? iteration - t.iterationStart : animation->eventIteration + 1 - t.iterationStart;
            double elapsed = prF64Max(turn * duration, 0);
            queueCssEvent(animation, "animationiteration", elapsed, timelineAt(animation, t.delay + elapsed));
        } else if (was == AnimationPhase_Active && now == AnimationPhase_After) {
            queueCssEvent(animation, "animationend", to, end);
        } else if (was == AnimationPhase_After && now == AnimationPhase_Active) {
            queueCssEvent(animation, "animationstart", to, end);
        } else if (was == AnimationPhase_After && now == AnimationPhase_Before) {
            queueCssEvent(animation, "animationstart", to, end);
            queueCssEvent(animation, "animationend", from, start);
        }
    }
    animation->eventPhase = now;
    animation->eventIteration = iteration;
}

// ---------------------------------------------------------------------------------------------------------------------
// Keyframes

// The contexts that the target's keyframe values compute in. They match the contexts that the cascade uses for the font
// group. `font-size` is relative to the parent's font, `line-height` to the target's font size and the parent's line
// height, and the other properties to the target's font. The root-relative lengths of the root element advance the same
// way, starting from the initial font.
struct KeyframeContext {
    CssStyleContext fontSize;
    CssStyleContext lineHeight;
    CssStyleContext own;
    const CssComputedStyle* PR_NULLABLE parent;     // the style that inherit takes its values from
    const CssComputedStyle* style;                  // the target's style, whose font the keyframes are relative to

    // The target and its presentation, which compute the style that revert rolls back to the first time that a keyframe
    // needs it. The context holds a reference to that style.
    PrCssPresentation* presentation;
    const PrDomNode* target;
    CssAnimateContext animation;
    const CssComputedStyle* PR_NULLABLE reverted;

    // The target's computed custom properties, which supply the values of the var() references in keyframe values.
    const CssCustomProperties* PR_NULLABLE custom;

    // Whether the target's base style is rendered in the top layer, which the style that revert rolls back to is too.
    bool topLayer;

    const CssStyleContext& of(PrCssProperty property) const {
        return property == PrCssProperty_FontSize ? fontSize : property == PrCssProperty_LineHeight ? lineHeight : own;
    }
};

KeyframeContext keyframeContext(const CssComputedStyle* base, const CssAnimateContext& c) {
    CssStyleContext context{};
    context.font = c.parent != nullptr ? cssStyleFontBases(c.parent) : kCssInitialFontBases;
    context.root = c.parent != nullptr ? c.rootFont : kCssInitialFontBases;
    context.parentWeight = c.parent != nullptr ? cssStyleFontWeight(c.parent) : 400;
    context.parentColor = c.parent != nullptr ? cssStyleColor(c.parent, kCssDefaultColorEnvironment) : PrColor{0, 0, 0, 1};
    context.viewport = c.viewport;
    KeyframeContext contexts{
        .fontSize = context,
        .lineHeight = context,
        .own = context,
        .parent = c.parent,
        .style = base,
        .presentation = nullptr,
        .target = nullptr,
        .animation = c,
        .reverted = nullptr,
        .custom = base->custom,
        .topLayer = (base->flags & CssStyleFlag_TopLayer) != 0,
    };
    contexts.lineHeight.font = cssFontBases(cssStyleFontSize(base), context.font.lh);
    contexts.own.font = cssStyleFontBases(base);
    if (c.parent == nullptr) {
        contexts.lineHeight.root = cssFontBases(contexts.lineHeight.font.em, context.root.lh);
        contexts.lineHeight.rootIsFont = true;
        contexts.own.root = contexts.own.font;
        contexts.own.rootIsFont = true;
    }
    return contexts;
}

// Returns the style that revert in a keyframe rolls back to: the animation origin and the author origin together roll
// back to the user agent's (css-cascade-5/#default).
const CssComputedStyle* revertedStyle(KeyframeContext& context) {
    if (context.reverted == nullptr) {
        PrCssPresentation* r = context.presentation;
        CssCascadeInput input{
            .element = originOf(context.target),
            .parent = context.animation.parent,
            .rootFont = context.animation.rootFont,
            .viewport = context.animation.viewport,
            .fresh = true,
            .matched = nullptr,
            .pseudo = pseudoOf(context.target),
            .userAgentOnly = true,
        };
        // The top layer's rules are the user agent's (css-position-4/#top-styling), which revert keeps.
        input.inTopLayer = input.pseudo == CssPseudo_None && domInTopLayer(input.element);
        input.topLayer = context.topLayer;
        context.reverted = cssCascadeStyle(&r->rules, &r->threads.data[0].builder, &r->threads.data[0].scratch, input);
    }
    return context.reverted;
}

// Returns the effect's own `interpolation`: with the interpolate-size that the effect keeps, once it is set.
CssInterpolationContext effectInterpolation(const PrCssKeyframeEffect* effect,
        const CssInterpolationContext& interpolation) {
    CssInterpolationContext own = interpolation;
    if (effect->sizeKeywords != CssEffectSizeKeywords_Unset)
        own.sizeKeywords = effect->sizeKeywords == CssEffectSizeKeywords_Allowed;
    return own;
}

CssEffectSizeKeywords sizeKeywordsOf(bool allowed) {
    return allowed ? CssEffectSizeKeywords_Allowed : CssEffectSizeKeywords_Numeric;
}

// Computes the effect's keyframes for the target into the effect (css-animations-1/#keyframes,
// web-animations-1/#computing-property-values). A keyframe that declares no composite operation takes the effect's.
void computeKeyframes(PrCssKeyframeEffect* effect, KeyframeContext& context) {
    if (effect->sizeKeywords == CssEffectSizeKeywords_Unset) {
        CssValueRun size = cssComputedValue(context.style, PrCssProperty_InterpolateSize);
        effect->sizeKeywords = sizeKeywordsOf(cssValueRunKeyword(size) == PrCssKeyword_AllowKeywords);
    }
    cssValuePoolReset(&effect->values);
    effect->frames.clear();
    effect->customFrames.clear();
    effect->customProperties.clear();
    prTextBufferClear(&effect->customText);
    cssCustomPropertiesRelease(effect->custom);
    effect->custom = context.custom;
    if (effect->custom != nullptr)
        cssCustomPropertiesRetain(effect->custom);
    effect->substitutes = false;
    effect->inheritsReset = false;
    effect->readsFont = false;
    cssComputedStyleRelease(effect->font);
    effect->font = nullptr;
    effect->computed = true;
    effect->placement = cssKeyframePlacement(effect);
    if (effect->keyframes == nullptr)
        return;
    // Each value records whether it read the target's font group or line height, as a value relative to them does, or a
    // flow-relative longhand that the font group's writing mode and direction map. addValue starts it over for each.
    bool readsFont = false;
    // True while the values of a declaration that substitutes the target's custom properties are added.
    bool substituting = false;
    PrCssKeyword writingMode = cssComputedFirstKeyword(context.style, PrCssProperty_WritingMode);
    PrCssKeyword direction = cssComputedFirstKeyword(context.style, PrCssProperty_Direction);
    context.own.readsFont = &readsFont;
    context.lineHeight.readsFont = &readsFont;
    // A keyframe of a custom property, as runs of the effect's custom text and values, which grow as the keyframes are
    // computed.
    struct Custom {
        double offset;
        uint32_t hash;
        uint32_t name;
        uint32_t nameSize;
        uint32_t value;
        uint32_t valueSize;
        CssValueSpan easing;
        PrCssComposite composite;
        PrCssKeyword keyword;
    };
    RawArray<Custom> custom;
    const RawArray<CssKeyframeRecord>& frames = effect->keyframes->frames;
    // The keyframes' relative URLs resolve against their style sheet's URL, as a declaration's do.
    PrStringView sheetUrl = prRawStringView(&effect->keyframes->base);
    CssValuePool resolved{};
    CssValuePool randomized{};
    CssValuePool counted{};
    // The keyframes' tree-counting functions give the target's integers, as the target's declarations do, counted by
    // the presentation's counter for keyframes from the shadow tree of the keyframes, if they are of one. What they
    // read of the structure restyles the target as its siblings change, which computes its keyframes again.
    struct CountedTarget {
        CssSiblingCounter* counter;
        const PrDomElement* element;
        const PrDomNode* PR_NULLABLE tree;
        RawArray<CssStructureRead> structure;
    } target{.counter = &context.presentation->keyframeSiblings, .element = originOf(context.target),
        .tree = effect->keyframes->tree, .structure = {}};
    CssTreeCounting counting{
        .count = [](void* PR_NULLABLE state, PrCssKeyword function) {
            CountedTarget& t = *static_cast<CountedTarget*>(state);
            return cssSiblingCount(t.counter, t.element, t.tree, function, &t.structure);
        },
        .state = &target,
    };
    for (uint32_t c = 0; c < frames.count; ++c) {
        const CssKeyframeRecord& frame = frames.data[c];
        // A timeline offset that the animation's timeline does not place gives no keyframe.
        double offset = cssKeyframeComputedOffset(effect, frame, nullptr);
        if (prF64IsNan(offset))
            continue;
        CssValueSpan easing{0, 0};
        if (frame.easing.count != 0)
            easing = cssValuePoolAddRun(&effect->values, listRun(frame.easing));
        PrCssComposite composite = cssKeyframeComposite(frame.composite, effect->composite);
        // The keyframe's blocks cascade in order: a later block's value of a property wins over an earlier one's.
        uint32_t at = 0;
        uint32_t blocks = cssKeyframeBlockCount(frame);
        uint32_t first = effect->frames.count;
        // Adds the keyframe's value `run` of the longhand `property`. A flow-relative longhand is the physical one that
        // it maps to in the target, by its writing mode and direction, which are of its font group
        // (web-animations-1/#calculating-computed-keyframes). Of the keyframe's values of a longhand, the last wins, as
        // the keyframe's blocks and their declarations cascade in order.
        auto addValue = [&](PrCssProperty property, CssValueRun run) {
            readsFont = false;
            bool inheritsReset = false;
            if (cssIsFlowRelative(property)) {
                property = cssPhysicalProperty(property, writingMode, direction);
                readsFont = true;
            }
            // A property that does not animate is ignored (css-animations-1/#keyframes).
            if (cssStyleSlot(property).group == CssStyleGroup_Count || !bitsetTest(kCssPropertyAnimatable, property))
                return;
            uint32_t start = effect->values.values.count;
            bool base = false;
            PrCssKeyword keyword = cssValueRunKeyword(run);
            bool wide = run.count == 1 && run.values[0].kind == PrCssValueKind_Keyword &&
                cssIsCssWideKeyword(cssValueKeyword(run.values));
            // Plain legacy, which initial and unset give too, computes to the parent's justify-items if that is legacy
            // (css-align-3/#valdef-justify-items-legacy).
            bool legacy = keyword == PrCssKeyword_Legacy || keyword == PrCssKeyword_Initial ||
                keyword == PrCssKeyword_Unset;
            if (property == PrCssProperty_JustifyItems && legacy && context.parent != nullptr &&
                    context.parent->legacyItems != CssLegacyItems_None) {
                CssValueNode nodes[2];
                cssValuePoolAddRun(&effect->values, cssLegacyItemsValue(context.parent->legacyItems, nodes));
                inheritsReset = true;
            } else if (wide) {
                // initial, inherit and unset give the values that they give in a declaration. revert gives the user
                // agent's value, and revert-layer and revert-rule the base value.
                bool inherits = keyword == PrCssKeyword_Inherit ||
                    (keyword == PrCssKeyword_Unset && bitsetTest(kCssPropertyInherited, property));
                if (keyword == PrCssKeyword_RevertLayer || keyword == PrCssKeyword_RevertRule) {
                    base = true;
                } else if (keyword == PrCssKeyword_Revert) {
                    cssValuePoolAddRun(&effect->values, cssComputedValue(revertedStyle(context), property));
                } else if (inherits && context.parent != nullptr) {
                    cssValuePoolAddRun(&effect->values, cssComputedValue(context.parent, property));
                    inheritsReset = !bitsetTest(kCssPropertyInherited, property);
                } else {
                    cssStyleComputeInitial(&effect->values, property, context.of(property));
                }
            } else if (sheetUrl.data != nullptr && cssValueRunHasNonLocalUrl(run)) {
                resolved.values.count = 0;
                resolved.text.count = 0;
                CssValueSpan span = cssValuePoolAddRun(&resolved, run);
                cssValueResolveUrls(&resolved, span, sheetUrl);
                cssStyleComputeValue(&effect->values, property, cssValuePoolRun(&resolved, span), context.of(property));
            } else {
                cssStyleComputeValue(&effect->values, property, run, context.of(property));
            }
            // A name that a value of keyframes in a shadow tree holds is a reference into that tree.
            if (!wide && effect->keyframes->tree != nullptr && property == PrCssProperty_FontFamily)
                cssScopeFamilies(&effect->values, start, &context.presentation->rules, effect->keyframes->tree);
            else if (!wide && effect->keyframes->tree != nullptr)
                cssValuePoolScopeTree(&effect->values, start, property, effect->keyframes->tree);
            CssValueSpan value{start, effect->values.values.count - start};
            CssAnimateKeyframe made{
                .offset = offset,
                .property = property,
                .value = value,
                .easing = easing,
                .composite = composite,
                .base = base,
                .readsFont = readsFont,
                .inheritsReset = inheritsReset,
                .substitutes = substituting,
            };
            for (uint32_t k = first; k < effect->frames.count; ++k) {
                if (effect->frames.data[k].property == property) {
                    effect->frames.data[k] = made;
                    return;
                }
            }
            effect->frames.push(made);
        };
        for (; at < blocks; ++at) {
            const CssDeclarationBlock* block = cssKeyframeBlock(frame, at);
            const CssDeclaration* declarations = cssDeclarations(block);
            for (uint32_t d = 0; d < block->count; ++d) {
                const CssDeclaration* declaration = &declarations[d];
                PrCssProperty property = declaration->property;
                // Important declarations in a keyframe are ignored (css-animations-1/#keyframes).
                if (declaration->important || declaration->descriptor != PrCssDescriptor_None)
                    continue;
                CssValueRun run = cssDeclarationValue(block, declaration);
                // A custom property's value is kept as written, which the cascade computes.
                if (property == PrCssProperty_Count) {
                    PrStringView name = cssDeclarationName(block, declaration);
                    if (at + 1 < blocks && cssKeyframeOverridden(frame, at, property, name))
                        continue;
                    PrCssKeyword keyword = cssCustomWideKeyword(run);
                    PrStringView value{""};
                    if (keyword == PrCssKeyword_Count && run.count != 0 && cssValueHasText(run.values[0].kind))
                        value = cssValueText(run, run.values);
                    Custom& k = custom.emplace();
                    k = Custom{
                        .offset = offset,
                        .hash = cssCustomHash(name),
                        .name = effect->customText.size,
                        .nameSize = uint32_t(name.size),
                        .value = effect->customText.size + uint32_t(name.size),
                        .valueSize = uint32_t(value.size),
                        .easing = easing,
                        .composite = composite,
                        .keyword = keyword,
                    };
                    prTextBufferAppend(&effect->customText, name);
                    prTextBufferAppend(&effect->customText, value);
                    continue;
                }
                if (property > PrCssProperty_Count || run.count == 0)
                    continue;
                if (declaration->treeCounting) {
                    counted.values.count = 0;
                    counted.text.count = 0;
                    cssResolveTreeCounting(&counted, run, counting);
                    run = cssValuePoolRun(&counted, CssValueSpan{0, counted.values.count});
                }
                // A keyframe's random functions take their base values for the target, as the target's declarations do.
                if (declaration->random) {
                    randomized.values.count = 0;
                    randomized.text.count = 0;
                    CssRandomScope scope{
                        .element = originOf(context.target),
                        .pseudo = uint32_t(pseudoOf(context.target)),
                        .document = context.presentation->document,
                        .property = cssPropertyName(property),
                        .prefix = "ua-",
                        .index = nullptr,
                        .readsElement = nullptr,
                    };
                    cssResolveRandom(&randomized, run, scope);
                    run = cssValuePoolRun(&randomized, CssValueSpan{0, randomized.values.count});
                }
                CssPropertySpan longhands = kCssPropertyLonghands[property];
                // A value that holds arbitrary substitution functions is substituted with the target's custom
                // properties and parsed again, and each longhand that the declaration sets takes the result. A longhand
                // whose value is invalid at computed-value time computes as unset
                // (css-values-5/#invalid-at-computed-value-time).
                if (run.values[0].kind == PrCssValueKind_Tokens) {
                    auto addDeclared = [](void* add, PrCssProperty longhand, CssValueRun value) {
                        const CssValueNode unset = cssKeywordValue(PrCssKeyword_Unset);
                        if (value.count == 0)
                            value = CssValueRun{&unset, 1, nullptr};
                        (*static_cast<decltype(addValue)*>(add))(longhand, value);
                    };
                    CssCascadeScratch* scratch = &context.presentation->threads.data[0].scratch;
                    const CssCustomProperties* parentCustom = context.parent != nullptr ? context.parent->custom : nullptr;
                    substituting = true;
                    cssCascadeDeclaredValues(scratch, block, declaration, context.custom, parentCustom,
                        context.of(property), originOf(context.target), pseudoOf(context.target), counting, addDeclared,
                        &addValue);
                    substituting = false;
                    continue;
                }
                // A shorthand's values come as its longhands, except a CSS-wide keyword, which the shorthand keeps and
                // which gives each of its longhands that keyword.
                if (longhands.count == 0) {
                    addValue(property, run);
                } else if (run.count == 1 && run.values[0].kind == PrCssValueKind_Keyword &&
                        cssIsCssWideKeyword(cssValueKeyword(run.values))) {
                    for (uint32_t l = 0; l < longhands.count; ++l)
                        addValue(kCssPropertyRuns[longhands.start + l], run);
                }
            }
        }
    }
    // Insertion keeps keyframes of equal offsets in their order.
    for (uint32_t i = 1; i < effect->frames.count; ++i) {
        CssAnimateKeyframe moving = effect->frames.data[i];
        uint32_t k = i;
        for (; k != 0 && effect->frames.data[k - 1].offset > moving.offset; --k)
            effect->frames.data[k] = effect->frames.data[k - 1];
        effect->frames.data[k] = moving;
    }
    // The custom keyframes' values resolve against the keyframes' URL, which the effect's text holds after theirs.
    uint32_t sheetUrlAt = effect->customText.size;
    if (sheetUrl.data != nullptr)
        prTextBufferAppend(&effect->customText, sheetUrl);
    // The custom keyframes go by name, and then by offset, each keeping its order among equal offsets.
    const char* text = effect->customText.data;
    auto before = [&](const Custom& a, const Custom& b) {
        PrStringView x{text + a.name, a.nameSize};
        PrStringView y{text + b.name, b.nameSize};
        if (a.hash != b.hash || x != y)
            return cssCustomBefore(a.hash, x, b.hash, y);
        return a.offset < b.offset;
    };
    for (uint32_t i = 1; i < custom.count; ++i) {
        Custom moving = custom.data[i];
        uint32_t k = i;
        for (; k != 0 && before(moving, custom.data[k - 1]); --k)
            custom.data[k] = custom.data[k - 1];
        custom.data[k] = moving;
    }
    effect->customFrames.reserve(custom.count);
    for (uint32_t i = 0; i < custom.count; ++i) {
        const Custom& k = custom.data[i];
        PrStringView name{text + k.name, k.nameSize};
        if (effect->customProperties.count == 0 || effect->customProperties.last().name != name)
            effect->customProperties.push(CssAnimateCustomProperty{name, k.hash, i, 0});
        ++effect->customProperties.last().count;
        effect->customFrames.push(CssCustomKeyframe{
            .offset = k.offset,
            .value = PrStringView{text + k.value, k.valueSize},
            .base = sheetUrl.data != nullptr ? PrStringView{text + sheetUrlAt, sheetUrl.size} : PrStringView{},
            .easing = cssValuePoolRun(&effect->values, k.easing),
            .composite = k.composite,
            .keyword = k.keyword,
            .computed = false,
        });
    }
    custom.reset();
    cssValuePoolReset(&resolved);
    cssValuePoolReset(&randomized);
    cssValuePoolReset(&counted);
    cssPresentationReadStructure(context.presentation, target.structure.span());
    target.structure.reset();
    context.own.readsFont = nullptr;
    context.lineHeight.readsFont = nullptr;
    // What the values read is what the keyframes that the effect keeps read.
    for (const CssAnimateKeyframe& frame : effect->frames) {
        effect->readsFont = effect->readsFont || frame.readsFont;
        effect->inheritsReset = effect->inheritsReset || frame.inheritsReset;
        effect->substitutes = effect->substitutes || frame.substitutes;
    }
    if (effect->readsFont) {
        effect->font = context.style;
        cssComputedStyleRetain(effect->font);
    }
}

// The most keyframes of one property that an effect's value reads.
constexpr uint32_t kEffectFrames = 32;

// Returns the number of times that the effect accumulates its last keyframe's value onto its keyframes at `timing`: the
// iterations before the current one if its iteration composite operation is accumulate, and otherwise none. A count
// past 2^53, past which a double holds no odd integer, is held there.
uint64_t iterationsBefore(const PrCssKeyframeEffect* effect, const PrLayoutComputedTiming& timing) {
    if (effect->iterationComposite != PrCssComposite_Accumulate || !prF64IsFinite(timing.currentIteration) ||
            timing.currentIteration < 1)
        return 0;
    constexpr double kMost = 9007199254740992.0;
    return uint64_t(prF64Min(timing.currentIteration, kMost));
}

// Appends the effect's value of `property` at `timing` over `underlying`, which stands in at the offsets that no
// keyframe gives (web-animations-1/#the-effect-value-of-a-keyframe-animation-effect). A keyframe that adds or
// accumulates is composited onto `underlying` before the keyframes interpolate. An effect whose iteration composite
// operation is accumulate then accumulates its last keyframe's value onto the keyframes once for each iteration before
// the current one (web-animations-2/#the-effect-value-of-a-keyframe-animation-effect). Returns false if no keyframe
// gives the property.
bool addEffectValue(CssValuePool* out, const PrCssKeyframeEffect* effect, PrCssProperty property,
        const PrLayoutComputedTiming& timing, CssValueRun underlying, CssValueRun base, const CssInterpolationContext& context) {
    CssInterpolationContext interpolation = effectInterpolation(effect, context);
    struct Frame {
        double offset;
        CssValueRun value;
        CssValueRun easing;
        CssValueSpan composited;
        bool pooled;
    };
    Frame frames[kEffectFrames];
    uint32_t count = 0;
    bool any = false;
    CssValueRun none{nullptr, 0, nullptr};
    CssValuePool composited{};
    for (uint32_t i = 0; i < effect->frames.count && count + 1 < kEffectFrames; ++i) {
        const CssAnimateKeyframe& k = effect->frames.data[i];
        if (k.property != property)
            continue;
        if (!any && k.offset > 0)
            frames[count++] = Frame{0, underlying, none, {}, false};
        any = true;
        Frame frame{
            k.offset, k.base ? base : cssValuePoolRun(&effect->values, k.value),
            cssValuePoolRun(&effect->values, k.easing), {}, false,
        };
        if (k.composite != PrCssComposite_Replace) {
            uint32_t start = composited.values.count;
            cssComposite(&composited, property, underlying, frame.value, k.composite, interpolation);
            frame.composited = CssValueSpan{start, composited.values.count - start};
            frame.pooled = true;
        }
        frames[count++] = frame;
    }
    if (!any)
        return false;
    if (frames[count - 1].offset < 1)
        frames[count++] = Frame{1, underlying, none, {}, false};
    for (uint32_t i = 0; i < count; ++i) {
        if (frames[i].pooled)
            frames[i].value = cssValuePoolRun(&composited, frames[i].composited);
    }
    double offsets[kEffectFrames];
    for (uint32_t i = 0; i < count; ++i)
        offsets[i] = frames[i].offset;
    CssKeyframePair pair = cssKeyframePair(offsets, count, timing.progress);
    CssValueRun from = frames[pair.from].value;
    CssValueRun to = frames[pair.to].value;
    CssValuePool accumulated{};
    uint64_t iteration = iterationsBefore(effect, timing);
    if (iteration != 0) {
        CssValueRun final = frames[count - 1].value;
        cssAccumulateIterations(&accumulated, property, from, final, iteration, interpolation);
        uint32_t split = accumulated.values.count;
        cssAccumulateIterations(&accumulated, property, to, final, iteration, interpolation);
        from = cssValuePoolRun(&accumulated, CssValueSpan{0, split});
        to = cssValuePoolRun(&accumulated, CssValueSpan{split, accumulated.values.count - split});
    }
    if (pair.last)
        cssValuePoolAddRun(out, to);
    else
        cssInterpolate(out, property, from, to,
            cssKeyframeEase(frames[pair.from].easing, listRun(effect->defaultEasing), pair.local), interpolation);
    cssValuePoolReset(&accumulated);
    cssValuePoolReset(&composited);
    return true;
}

// Records that the property's value is the span of the scratch pool, replacing an earlier override.
void override(CssAnimations& a, PrCssProperty property, CssValueSpan span) {
    for (uint32_t i = 0; i < a.overridden.count; ++i) {
        if (a.overridden.data[i] == property) {
            a.overrides.data[i] = span;
            return;
        }
    }
    a.overridden.push(property);
    a.overrides.push(span);
}

// Returns the value of `property` that the effects below have given so far, or `base`.
CssValueRun underlyingOf(const CssAnimations& a, PrCssProperty property, CssValueRun base) {
    for (uint32_t i = 0; i < a.overridden.count; ++i) {
        if (a.overridden.data[i] == property)
            return cssValuePoolRun(&a.scratch, a.overrides.data[i]);
    }
    return base;
}

// Records in `a`'s overrides the values that the effects of `stack` give over `base` to the properties that the cascade
// reads (cssCascadeReads) if `cascaded` is true, and to those that apply over the computed style otherwise: those of
// the animation origin if `transitions` is false, each over what those below it give, and those of the transitions over
// `base` otherwise. An animation leaves a property that an important declaration of `base` sets. The composited effects
// apply only if `composited` is true or the presentation composites none. Returns true if an effect that applies
// animates a property whose value is inherited from a reset one.
bool addEffectValues(const PrCssPresentation* presentation, CssAnimations& a,
        const RawArray<PrCssKeyframeEffect*>& stack, const CssComputedStyle* base, bool transitions, bool composited,
        bool cascaded, const CssInterpolationContext& interpolation) {
    bool inheritsReset = false;
    for (const PrCssKeyframeEffect* effect : stack) {
        const PrCssAnimation* animation = effect->animation;
        bool transition = animation->kind == PrCssAnimationKind_Transition && animation->owner != nullptr;
        if (transition != transitions || !effect->computed ||
                (animation->composited && presentation->compositing && !composited) ||
                animation->replaceState == PrCssReplaceState_Removed)
            continue;
        PrLayoutComputedTiming timing = cssAnimationComputedTiming(animation);
        if (prF64IsNan(timing.progress))
            continue;
        inheritsReset = inheritsReset || effect->inheritsReset;
        for (uint32_t k = 0; k < effect->frames.count; ++k) {
            PrCssProperty property = effect->frames.data[k].property;
            if (cssCascadeReads(property) != cascaded || (!transition && cssStyleIsImportant(base, property)))
                continue;
            bool seen = false;
            for (uint32_t j = 0; j < k && !seen; ++j)
                seen = effect->frames.data[j].property == property;
            if (seen)
                continue;
            CssValueRun under = cssComputedValue(base, property);
            CssValueRun underlying = transition ? under : underlyingOf(a, property, under);
            // The underlying run may refer to the scratch pool, which grows as the value is added. It is copied first.
            CssValuePool held{};
            if (underlying.values != under.values) {
                cssValuePoolAddRun(&held, underlying);
                underlying = cssValuePoolRun(&held, CssValueSpan{0, held.values.count});
            }
            uint32_t start = a.scratch.values.count;
            if (addEffectValue(&a.scratch, effect, property, timing, underlying, under, interpolation))
                override(a, property, CssValueSpan{start, a.scratch.values.count - start});
            cssValuePoolReset(&held);
        }
    }
    return inheritsReset;
}

// Returns true if the effect animates a property that the cascade reads (cssCascadeReads).
bool animatesRead(const PrCssKeyframeEffect* effect) {
    for (const CssAnimateKeyframe& frame : effect->frames) {
        if (cssCascadeReads(frame.property))
            return true;
    }
    return false;
}

// Returns true if the effect's keyframes read a font or line height other than those of `style`. The groups are
// interned, so that the same values are the same group.
bool readsOtherFont(const PrCssKeyframeEffect* effect, const CssComputedStyle* style) {
    if (!effect->readsFont)
        return false;
    const CssComputedStyle* font = effect->font;
    return font->groups[CssStyleGroup_Font] != style->groups[CssStyleGroup_Font] ||
        cssStyleFontBases(font).lh != cssStyleFontBases(style).lh;
}

// Collects into `out`, with their runs in `pool`, the values that the effects of `stack` give over `base` to the
// properties that the cascade reads: the animation origin's, then the transitions'. Each is a computed value, from
// which the cascade derives what it derives from a declared one: an absolutely positioned box whose display is given as
// block is block-level for its static position, whatever display it was declared with.
void collectCascadeValues(const PrCssPresentation* presentation, CssAnimations& a,
        const RawArray<PrCssKeyframeEffect*>& stack, const CssComputedStyle* base, RawArray<CssAnimatedCascadeValue>& out,
        CssValuePool& pool) {
    out.clear();
    pool.values.count = 0;
    pool.text.count = 0;
    // No property that the cascade reads is a color, so that their interpolation reads no color environment.
    CssInterpolationContext interpolation = cssStyleInterpolationContext(base, kCssDefaultColorEnvironment);
    for (int pass = 0; pass < 2; ++pass) {
        a.scratch.values.count = 0;
        a.scratch.text.count = 0;
        a.overridden.clear();
        a.overrides.clear();
        addEffectValues(presentation, a, stack, base, pass == 1, false, true, interpolation);
        for (uint32_t o = 0; o < a.overridden.count; ++o) {
            PrCssProperty property = a.overridden.data[o];
            CssValueRun run = cssValuePoolRun(&a.scratch, a.overrides.data[o]);
            out.push(CssAnimatedCascadeValue{
                .property = property,
                .transition = pass == 1,
                .value = cssValuePoolAddRun(&pool, run),
            });
        }
    }
    a.overridden.clear();
    a.overrides.clear();
}

// Returns true if the lists of values that the cascade reads, each with the pool of its runs, are the same.
bool sameCascadeValues(const RawArray<CssAnimatedCascadeValue>& a, const CssValuePool& aPool,
        const RawArray<CssAnimatedCascadeValue>& b, const CssValuePool& bPool) {
    if (a.count != b.count)
        return false;
    for (uint32_t k = 0; k < a.count; ++k) {
        const CssAnimatedCascadeValue& x = a.data[k];
        const CssAnimatedCascadeValue& y = b.data[k];
        if (x.property != y.property || x.transition != y.transition ||
                !cssValueRunEquals(cssValuePoolRun(&aPool, x.value), cssValuePoolRun(&bPool, y.value)))
            return false;
    }
    return true;
}

// Makes `block` declare the values of `values`, whose runs `pool` holds, of the transition origin if `transition` is
// true and of the animation origin otherwise. Returns `block`, or null if it declares none.
const CssDeclarationBlock* PR_NULLABLE declareCascadeValues(const RawArray<CssAnimatedCascadeValue>& values,
        const CssValuePool& pool, bool transition, CssDeclarationBlock* block) {
    cssDeclarationBlockReset(block);
    bool any = false;
    for (const CssAnimatedCascadeValue& value : values) {
        if (value.transition != transition)
            continue;
        CssEditResult result = cssDeclarationBlockSetValue(block, cssPropertyDeclaredName(value.property),
            cssValuePoolRun(&pool, value.value), false, false, nullptr);
        // A computed value of each such property is one of its declared values.
        PR_ASSERT(result != CssEditResult_Rejected);
        (void)result;
        any = true;
    }
    return any ? block : nullptr;
}

// Returns true if the effect is a transition of overlay. The user agent's important rules decide overlay, which only a
// transition overrides (css-position-4/#overlay).
bool transitionsOverlay(const PrCssKeyframeEffect* effect) {
    const PrCssAnimation* animation = effect->animation;
    if (animation == nullptr || animation->kind != PrCssAnimationKind_Transition || animation->owner == nullptr)
        return false;
    for (const CssAnimateKeyframe& frame : effect->frames) {
        if (frame.property == PrCssProperty_Overlay)
            return true;
    }
    return false;
}

// Returns the overlay that the effects of `stack` give the target over the overlay of its base style `base`, as
// cssAnimateApply gives it: that of the last transition of overlay, over the base.
PrCssKeyword animatedOverlay(const PrCssPresentation* presentation, const RawArray<PrCssKeyframeEffect*>& stack,
        const CssComputedStyle* base) {
    CssValueRun under = cssComputedValue(base, PrCssProperty_Overlay);
    // The overlay is a keyword, whose interpolation reads no color.
    CssInterpolationContext interpolation = cssStyleInterpolationContext(base, kCssDefaultColorEnvironment);
    CssValuePool given{};
    CssValueRun overlay = under;
    for (const PrCssKeyframeEffect* effect : stack) {
        const PrCssAnimation* animation = effect->animation;
        if (!transitionsOverlay(effect) || !effect->computed || animation->replaceState == PrCssReplaceState_Removed ||
                (animation->composited && presentation->compositing))
            continue;
        PrLayoutComputedTiming timing = cssAnimationComputedTiming(animation);
        if (prF64IsNan(timing.progress))
            continue;
        CssValuePool next{};
        if (addEffectValue(&next, effect, PrCssProperty_Overlay, timing, under, under, interpolation)) {
            cssValuePoolReset(&given);
            given = next;
            overlay = cssValuePoolRun(&given, CssValueSpan{0, given.values.count});
        } else {
            cssValuePoolReset(&next);
        }
    }
    PrCssKeyword keyword = cssValueRunFirstKeyword(overlay);
    cssValuePoolReset(&given);
    return keyword;
}

// Returns true if a compositor can run an animation of the target's opacity or transform, which it shows on the
// target's box as a layer. An element of SVG content has no box: the content of an svg element draws its children. The
// parent is the flat tree's, so an instance in a use element's shadow tree is SVG content of the use.
bool composites(const PrDomElement* element) {
    const PrDomElement* parent = domElementFromNode(domFlatParent(element));
    return element->space != PrDomNamespace_Svg || parent == nullptr || parent->space != PrDomNamespace_Svg;
}

// Returns true if a compositor can run the animation's effect: its keyframes set only opacity and transform, replace
// what is under them, and no important declaration of the target wins over them. A custom property animates in the
// cascade, each frame, so an effect that animates one is not composited, nor one whose keyframes refer to custom
// properties while `animatesCustom`, which is true if an effect of the target animates a custom property.
bool compositedEffect(const PrCssAnimation* animation, const CssComputedStyle* base, bool animatesCustom) {
    const PrCssKeyframeEffect* effect = animation->effect;
    if (effect == nullptr || effect->target == nullptr || effect->frames.count == 0 || !composites(effect->target) ||
            effect->iterationComposite != PrCssComposite_Replace || effect->customFrames.count != 0 ||
            (effect->substitutes && animatesCustom))
        return false;
    for (uint32_t k = 0; k < effect->frames.count; ++k) {
        const CssAnimateKeyframe& frame = effect->frames.data[k];
        bool effectProperty = frame.property == PrCssProperty_Opacity || frame.property == PrCssProperty_Transform;
        if (!effectProperty || frame.composite != PrCssComposite_Replace || frame.base ||
                cssStyleIsImportant(base, frame.property))
            return false;
    }
    return true;
}

// Returns true if a compositor shows the effect's target's composited effects: its box is a layer for them now, and was
// in the style that the target last took, which left them out.
bool compositedNow(const PrCssPresentation* presentation, const PrCssKeyframeEffect* effect) {
    const PrDomNode* target = effect->target;
    if (effect->pseudo != CssPseudo_None)
        target = cssPresentationPseudoNode(presentation, effect->target, effect->pseudo);
    if (target == nullptr)
        return false;
    uint32_t at = cssPresentationNodeEntry(presentation, target);
    return at != kHashMissing && presentation->entries.data[at].sideEffects.layer &&
        cssAnimateSideEffects(presentation, target).layer;
}

// Makes the effect of a CSS animation or transition of `target`, with its timing from the style, and an animation that
// plays it on the document's timeline, which the presentation owns.
PrCssAnimation* makeOwned(PrCssPresentation* presentation, const PrDomNode* target, PrCssAnimationKind kind) {
    PrDomDocument* document = presentation->document;
    PrCssAnimation* a = cssAnimationMake(document, kind);
    a->owner = presentation;
    PrCssKeyframeEffect* effect = allocZeroed<PrCssKeyframeEffect>();
    effect->references = 1;
    domNodeRetain(document);
    effect->document = document;
    PrDomElement* element = const_cast<PrDomElement*>(originOf(target));
    domNodeRetain(element);
    effect->target = element;
    effect->pseudo = pseudoOf(target);
    effect->pseudoText = prRawStringNull();
    if (effect->pseudo != CssPseudo_None)
        effect->pseudoText = prRawStringCopy(cssPseudoName(effect->pseudo));
    effect->timing = prLayoutEffectTimingDefault();
    effect->duration = 0;
    effect->fill = PrCssFillMode_None;
    effect->easing = prRawStringCopy("linear");
    a->effect = effect;
    effect->animation = a;
    cssAnimationIndexEffect(effect);
    // The target is being styled, which applies the effect without a restyle of its own.
    PrCssTimeline* timeline = prCssDocumentTimeline(document);
    prCssTimelineRetain(timeline);
    a->timeline = timeline;
    return a;
}

// Sets the easing of the effect's timing from a computed easing function, with its serialization.
void setEffectEasing(PrCssKeyframeEffect* effect, CssValueRun easing) {
    effect->timing.easing = easing.count != 0 ? cssEasing(easing) : prLayoutEasingLinear();
    PrTextBuffer text{};
    if (easing.count != 0)
        cssSerializeValues(&text, easing);
    else
        prTextBufferAppend(&text, "linear");
    prRawStringReplace(&effect->easing, prTextBufferView(&text));
    prTextBufferReset(&text);
}

// Ends the presentation's ownership of the animation, which a script may still hold, and cancels it.
void disown(PrCssAnimation* animation) {
    cssAnimationCancel(animation);
    animation->owner = nullptr;
    cssAnimationRelist(animation);
}

// The transition of `property` that the presentation runs on `target`, or null. A transition of a custom property is
// found by `name`.
PrCssAnimation* PR_NULLABLE transitionOf(PrCssPresentation* presentation, const PrDomNode* target,
        PrCssProperty property, PrStringView name = PrStringView{}) {
    return ownedOf(presentation, target, [&](PrCssAnimation* a) {
        return a->kind == PrCssAnimationKind_Transition && a->property == property &&
            (property != PrCssProperty_Count || prRawStringView(&a->name) == name);
    });
}

// Returns true if the transition still plays its endpoints, which a script may have replaced with another effect: two
// keyframes of its own longhand, or of its own custom property, and none of anything else.
bool hasEndpoints(const PrCssAnimation* animation) {
    const PrCssKeyframeEffect* effect = animation->effect;
    if (effect == nullptr || effect->keyframes != nullptr)
        return false;
    if (animation->property == PrCssProperty_Count) {
        return effect->frames.count == 0 && effect->customFrames.count == 2 && effect->customProperties.count == 1 &&
            effect->customProperties.data[0].name == prRawStringView(&animation->name);
    }
    return effect->customFrames.count == 0 && effect->frames.count == 2 &&
        effect->frames.data[0].property == animation->property &&
        effect->frames.data[1].property == animation->property;
}

// Returns the transition's progress now, which is 0 before it starts.
double transitionProgress(const PrCssAnimation* animation) {
    PrLayoutComputedTiming timing = cssAnimationComputedTiming(animation);
    return prF64IsNan(timing.progress) ? 0 : timing.progress;
}

// Appends the transition's value now, over nothing: a transition replaces the value below it.
void addTransitionValue(CssValuePool* out, const PrCssAnimation* animation,
        const CssInterpolationContext& interpolation) {
    const PrCssKeyframeEffect* effect = animation->effect;
    CssValueRun from = cssValuePoolRun(&effect->values, effect->frames.data[0].value);
    CssValueRun to = cssValuePoolRun(&effect->values, effect->frames.data[1].value);
    cssInterpolate(out, animation->property, from, to, transitionProgress(animation),
        effectInterpolation(effect, interpolation));
}

// Appends the value now of the transition of a custom property, whose registration is `registration`, or null for none.
void addCustomTransitionValue(PrTextBuffer* out, const PrCssAnimation* animation,
        const CssRegistration* PR_NULLABLE registration, CssParser* parser,
        const CssInterpolationContext& interpolation) {
    const PrCssKeyframeEffect* effect = animation->effect;
    PrStringView from = effect->customFrames.data[0].value;
    PrStringView to = effect->customFrames.data[1].value;
    double progress = transitionProgress(animation);
    if (registration == nullptr || !cssRegistrationInterpolate(parser, registration, from, to, progress, interpolation, out))
        prTextBufferAppend(out, progress < 0.5 ? from : to);
}

// Returns the last item of the target's transition-property list that names the custom property `name`, or all, or -1
// if none does.
int32_t customTransitionItem(CssValueRun list, const CssListItems& items, PrStringView name) {
    int32_t found = -1;
    for (uint32_t i = 0; i < items.count; ++i) {
        CssValueRun item = cssListItem(list, items, i);
        if (item.count != 1)
            continue;
        const CssValueNode* value = item.values;
        if (cssValueIsKeyword(value, PrCssKeyword_All) ||
                (value->kind == PrCssValueKind_Ident && cssValueText(item, value) == name))
            found = int32_t(i);
    }
    return found;
}

// Returns the name that an item of animation-name gives, or the empty view for `none`.
PrStringView animationName(CssValueRun item) {
    if (item.count != 1)
        return "";
    const CssValueNode* value = item.values;
    if (value->kind == PrCssValueKind_Ident || value->kind == PrCssValueKind_String)
        return cssValueText(item, value);
    if (value->kind == PrCssValueKind_Keyword && cssValueKeyword(value) != PrCssKeyword_None)
        return cssKeywordName(cssValueKeyword(value));
    return "";
}

// The transition properties of a style, as lists of items, and the writing mode and direction of the style, by which
// the flow-relative properties that transition-property names map to physical ones.
struct TransitionLists {
    CssValueRun properties;
    CssListItems propertyItems;
    PrCssKeyword writingMode;
    PrCssKeyword direction;
    CssValueRun durations;
    CssListItems durationItems;
    CssValueRun delays;
    CssListItems delayItems;
    CssValueRun easings;
    CssListItems easingItems;
    CssValueRun behaviors;
    CssListItems behaviorItems;
};

TransitionLists transitionLists(const CssComputedStyle* style) {
    TransitionLists lists{};
    lists.properties = cssComputedValue(style, PrCssProperty_TransitionProperty);
    lists.propertyItems = cssListItems(lists.properties);
    lists.writingMode = cssComputedFirstKeyword(style, PrCssProperty_WritingMode);
    lists.direction = cssComputedFirstKeyword(style, PrCssProperty_Direction);
    lists.durations = cssComputedValue(style, PrCssProperty_TransitionDuration);
    lists.durationItems = cssListItems(lists.durations);
    lists.delays = cssComputedValue(style, PrCssProperty_TransitionDelay);
    lists.delayItems = cssListItems(lists.delays);
    lists.easings = cssComputedValue(style, PrCssProperty_TransitionTimingFunction);
    lists.easingItems = cssListItems(lists.easings);
    lists.behaviors = cssComputedValue(style, PrCssProperty_TransitionBehavior);
    lists.behaviorItems = cssListItems(lists.behaviors);
    return lists;
}

// Returns the last item of the transition-property list that names the longhand `property`, or -1 if none does
// (css-transitions-1/#transition-property-property). An item names the longhands of a shorthand, and the physical
// longhand that a flow-relative one maps to by the style's writing mode and direction, so that a change of the writing
// mode or the direction transitions what the names map to then.
int32_t transitionItem(const TransitionLists& lists, PrCssProperty property) {
    int32_t found = -1;
    auto names = [&](PrCssProperty longhand) {
        return cssPhysicalProperty(longhand, lists.writingMode, lists.direction) == property;
    };
    for (uint32_t i = 0; i < lists.propertyItems.count; ++i) {
        CssValueRun item = cssListItem(lists.properties, lists.propertyItems, i);
        if (item.count != 1)
            continue;
        const CssValueNode* value = item.values;
        if (cssValueIsKeyword(value, PrCssKeyword_All)) {
            found = int32_t(i);
            continue;
        }
        if (value->kind != PrCssValueKind_Property)
            continue;
        PrCssProperty named = kCssPropertyAlias[cssValueProperty(value)];
        CssPropertyList longhands = cssPropertyLonghands(named);
        if (longhands.count == 0 && names(named))
            found = int32_t(i);
        for (uint32_t k = 0; k < longhands.count; ++k) {
            if (names(longhands.data[k]))
                found = int32_t(i);
        }
    }
    return found;
}

// The timing of a transition that item `item` of the transition lists gives, and whether it may transition values that
// interpolate only discretely (css-transitions-2/#transition-behavior-property).
struct TransitionTiming {
    double duration;
    double delay;
    bool discrete;
};

TransitionTiming transitionTiming(const TransitionLists& lists, uint32_t item) {
    CssValueRun behavior = cssListItem(lists.behaviors, lists.behaviorItems, item);
    return TransitionTiming{
        .duration = prF64Max(cssTimeMilliseconds(cssListItem(lists.durations, lists.durationItems, item), 0), 0),
        .delay = cssTimeMilliseconds(cssListItem(lists.delays, lists.delayItems, item), 0),
        .discrete = behavior.count == 1 && cssValueIsKeyword(behavior.values, PrCssKeyword_AllowDiscrete),
    };
}

// Shortens `timing` by the factor by which a transition back to where `running` started is shortened, by how far
// `running` got (css-transitions-1/#reversing), and returns the factor.
double reverse(const PrCssAnimation* running, TransitionTiming* timing) {
    double progress = transitionProgress(running);
    double factor = prF64Min(prF64Max(prF64Abs(progress * running->reversingFactor + 1 - running->reversingFactor), 0), 1);
    if (timing->delay < 0)
        timing->delay *= factor;
    timing->duration *= factor;
    return factor;
}

// Makes a transition of the target with `timing`, the easing of item `item` of the transition lists, and the reversing
// shortening factor `factor`, which cancels `running`, the transition of its property that runs, and plays. It keeps
// the interpolate-size of `interpolation`, the after-change style's. The caller sets its property and its endpoints,
// and releases it.
PrCssAnimation* makeTransition(PrCssPresentation* presentation, const PrDomNode* target, const TransitionLists& lists,
        uint32_t item, const TransitionTiming& timing, double factor, const CssInterpolationContext& interpolation) {
    PrCssAnimation* made = makeOwned(presentation, target, PrCssAnimationKind_Transition);
    made->reversingFactor = factor;
    PrCssKeyframeEffect* effect = made->effect;
    effect->timing.duration = timing.duration;
    effect->timing.delay = timing.delay;
    effect->duration = timing.duration;
    // A transition fills backwards through its delay (css-transitions-1/#application).
    effect->timing.fill = PrLayoutFill_Backwards;
    effect->fill = PrCssFillMode_Backwards;
    setEffectEasing(effect, cssListItem(lists.easings, lists.easingItems, item));
    effect->computed = true;
    effect->sizeKeywords = sizeKeywordsOf(interpolation.sizeKeywords);
    return made;
}

// Starts a transition that `made` made, and cancels `running`, the transition of its property that ran: a new
// transition of a property cancels the one running (css-transitions-1/#starting).
void playTransition(PrCssAnimation* made, PrCssAnimation* PR_NULLABLE running) {
    if (running != nullptr)
        disown(running);
    cssAnimationPlay(made, false);
    prCssAnimationRelease(made);
}

// What the target's animations other than its transitions animate now: their longhands and their custom properties. The
// before-change style and the after-change style both hold those properties' animated values at the current time
// (css-transitions-1/#before-change-style, css-transitions-1/#after-change-style), so no change to them starts a
// transition.
struct AnimatedProperties {
    uint64_t longhands[bitsetWords(PrCssProperty_Count)];
    RawArray<PrStringView> custom;

    bool has(PrStringView name) const {
        for (uint32_t i = 0; i < custom.count; ++i) {
            if (custom.data[i] == name)
                return true;
        }
        return false;
    }
};

void animatedProperties(const PrCssPresentation* presentation, const PrDomNode* target, AnimatedProperties* out) {
    *out = AnimatedProperties{};
    const RawArray<PrCssKeyframeEffect*>* effects = effectsOf(presentation, target);
    for (uint32_t i = 0; effects != nullptr && i < effects->count; ++i) {
        const PrCssKeyframeEffect* effect = effects->data[i];
        const PrCssAnimation* animation = effect->animation;
        if ((animation->kind == PrCssAnimationKind_Transition && animation->owner != nullptr) ||
                animation->replaceState == PrCssReplaceState_Removed ||
                prF64IsNan(cssAnimationComputedTiming(animation).progress))
            continue;
        for (uint32_t k = 0; k < effect->frames.count; ++k)
            bitsetSet(out->longhands, effect->frames.data[k].property);
        for (uint32_t k = 0; k < effect->customProperties.count; ++k)
            out->custom.push(effect->customProperties.data[k].name);
    }
}

// Starts, reverses and cancels the target's transitions of custom properties as their values change from those of
// `before` to those of `after` (css-transitions-1/#starting). Those of `animated` do not change. A transition-property
// of all names every custom property whose value changes. A registered property's values transition if they interpolate
// by its syntax, and any others only if the transition's behavior allows values that interpolate discretely.
void restyleCustomTransitions(PrCssPresentation* presentation, const PrDomNode* target,
        const CssCustomProperties* PR_NULLABLE before, const CssCustomProperties* PR_NULLABLE after,
        const TransitionLists& lists, bool stops, const AnimatedProperties& animated,
        const CssInterpolationContext& interpolation) {
    const CssRegistry* registry = &presentation->rules.registry;
    CssParser* parser = cssCascadeParser(&presentation->threads.data[0].scratch);
    PrTextBuffer start{};
    PrTextBuffer probe{};
    auto restyle = [&](PrStringView name) {
        PrCssAnimation* running = transitionOf(presentation, target, PrCssProperty_Count, name);
        int32_t item = customTransitionItem(lists.properties, lists.propertyItems, name);
        PrStringView end{};
        bool ends = cssCustomValue(after, name, &end);
        if (item < 0 || stops || !ends) {
            if (running != nullptr)
                disown(running);
            return;
        }
        if ((running != nullptr && prRawStringView(&running->customTo) == end) || animated.has(name))
            return;
        const CssRegistration* registration = cssRegistryFind(registry, name, cssCustomHash(name));
        // The before-change value is what the running transition shows now, or else the old style's value.
        prTextBufferClear(&start);
        bool starts = true;
        if (running != nullptr && hasEndpoints(running)) {
            addCustomTransitionValue(&start, running, registration, parser, interpolation);
        } else {
            PrStringView old{};
            starts = cssCustomValue(before, name, &old);
            prTextBufferAppend(&start, old);
        }
        PrStringView from = prTextBufferView(&start);
        TransitionTiming timing = transitionTiming(lists, uint32_t(item));
        // Values that change over a time transition if they interpolate, or if the behavior allows any values.
        starts = starts && from != end && timing.duration + timing.delay > 0;
        if (starts && !timing.discrete) {
            prTextBufferClear(&probe);
            starts = registration != nullptr &&
                cssRegistrationInterpolate(parser, registration, from, end, 0.5, interpolation, &probe);
        }
        if (!starts) {
            if (running != nullptr)
                disown(running);
            return;
        }
        double factor = 1;
        PrRawString reversingStart{};
        if (running != nullptr && hasEndpoints(running) && prRawStringView(&running->customReversingStart) == end) {
            factor = reverse(running, &timing);
            reversingStart = prRawStringClone(&running->customTo);
        } else {
            reversingStart = prRawStringCopy(from);
        }
        PrCssAnimation* made =
            makeTransition(presentation, target, lists, uint32_t(item), timing, factor, interpolation);
        made->property = PrCssProperty_Count;
        made->name = prRawStringCopy(name);
        made->customTo = prRawStringCopy(end);
        made->customReversingStart = reversingStart;
        // The endpoints are the transition's keyframes, computed.
        PrCssKeyframeEffect* effect = made->effect;
        prTextBufferAppend(&effect->customText, name);
        prTextBufferAppend(&effect->customText, from);
        prTextBufferAppend(&effect->customText, end);
        const char* text = effect->customText.data;
        PrStringView values[2] = {
            PrStringView{text + name.size, from.size},
            PrStringView{text + name.size + from.size, end.size},
        };
        for (uint32_t i = 0; i < 2; ++i) {
            effect->customFrames.push(CssCustomKeyframe{
                .offset = double(i),
                .value = values[i],
                .base = PrStringView{},
                .easing = CssValueRun{},
                .composite = PrCssComposite_Replace,
                .keyword = PrCssKeyword_Count,
                .computed = true,
            });
        }
        effect->customProperties.push(CssAnimateCustomProperty{
            PrStringView{text, name.size}, cssCustomHash(name), 0, 2,
        });
        playTransition(made, running);
    };
    // The names that may transition: those that the list names, or with all, those of either set, and those that run.
    bool all = false;
    for (uint32_t i = 0; i < lists.propertyItems.count && !all; ++i) {
        CssValueRun item = cssListItem(lists.properties, lists.propertyItems, i);
        all = item.count == 1 && cssValueIsKeyword(item.values, PrCssKeyword_All);
    }
    RawArray<PrRawString> names;
    auto note = [&](PrStringView name) {
        for (uint32_t i = 0; i < names.count; ++i) {
            if (prRawStringView(&names.data[i]) == name)
                return;
        }
        names.push(prRawStringCopy(name));
    };
    if (!stops && all && !cssCustomPropertiesEqual(before, after)) {
        cssCustomEach(after, [&](const CssCustomRow& row) {
            PrStringView old{};
            if (!cssCustomValue(before, row.name, &old) || old != row.value)
                note(row.name);
        });
        cssCustomEach(before, [&](const CssCustomRow& row) {
            PrStringView now{};
            if (!cssCustomValue(after, row.name, &now))
                note(row.name);
        });
    } else if (!stops) {
        for (uint32_t i = 0; i < lists.propertyItems.count; ++i) {
            CssValueRun item = cssListItem(lists.properties, lists.propertyItems, i);
            if (item.count == 1 && item.values[0].kind == PrCssValueKind_Ident) {
                PrStringView name = cssValueText(item, item.values);
                if (name.size > 2 && name.data[0] == '-' && name.data[1] == '-')
                    note(name);
            }
        }
    }
    if (const RawArray<PrCssKeyframeEffect*>* effects = effectsOf(presentation, target)) {
        for (uint32_t i = 0; i < effects->count; ++i) {
            const PrCssAnimation* a = effects->data[i]->animation;
            if (a->owner == presentation && a->kind == PrCssAnimationKind_Transition &&
                    a->property == PrCssProperty_Count)
                note(prRawStringView(&a->name));
        }
    }
    for (uint32_t i = 0; i < names.count; ++i) {
        restyle(prRawStringView(&names.data[i]));
        prRawStringReset(&names.data[i]);
    }
    names.reset();
    prTextBufferReset(&start);
    prTextBufferReset(&probe);
}

// Returns true if a transition of display carries the target from `before`, where it is rendered, to `base`, where it
// is not: a discrete transition of display shows the value that is not none until it ends
// (css-display-4/#display-animation), so the target stays rendered while it runs.
bool displayCarries(const TransitionLists& lists, const CssComputedStyle* before) {
    int32_t item = transitionItem(lists, PrCssProperty_Display);
    if (item < 0 || displaysNone(before))
        return false;
    TransitionTiming timing = transitionTiming(lists, uint32_t(item));
    return timing.discrete && timing.duration + timing.delay > 0;
}

// Returns true if the target renders nothing in its base style `base`, which a style that displays nothing does unless
// a transition of display carries the target there from `before`, the style that it presented last (displayCarries).
bool rendersNothing(const CssComputedStyle* base, const CssComputedStyle* PR_NULLABLE before) {
    return displaysNone(base) && (before == nullptr || !displayCarries(transitionLists(base), before));
}

// Starts, reverses and cancels the target's transitions (css-transitions-1/#starting).
void restyleTransitions(PrCssPresentation* presentation, const PrDomNode* target, const CssComputedStyle* PR_NULLABLE oldBase,
        const CssComputedStyle* PR_NULLABLE old, const CssComputedStyle* base,
        const CssInterpolationContext& interpolation) {
    TransitionLists lists = transitionLists(base);
    // Transitions run while the target is rendered, as its presented styles say (css-transitions-2/#starting): none
    // starts for a target that takes a style for the first time or that the last style did not render, and every one
    // stops once a style renders nothing, unless a transition of display carries it there.
    const CssComputedStyle* before = old != nullptr ? old : oldBase;
    bool stops = before == nullptr || displaysNone(before) || rendersNothing(base, before);
    AnimatedProperties animated;
    animatedProperties(presentation, target, &animated);
    CssValuePool value{};
    for (CssStyleGroup group = 0; group < CssStyleGroup_Count; ++group) {
        CssStyleGroupProperties members = cssStyleGroupProperties(group);
        for (uint32_t p = 0; p < members.count; ++p) {
            PrCssProperty property = members.properties[p];
            if (!bitsetTest(kCssPropertyAnimatable, property))
                continue;
            PrCssAnimation* running = transitionOf(presentation, target, property);
            int32_t item = transitionItem(lists, property);
            if (item < 0 || stops) {
                if (running != nullptr)
                    disown(running);
                continue;
            }
            CssValueRun end = cssComputedValue(base, property);
            if ((running != nullptr && cssValueRunEquals(listRun(running->transitionTo), end)) ||
                    bitsetTest(animated.longhands, property))
                continue;
            // The before-change value is what the running transition shows now, or else the old style's value.
            value.values.count = 0;
            value.text.count = 0;
            CssValueRun start{};
            if (running != nullptr && hasEndpoints(running)) {
                addTransitionValue(&value, running, interpolation);
                start = cssValuePoolRun(&value, CssValueSpan{0, value.values.count});
            } else {
                start = cssComputedValue(before, property);
            }
            // Values that change over a time transition if they interpolate, or if the behavior allows any values.
            TransitionTiming timing = transitionTiming(lists, uint32_t(item));
            bool starts = timing.duration + timing.delay > 0 && !cssValueRunEquals(start, end) &&
                (timing.discrete || cssInterpolable(property, start, end, interpolation));
            if (!starts) {
                if (running != nullptr)
                    disown(running);
                continue;
            }
            double factor = 1;
            CssValueList reversingStart{};
            if (running != nullptr && hasEndpoints(running) && cssValueRunEquals(listRun(running->reversingStart), end)) {
                factor = reverse(running, &timing);
                reversingStart = cssValueListCopy(listRun(running->transitionTo));
            } else {
                reversingStart = cssValueListCopy(start);
            }
            PrCssAnimation* made =
                makeTransition(presentation, target, lists, uint32_t(item), timing, factor, interpolation);
            made->property = property;
            made->name = prRawStringCopy(cssPropertyName(property));
            made->transitionTo = cssValueListCopy(end);
            made->reversingStart = reversingStart;
            // The endpoints are the transition's keyframes.
            PrCssKeyframeEffect* effect = made->effect;
            CssValueSpan from = cssValuePoolAddRun(&effect->values, start);
            CssValueSpan to = cssValuePoolAddRun(&effect->values, end);
            effect->frames.push(CssAnimateKeyframe{0, property, from, {}, PrCssComposite_Replace, false});
            effect->frames.push(CssAnimateKeyframe{1, property, to, {}, PrCssComposite_Replace, false});
            made->composited = (property == PrCssProperty_Opacity || property == PrCssProperty_Transform) &&
                composites(effect->target);
            playTransition(made, running);
        }
    }
    cssValuePoolReset(&value);
    restyleCustomTransitions(presentation, target, before != nullptr ? before->custom : nullptr, base->custom, lists,
        stops, animated, interpolation);
    animated.custom.reset();
}

PrLayoutPlaybackDirection directionOf(CssValueRun item) {
    switch (cssValueRunKeyword(item)) {
        case PrCssKeyword_Reverse: return PrLayoutPlaybackDirection_Reverse;
        case PrCssKeyword_Alternate: return PrLayoutPlaybackDirection_Alternate;
        case PrCssKeyword_AlternateReverse: return PrLayoutPlaybackDirection_AlternateReverse;
        default: return PrLayoutPlaybackDirection_Normal;
    }
}

PrCssFillMode fillOf(CssValueRun item) {
    switch (cssValueRunKeyword(item)) {
        case PrCssKeyword_Forwards: return PrCssFillMode_Forwards;
        case PrCssKeyword_Backwards: return PrCssFillMode_Backwards;
        case PrCssKeyword_Both: return PrCssFillMode_Both;
        default: return PrCssFillMode_None;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Timelines of CSS animations (css-animations-2/#animation-timeline, scroll-animations-1/#timeline-scoping)

// Writes the axis that the keyword `value` names (scroll-animations-1/#scroll-notation). Returns false for any other
// value.
bool axisOf(const CssValueNode* value, PrCssScrollAxis* out) {
    switch (value->kind == PrCssValueKind_Keyword ? cssValueKeyword(value) : PrCssKeyword_Count) {
        case PrCssKeyword_Block: *out = PrCssScrollAxis_Block; return true;
        case PrCssKeyword_Inline: *out = PrCssScrollAxis_Inline; return true;
        case PrCssKeyword_X: *out = PrCssScrollAxis_X; return true;
        case PrCssKeyword_Y: *out = PrCssScrollAxis_Y; return true;
        default: return false;
    }
}

// What an item of animation-timeline associates its animation with (css-animations-2/#animation-timeline).
enum {
    TimelineChoice_Document,        // auto
    TimelineChoice_None,            // none
    TimelineChoice_Progress,        // scroll() or view(), which make a timeline of their own
    TimelineChoice_Named,           // a <dashed-ident>, which names a timeline that an element declares
};
typedef uint8_t TimelineChoice;

// Returns what the computed item of animation-timeline chooses. Writes the kind of timeline that scroll() or view()
// makes and what it follows (scroll-animations-1/#scroll-notation, scroll-animations-1/#view-notation), whose insets
// the caller takes, or the name that a <dashed-ident> gives.
TimelineChoice timelineOf(CssValueRun item, PrCssTimelineKind* kind, CssTimelineSource* source, PrStringView* name) {
    *source = CssTimelineSource{};
    *name = {};
    if (item.count == 0 || cssValueRunKeyword(item) == PrCssKeyword_Auto)
        return TimelineChoice_Document;
    const CssValueNode* function = item.values;
    if (function->kind == PrCssValueKind_Ident) {
        *name = cssValueText(item, function);
        return TimelineChoice_Named;
    }
    bool scroll = cssValueIsFunction(function, PrCssKeyword_Scroll);
    if (!scroll && !cssValueIsFunction(function, PrCssKeyword_View))
        return TimelineChoice_None;
    *kind = scroll ? PrCssTimelineKind_Scroll : PrCssTimelineKind_View;
    CssValuePool inset{};
    for (uint32_t i = 1; i < function->next; i += item.values[i].next) {
        const CssValueNode* value = &item.values[i];
        if (axisOf(value, &source->axis))
            continue;
        switch (value->kind == PrCssValueKind_Keyword ? cssValueKeyword(value) : PrCssKeyword_Count) {
            case PrCssKeyword_Nearest: source->scroller = CssTimelineScroller_Nearest; continue;
            case PrCssKeyword_Root: source->scroller = CssTimelineScroller_Root; continue;
            case PrCssKeyword_Self: source->scroller = CssTimelineScroller_Self; continue;
            default: break;
        }
        // The rest of view() is its <single-view-timeline-inset>.
        cssValuePoolAddRun(&inset, cssValueSubtree(item, i));
    }
    source->inset = cssValueListCopy(cssValuePoolRun(&inset, CssValueSpan{0, inset.values.count}));
    cssValuePoolReset(&inset);
    return TimelineChoice_Progress;
}

bool sameSource(const CssTimelineSource& a, const CssTimelineSource& b) {
    return a.scroller == b.scroller && a.axis == b.axis && a.pseudo == b.pseudo &&
        cssValueRunEquals(cssValueListRun(&a.inset), cssValueListRun(&b.inset));
}

// Returns true if a reference from the tree whose root is `from` sees a name of the tree whose root is `tree`: that
// tree, or a tree out from it (css-shadow-1/#shadow-names).
bool seesTree(const PrDomNode* PR_NULLABLE from, const PrDomNode* PR_NULLABLE tree) {
    for (const PrDomNode* t = from;; t = cssHostTree(t)) {
        if (t == tree)
            return true;
        if (t == nullptr)
            return false;
    }
}

// Returns the index in `names` of the name `name` that a reference from the tree `tree` sees, or `names.count`.
uint32_t findName(const RawArray<CssNamedTimeline>& names, PrStringView name, const PrDomNode* PR_NULLABLE tree) {
    for (uint32_t i = 0; i < names.count; ++i) {
        if (prRawStringView(&names.data[i].name) == name && seesTree(tree, names.data[i].tree))
            return i;
    }
    return names.count;
}

uint32_t declarationHash(const PrDomElement* element) {
    return KeyIndex::hashOf(uint64_t(uintptr_t(element)));
}

// Returns the index of the element's declarations, or kHashMissing.
uint32_t declarationsOf(const CssAnimations& a, const PrDomElement* element) {
    return a.declarationIndex.find(declarationHash(element), [&](uint32_t at) {
        return a.declarations.data[at].element == element;
    });
}

void resetNames(RawArray<CssNamedTimeline>* names) {
    for (uint32_t i = 0; i < names->count; ++i) {
        prRawStringReset(&names->data[i].name);
        prCssTimelineRelease(names->data[i].timeline);
    }
    names->reset();
}

void resetDeclarations(CssTimelineDeclarations* d) {
    resetNames(&d->timelines);
    resetNames(&d->scope);
}

// Frees the declarations at `at`, and moves the last into their place.
void eraseDeclarations(CssAnimations& a, uint32_t at) {
    resetDeclarations(&a.declarations.data[at]);
    uint32_t last = a.declarations.count - 1;
    a.declarationIndex.erase(declarationHash(a.declarations.data[at].element), at);
    if (at != last) {
        const CssTimelineDeclarations& moved = a.declarations.data[last];
        a.declarationIndex.relocate(declarationHash(moved.element), last, at);
        a.declarations.data[at] = moved;
    }
    a.declarations.pop();
    a.namesStale = true;
}

// Returns the timeline that the declarations give under the name `name` that a reference from `tree` sees, or null.
PrCssTimeline* PR_NULLABLE declaredTimeline(const CssTimelineDeclarations& d, PrStringView name,
        const PrDomNode* PR_NULLABLE tree) {
    uint32_t at = findName(d.timelines, name, tree);
    return at != d.timelines.count ? d.timelines.data[at].timeline : nullptr;
}

// Returns true if the declarations stop the lookup of `name` from `tree` at their element.
bool scopesName(const CssTimelineDeclarations& d, PrStringView name, const PrDomNode* PR_NULLABLE tree) {
    return d.scopesAll || findName(d.scope, name, tree) != d.scope.count;
}

// Adds to `next` a timeline of `kind` named `name` of `tree` that follows `source` from the element, unless `next`
// declares the name already, which takes precedence. The timeline of that name that the element declared before is
// kept, so that the animations on it keep it. Takes `source.inset`.
void declareTimeline(PrCssPresentation* presentation, PrDomElement* element, CssTimelineDeclarations* next,
        const CssTimelineDeclarations* PR_NULLABLE previous, PrStringView name, const PrDomNode* PR_NULLABLE tree,
        PrCssTimelineKind kind, CssTimelineSource source) {
    for (uint32_t i = 0; i < next->timelines.count; ++i) {
        if (prRawStringView(&next->timelines.data[i].name) == name && next->timelines.data[i].tree == tree) {
            cssValueListReset(&source.inset);
            return;
        }
    }
    PrCssTimeline* timeline = nullptr;
    for (uint32_t i = 0; previous != nullptr && i < previous->timelines.count && timeline == nullptr; ++i) {
        if (prRawStringView(&previous->timelines.data[i].name) == name && previous->timelines.data[i].tree == tree)
            timeline = previous->timelines.data[i].timeline;
    }
    if (timeline != nullptr) {
        prCssTimelineRetain(timeline);
        if (timeline->kind != kind || !sameSource(timeline->source, source))
            cssTimelineSetSource(timeline, kind, source);
        else
            cssValueListReset(&source.inset);
    } else {
        timeline = cssTimelineMakeProgress(presentation->document, kind, element, source);
    }
    next->timelines.push(CssNamedTimeline{prRawStringCopy(name), tree, timeline});
}

// Returns the name that an item of scroll-timeline-name, view-timeline-name or timeline-scope gives, or the empty view
// for none.
PrStringView timelineNameOf(CssValueRun item) {
    if (item.count != 1 || item.values[0].kind != PrCssValueKind_Ident)
        return "";
    return cssValueText(item, item.values);
}

bool sameNames(const RawArray<CssNamedTimeline>& a, const RawArray<CssNamedTimeline>& b) {
    if (a.count != b.count)
        return false;
    for (uint32_t i = 0; i < a.count; ++i) {
        const CssNamedTimeline& x = a.data[i];
        const CssNamedTimeline& y = b.data[i];
        if (prRawStringView(&x.name) != prRawStringView(&y.name) || x.tree != y.tree || x.timeline != y.timeline)
            return false;
    }
    return true;
}

// Brings the named timelines that the element declares, and the names that it scopes, up to date with its style
// (scroll-animations-1/#scroll-timelines-named, scroll-animations-1/#view-timelines-named,
// scroll-animations-1/#timeline-scope). Each named timeline is the element's own until its style no longer declares the
// name. Marks the names for a lookup if what an element declares under a name, or what it scopes, changed.
void restyleTimelines(PrCssPresentation* presentation, PrDomElement* element, const CssComputedStyle* base) {
    CssAnimations& a = animationsOf(presentation);
    uint32_t at = declarationsOf(a, element);
    CssTimelineDeclarations next{.element = element};
    {
        const CssTimelineDeclarations* previous = at != kHashMissing ? &a.declarations.data[at] : nullptr;
        // Of the timelines that an element declares under one name, a scroll progress timeline takes precedence over a
        // view progress timeline, and a later name of the list over an earlier one. The other lists of each group are
        // coordinated with the list of names (css-values-4/#linked-properties).
        const PrDomNode* tree = nullptr;
        CssValueRun scrollNames = cssValueTreeScoped(cssComputedValue(base, PrCssProperty_ScrollTimelineName), &tree);
        CssValueRun scrollAxes = cssComputedValue(base, PrCssProperty_ScrollTimelineAxis);
        CssListItems names = cssListItems(scrollNames);
        CssListItems axes = cssListItems(scrollAxes);
        for (uint32_t i = names.count; i-- > 0;) {
            PrStringView name = timelineNameOf(cssListItem(scrollNames, names, i));
            if (name.size == 0)
                continue;
            CssTimelineSource source{.scroller = CssTimelineScroller_Self, .pseudo = CssPseudo_None};
            CssValueRun axis = cssListItem(scrollAxes, axes, i);
            if (axis.count != 0)
                axisOf(axis.values, &source.axis);
            declareTimeline(presentation, element, &next, previous, name, tree, PrCssTimelineKind_Scroll, source);
        }
        tree = nullptr;
        CssValueRun viewNames = cssValueTreeScoped(cssComputedValue(base, PrCssProperty_ViewTimelineName), &tree);
        CssValueRun viewAxes = cssComputedValue(base, PrCssProperty_ViewTimelineAxis);
        CssValueRun viewInsets = cssComputedValue(base, PrCssProperty_ViewTimelineInset);
        names = cssListItems(viewNames);
        axes = cssListItems(viewAxes);
        CssListItems insets = cssListItems(viewInsets);
        for (uint32_t i = names.count; i-- > 0;) {
            PrStringView name = timelineNameOf(cssListItem(viewNames, names, i));
            if (name.size == 0)
                continue;
            CssTimelineSource source{.scroller = CssTimelineScroller_Nearest, .pseudo = CssPseudo_None};
            CssValueRun axis = cssListItem(viewAxes, axes, i);
            if (axis.count != 0)
                axisOf(axis.values, &source.axis);
            source.inset = cssValueListCopy(cssListItem(viewInsets, insets, i));
            declareTimeline(presentation, element, &next, previous, name, tree, PrCssTimelineKind_View, source);
        }
        tree = nullptr;
        CssValueRun scope = cssValueTreeScoped(cssComputedValue(base, PrCssProperty_TimelineScope), &tree);
        next.scopesAll = cssValueRunKeyword(scope) == PrCssKeyword_All;
        CssListItems scoped = cssListItems(scope);
        for (uint32_t i = 0; i < scoped.count && !next.scopesAll; ++i) {
            PrStringView name = timelineNameOf(cssListItem(scope, scoped, i));
            if (name.size != 0)
                next.scope.push(CssNamedTimeline{prRawStringCopy(name), tree, nullptr});
        }
    }
    bool declares = next.timelines.count != 0 || next.scope.count != 0 || next.scopesAll;
    if (at == kHashMissing && !declares)
        return;
    // A lookup finds another timeline only if a name or a scope changed. A timeline that the element keeps under its
    // name stays the same timeline, whatever it follows.
    if (at == kHashMissing || a.declarations.data[at].scopesAll != next.scopesAll ||
            !sameNames(a.declarations.data[at].timelines, next.timelines) ||
            !sameNames(a.declarations.data[at].scope, next.scope))
        a.namesStale = true;
    if (!declares) {
        eraseDeclarations(a, at);
        return;
    }
    if (at == kHashMissing) {
        a.declarationIndex.insert(declarationHash(element), a.declarations.count);
        a.declarations.push(next);
        return;
    }
    resetDeclarations(&a.declarations.data[at]);
    a.declarations.data[at] = next;
}

// Returns true if `node` comes before `other` in flat tree order, in which an ancestor comes before its descendants.
bool flatBefore(const PrDomNode* node, const PrDomNode* other) {
    uint32_t depth = 0;
    uint32_t otherDepth = 0;
    for (const PrDomNode* n = node; (n = domFlatParent(n)) != nullptr;)
        ++depth;
    for (const PrDomNode* n = other; (n = domFlatParent(n)) != nullptr;)
        ++otherDepth;
    // An ancestor of the other is the other's ancestor at the same depth.
    bool shallower = depth < otherDepth;
    for (; depth > otherDepth; --depth)
        node = domFlatParent(node);
    for (; otherDepth > depth; --otherDepth)
        other = domFlatParent(other);
    if (node == other)
        return shallower;
    while (domFlatParent(node) != domFlatParent(other)) {
        node = domFlatParent(node);
        other = domFlatParent(other);
    }
    if (node == other || domFlatParent(node) == nullptr)
        return false;
    DomFlatChildren children = domFlatChildren(domFlatParent(node));
    for (PrDomNode* child = domFlatNext(children); child != nullptr; child = domFlatNext(children)) {
        if (child == node)
            return true;
        if (child == other)
            return false;
    }
    return false;
}

// Returns the last timeline in flat tree order named `name` that a reference from `tree` sees, which a flat tree
// descendant of `scope` declares outside the subtrees of the descendants that scope the name themselves, or null.
PrCssTimeline* PR_NULLABLE lastDeclaredUnder(const CssAnimations& a, const PrDomElement* scope, PrStringView name,
        const PrDomNode* PR_NULLABLE tree) {
    const PrDomElement* last = nullptr;
    PrCssTimeline* found = nullptr;
    for (uint32_t i = 0; i < a.declarations.count; ++i) {
        const CssTimelineDeclarations& d = a.declarations.data[i];
        PrCssTimeline* timeline = d.element != scope ? declaredTimeline(d, name, tree) : nullptr;
        if (timeline == nullptr)
            continue;
        const PrDomNode* node = d.element;
        bool hidden = false;
        for (; node != nullptr && node != scope && !hidden; node = domFlatParent(node)) {
            const PrDomElement* element = domElementFromNode(node);
            uint32_t at = element != nullptr ? declarationsOf(a, element) : kHashMissing;
            hidden = at != kHashMissing && scopesName(a.declarations.data[at], name, tree);
        }
        if (hidden || node != scope)
            continue;
        if (last == nullptr || flatBefore(last, d.element)) {
            last = d.element;
            found = timeline;
        }
    }
    return found;
}

// Returns the timeline that a reference from the tree `tree` to the name `name` on `element` finds
// (scroll-animations-1/#timeline-scoping): the timeline of that name that it or its nearest flat tree ancestor
// declares, unless an element on the way scopes the name, or is the document element, which looks for the last that its
// descendants declare. Where it finds none, it finds the document's unresolved timeline, which is inactive.
PrCssTimeline* targetTimeline(const CssAnimations& a, const PrDomElement* element, PrStringView name,
        const PrDomNode* PR_NULLABLE tree) {
    PrCssTimeline* found = nullptr;
    const PrDomElement* root = domDocumentElement(element->document);
    for (const PrDomNode* node = element; node != nullptr && a.declarations.count != 0; node = domFlatParent(node)) {
        const PrDomElement* at = domElementFromNode(node);
        if (at == nullptr)
            continue;
        uint32_t index = declarationsOf(a, at);
        if (index != kHashMissing) {
            found = declaredTimeline(a.declarations.data[index], name, tree);
            if (found == nullptr && scopesName(a.declarations.data[index], name, tree))
                found = lastDeclaredUnder(a, at, name, tree);
            if (found != nullptr || scopesName(a.declarations.data[index], name, tree))
                break;
        }
        if (at == root) {
            found = lastDeclaredUnder(a, at, name, tree);
            break;
        }
    }
    return found != nullptr ? found : cssUnresolvedTimeline(element->document);
}

// Sets the timeline of the target's CSS animation `a` that `item` of animation-timeline names. scroll() and view() make
// a timeline for the element, which the animation keeps while they stay the same
// (scroll-animations-1/#scroll-notation). A name finds its timeline at once among the declarations that the
// presentation knows, and again after the restyle, once it has styled every element that may declare it
// (cssAnimateResolveTimelines).
void restyleTimeline(PrCssPresentation* presentation, const PrDomNode* target, PrCssAnimation* a, CssValueRun item) {
    const PrDomNode* tree = nullptr;
    item = cssValueTreeScoped(item, &tree);
    PrCssTimelineKind kind = PrCssTimelineKind_Document;
    CssTimelineSource source{};
    PrStringView name{};
    bool anonymous = prRawStringIsNull(&a->timelineName);
    PrCssTimeline* timeline = nullptr;
    switch (timelineOf(item, &kind, &source, &name)) {
        case TimelineChoice_Document:
            timeline = prCssDocumentTimeline(presentation->document);
            prCssTimelineRetain(timeline);
            break;
        case TimelineChoice_Progress:
            // scroll() and view() follow a pseudo-element's own box.
            source.pseudo = a->effect->pseudo;
            timeline = a->timeline;
            if (anonymous && cssTimelineIsProgress(timeline) && timeline->kind == kind && sameSource(timeline->source, source)) {
                prCssTimelineRetain(timeline);
                cssValueListReset(&source.inset);
            } else {
                timeline = cssTimelineMakeProgress(presentation->document, kind, a->effect->target, source);
            }
            break;
        case TimelineChoice_Named:
            timeline = targetTimeline(animationsOf(presentation), originOf(target), name, tree);
            prCssTimelineRetain(timeline);
            animationsOf(presentation).namesStale = true;
            break;
        default:
            break;
    }
    if (name.size != 0) {
        prRawStringReplace(&a->timelineName, name);
        a->timelineTree = tree;
    } else {
        prRawStringReset(&a->timelineName);
        a->timelineTree = nullptr;
    }
    cssAnimationSetTimeline(a, timeline);
    prCssTimelineRelease(timeline);
}

// Starts, updates and cancels the target's CSS animations (css-animations-1/#animations, css-animations-2/#animations).
// Each item of animation-name that names keyframes is matched by name to the target's running animations.
void restyleAnimations(PrCssPresentation* presentation, const PrDomNode* target, const CssComputedStyle* base, bool hidden) {
    const PrDomNode* tree = nullptr;
    CssValueRun names = cssValueTreeScoped(cssComputedValue(base, PrCssProperty_AnimationName), &tree);
    CssListItems nameItems = cssListItems(names);
    if (const RawArray<PrCssKeyframeEffect*>* effects = effectsOf(presentation, target)) {
        for (uint32_t i = 0; i < effects->count; ++i)
            effects->data[i]->animation->matched = false;
    }
    for (uint32_t n = 0; n < nameItems.count && !hidden; ++n) {
        PrStringView name = animationName(cssListItem(names, nameItems, n));
        CssKeyframes* keyframes = name.size != 0 ? cssRuleSetKeyframes(&presentation->rules, name, tree) : nullptr;
        if (keyframes == nullptr)
            continue;
        PrCssAnimation* a = ownedOf(presentation, target, [&](PrCssAnimation* candidate) {
            return candidate->kind == PrCssAnimationKind_Css && !candidate->matched && prRawStringView(&candidate->name) == name;
        });
        bool made = a == nullptr;
        if (made) {
            a = makeOwned(presentation, target, PrCssAnimationKind_Css);
            a->name = prRawStringCopy(name);
        }
        a->matched = true;
        a->nameIndex = n;
        auto item = [&](PrCssProperty property) {
            CssValueRun list = cssComputedValue(base, property);
            return cssListItem(list, cssListItems(list), n);
        };
        PrCssKeyframeEffect* effect = a->effect;
        PrLayoutEffectTiming& t = effect->timing;
        PrCssTimingMembers overridden = a->effectOverridden ? PrCssTimingMember_All : a->timingOverridden;
        if ((overridden & PrCssTimingMember_Duration) == 0) {
            // An automatic duration is zero on a document timeline, and fills the attachment range on a progress-based
            // one (css-animations-2/#animation-duration).
            CssValueRun duration = item(PrCssProperty_AnimationDuration);
            t.duration = prF64Max(cssTimeMilliseconds(duration, 0), 0);
            effect->duration = cssValueRunKeyword(duration) == PrCssKeyword_Auto ? kPrF64Nan : t.duration;
        }
        if ((overridden & PrCssTimingMember_Delay) == 0)
            t.delay = cssTimeMilliseconds(item(PrCssProperty_AnimationDelay), 0);
        if ((overridden & PrCssTimingMember_Iterations) == 0) {
            CssValueRun count = item(PrCssProperty_AnimationIterationCount);
            if (cssValueRunKeyword(count) == PrCssKeyword_Infinite)
                t.iterations = kPrF64Infinity;
            else if (count.count == 1 && cssValueIsNumeric(count.values[0].kind) && count.values[0].number >= 0)
                t.iterations = count.values[0].number;
            else
                t.iterations = 1;
        }
        if ((overridden & PrCssTimingMember_Direction) == 0)
            t.direction = directionOf(item(PrCssProperty_AnimationDirection));
        if ((overridden & PrCssTimingMember_Fill) == 0) {
            effect->fill = fillOf(item(PrCssProperty_AnimationFillMode));
            t.fill = PrLayoutFill(effect->fill);
        }
        // The animation plays on the timeline that animation-timeline names over the attachment range that
        // animation-range gives, unless a script set them (css-animations-2/#animations).
        if (!a->rangeStartOverridden) {
            cssValueListReset(&a->rangeStart);
            a->rangeStart = cssValueListCopy(item(PrCssProperty_AnimationRangeStart));
        }
        if (!a->rangeEndOverridden) {
            cssValueListReset(&a->rangeEnd);
            a->rangeEnd = cssValueListCopy(item(PrCssProperty_AnimationRangeEnd));
        }
        if (!a->timelineOverridden)
            restyleTimeline(presentation, target, a, item(PrCssProperty_AnimationTimeline));
        // The animation-timing-function eases each keyframe that gives no easing, and the effect is linear
        // (css-animations-2/#keyframes).
        if (!a->keyframesOverridden && !a->effectOverridden) {
            if (effect->keyframes != keyframes) {
                cssKeyframesRetain(keyframes);
                cssKeyframesRelease(effect->keyframes);
                effect->keyframes = keyframes;
            }
            cssValueListReset(&effect->defaultEasing);
            effect->defaultEasing = cssValueListCopy(item(PrCssProperty_AnimationTimingFunction));
            effect->composite = cssCompositeFromValue(item(PrCssProperty_AnimationComposition));
        }
        effect->computed = false;
        bool paused = cssValueRunKeyword(item(PrCssProperty_AnimationPlayState)) == PrCssKeyword_Paused;
        if (made) {
            cssAnimationPlay(a, false);
            if (paused)
                cssAnimationPause(a);
            a->cssPaused = paused;
        } else if (!a->playStateOverridden && paused != a->cssPaused) {
            if (paused)
                cssAnimationPause(a);
            else
                cssAnimationPlay(a, false);
            a->cssPaused = paused;
        } else {
            cssAnimationUpdateFinishedState(a, false, false);
        }
        // On an active progress-based timeline, the start time aligns at once to the attachment range that the style
        // gives, with the timeline's last sample.
        cssAnimationAutoAlign(a);
        if (made)
            prCssAnimationRelease(a);
    }
    // The animations that no item names are canceled, and their style no longer owns them.
    if (const RawArray<PrCssKeyframeEffect*>* effects = effectsOf(presentation, target)) {
        RawArray<PrCssAnimation*> unmatched;
        for (uint32_t i = 0; i < effects->count; ++i) {
            PrCssAnimation* a = effects->data[i]->animation;
            if (a->owner == presentation && a->kind == PrCssAnimationKind_Css && !a->matched)
                unmatched.push(a);
        }
        for (uint32_t i = 0; i < unmatched.count; ++i)
            disown(unmatched.data[i]);
        unmatched.reset();
    }
}

// Updates the document's animations, as cssAnimateUpdate does, after the document's timeline moved if `moved`, and
// after the progress-based timelines that are marked moved did.
void updateAnimations(PrCssPresentation* presentation, bool moved) {
    CssAnimations& a = animationsOf(presentation);
    // The list can grow as the steps run, and animations leave it only at the end.
    RawArray<PrCssAnimation*> list;
    list.append(a.list.data, a.list.count);
    for (uint32_t i = 0; i < list.count; ++i)
        prCssAnimationRetain(list.data[i]);
    for (uint32_t i = 0; i < list.count; ++i) {
        PrCssAnimation* animation = list.data[i];
        bool changed = false;
        // The start time of an animation on a progress-based timeline aligns to its attachment range as the timeline
        // now gives it (web-animations-2/#auto-aligning-start-time).
        bool progress = cssTimelineIsProgress(animation->timeline);
        if (progress && animation->autoAlign) {
            double was = animation->playback.startTime;
            cssAnimationAutoAlign(animation);
            changed = was != animation->playback.startTime;
        }
        // web-animations-1/#update-animations-and-send-events: each animation updates its finished state. The pending
        // tasks run in the frames that render them (cssAnimateSettle). An effect moves if its playback moved before the
        // finished state held it.
        bool moves = (progress ? animation->timeline->moved : moved) && prLayoutPlaybackMoves(&animation->playback);
        PrCssPlayState before = prCssAnimationPlayState(animation);
        cssAnimationUpdateFinishedState(animation, false, false);
        changed = changed || before != prCssAnimationPlayState(animation);
        // A transition that completed is no longer the running transition of its property, and its style no longer runs
        // it (css-transitions-1/#completed-transition).
        if (animation->owner == presentation && animation->kind == PrCssAnimationKind_Transition &&
                prCssAnimationPlayState(animation) == PrCssPlayState_Finished) {
            findCssEvents(animation);
            animation->owner = nullptr;
            changed = true;
        }
        const PrCssKeyframeEffect* effect = animation->effect;
        if (effect == nullptr || effect->target == nullptr)
            continue;
        // A compositor shows a composited effect while it runs, and the target is visited when its box stops being a
        // layer.
        bool visit = animation->composited ? (changed || moves) && !compositedNow(presentation, effect) : changed || moves;
        if (visit)
            cssPresentationAnimateTarget(presentation, effect->target, effect->pseudo);
    }
    // web-animations-1/#removing-replaced-animations: a finished animation that a script made, whose every property a
    // later one of the same target fills, is removed.
    for (uint32_t t = 0; t < a.targets.count; ++t) {
        RawArray<PrCssKeyframeEffect*> stack;
        stack.append(a.targets.data[t].effects.data, a.targets.data[t].effects.count);
        sortItems(stack.span(), [](PrCssKeyframeEffect* x, PrCssKeyframeEffect* y) {
            return cssAnimationBefore(x->animation, y->animation);
        });
        auto replaceable = [](const PrCssAnimation* animation) {
            return animation->owner == nullptr && animation->replaceState == PrCssReplaceState_Active &&
                animation->timeline != nullptr && prCssAnimationPlayState(animation) == PrCssPlayState_Finished &&
                animation->effect != nullptr && !prF64IsNan(cssAnimationComputedTiming(animation).activeTime);
        };
        for (uint32_t i = 0; i < stack.count; ++i) {
            PrCssAnimation* animation = stack.data[i]->animation;
            const PrCssKeyframeEffect* effect = animation->effect;
            if (!replaceable(animation) || (effect->frames.count == 0 && effect->customProperties.count == 0))
                continue;
            // Returns true if an effect over the animation's animates what `animates` names.
            auto later = [&](auto animates) {
                for (uint32_t j = i + 1; j < stack.count; ++j) {
                    const PrCssKeyframeEffect* above = stack.data[j];
                    if (!replaceable(above->animation) && above->animation->owner == nullptr &&
                            prF64IsNan(cssAnimationComputedTiming(above->animation).activeTime))
                        continue;
                    if (animates(above))
                        return true;
                }
                return false;
            };
            bool covered = true;
            for (uint32_t k = 0; k < effect->frames.count && covered; ++k) {
                PrCssProperty property = effect->frames.data[k].property;
                covered = later([&](const PrCssKeyframeEffect* above) {
                    for (uint32_t m = 0; m < above->frames.count; ++m) {
                        if (above->frames.data[m].property == property)
                            return true;
                    }
                    return false;
                });
            }
            for (uint32_t k = 0; k < effect->customProperties.count && covered; ++k) {
                PrStringView name = effect->customProperties.data[k].name;
                covered = later([&](const PrCssKeyframeEffect* above) {
                    for (uint32_t m = 0; m < above->customProperties.count; ++m) {
                        if (above->customProperties.data[m].name == name)
                            return true;
                    }
                    return false;
                });
            }
            if (!covered)
                continue;
            animation->replaceState = PrCssReplaceState_Removed;
            cssAnimationQueuePlaybackEvent(animation, "remove", cssAnimationCurrentTime(animation),
                cssAnimationDocumentTime(animation, prCssTimelineCurrentTime(animation->timeline)));
            cssPresentationAnimateTarget(presentation, animation->effect->target, animation->effect->pseudo);
        }
        stack.reset();
    }
    for (uint32_t i = 0; i < list.count; ++i)
        findCssEvents(list.data[i]);
    for (uint32_t i = 0; i < list.count; ++i)
        prCssAnimationRelease(list.data[i]);
    list.reset();
    cssAnimationUnlistIdle(a);
    for (uint32_t i = 0; i < a.progress.count; ++i)
        a.progress.data[i]->moved = false;
}

// Computes again the keyframes whose timeline offsets moved.
void placeKeyframes(CssAnimations& a) {
    for (uint32_t i = 0; i < a.list.count; ++i) {
        if (a.list.data[i]->effect != nullptr)
            cssKeyframesPlace(a.list.data[i]->effect);
    }
}

// Samples the document's progress-based timelines from the presentation's layout. Adds to `changed` those whose named
// ranges changed.
void sampleTimelines(PrCssPresentation* presentation, RawArray<PrCssTimeline*>* changed) {
    CssAnimations& a = animationsOf(presentation);
    for (uint32_t i = 0; i < a.progress.count; ++i) {
        PrCssTimeline* timeline = a.progress.data[i];
        uint32_t ranges = timeline->ranges;
        cssPresentationSampleTimeline(presentation, timeline);
        timeline->stale = false;
        if (timeline->ranges != ranges)
            changed->push(timeline);
    }
}

// Revisits the targets of the effects on the timelines in `changed`, whose named ranges changed. The ranges place the
// effects' attachment ranges and keyframes, whether or not their animations play. Returns true if it revisited one.
bool revisitRanges(PrCssPresentation* presentation, const RawArray<PrCssTimeline*>& changed) {
    if (changed.count == 0)
        return false;
    CssAnimations& a = animationsOf(presentation);
    bool visited = false;
    for (uint32_t t = 0; t < a.targets.count; ++t) {
        const RawArray<PrCssKeyframeEffect*>& effects = a.targets.data[t].effects;
        for (uint32_t i = 0; i < effects.count; ++i) {
            PrCssKeyframeEffect* effect = effects.data[i];
            if (effect->animation == nullptr || !changed.contains(effect->animation->timeline))
                continue;
            cssKeyframesPlace(effect);
            cssPresentationAnimateTarget(presentation, effect->target, effect->pseudo);
            visited = true;
        }
    }
    return visited;
}

// Samples the document's stale timelines from the presentation's layout (cssAnimateSettle), and returns true if the
// animations on them marked a target.
bool updateStaleTimelines(PrCssPresentation* presentation) {
    CssAnimations& a = animationsOf(presentation);
    bool moved = false;
    RawArray<PrCssTimeline*> changed;
    for (uint32_t i = 0; i < a.progress.count; ++i) {
        PrCssTimeline* timeline = a.progress.data[i];
        CssTimelineGeometry g{};
        PrDomElement* scroller = nullptr;
        bool found = cssPresentationMeasureTimeline(presentation, timeline, &g, &scroller);
        // A timeline whose named ranges changed is stale too, and takes its time from the layout with them. One whose
        // scroll alone moved keeps the time that the update gave it.
        const CssTimelineGeometry& was = timeline->geometry;
        bool ranges = found != timeline->active || g.range != was.range || g.subjectStart != was.subjectStart ||
            g.subjectEnd != was.subjectEnd || g.visibleStart != was.visibleStart || g.visibleEnd != was.visibleEnd;
        if (!timeline->stale && !ranges)
            continue;
        uint32_t generation = timeline->ranges;
        cssTimelineSample(timeline, scroller, found ? &g : nullptr);
        timeline->stale = false;
        moved = moved || timeline->moved;
        if (timeline->ranges != generation)
            changed.push(timeline);
    }
    bool visited = revisitRanges(presentation, changed);
    changed.reset();
    if (!moved)
        return visited;
    // The animations on the timelines that moved restyle their targets. Their pending tasks and finished states wait
    // for the next update of the animations, which the timelines' `moved` flags still mark them for.
    for (uint32_t i = 0; i < a.list.count; ++i) {
        PrCssAnimation* animation = a.list.data[i];
        if (!cssTimelineIsProgress(animation->timeline) || !animation->timeline->moved)
            continue;
        if (animation->autoAlign)
            cssAnimationAutoAlign(animation);
        PrCssKeyframeEffect* effect = animation->effect;
        if (effect == nullptr || effect->target == nullptr)
            continue;
        // Keyframes at timeline offsets that moved compute again, which restyles the target.
        bool placed = effect->computed;
        cssKeyframesPlace(effect);
        if (placed && !effect->computed) {
            visited = true;
            continue;
        }
        if (!prLayoutPlaybackMoves(&animation->playback))
            continue;
        cssPresentationAnimateTarget(presentation, effect->target, effect->pseudo);
        visited = true;
    }
    return visited;
}

// Makes ready the pending animations whose timelines are active, at the frame's time (cssAnimateSettle), and returns
// true if one marked its target.
bool makeReady(PrCssPresentation* presentation) {
    CssAnimations& a = animationsOf(presentation);
    // An animation whose task stays pending, as its timeline is inactive, becomes ready in the frame that finds the
    // timeline active, which a change of its timeline's layout asks for in any case.
    a.awaitsRender = false;
    bool visited = false;
    RawArray<PrCssAnimation*> ready;
    for (uint32_t i = 0; i < a.list.count; ++i) {
        PrCssAnimation* animation = a.list.data[i];
        if (animation->pending != CssPendingTask_None && animation->timeline != nullptr &&
                !prF64IsNan(prCssTimelineCurrentTime(animation->timeline))) {
            prCssAnimationRetain(animation);
            ready.push(animation);
        }
    }
    // An effect whose current time becoming ready moved is sampled again before the frame records, unless a compositor
    // runs it. The events that becoming ready gives are queued now, which leaves the next frame work to send them.
    for (uint32_t i = 0; i < ready.count; ++i) {
        PrCssAnimation* animation = ready.data[i];
        double was = cssAnimationCurrentTime(animation);
        // A play on a progress-based timeline has its start time from the attachment range first, which the task keeps
        // (web-animations-2/#auto-aligning-start-time).
        if (cssTimelineIsProgress(animation->timeline))
            cssAnimationAutoAlign(animation);
        cssAnimationRunPendingTask(animation, cssAnimationReadyTime(animation, a.time));
        findCssEvents(animation);
        double now = cssAnimationCurrentTime(animation);
        bool moved = was != now && !(prF64IsNan(was) && prF64IsNan(now));
        const PrCssKeyframeEffect* effect = animation->effect;
        bool composited = animation->composited && effect != nullptr && compositedNow(presentation, effect);
        if (moved && effect != nullptr && effect->target != nullptr && !composited) {
            cssPresentationAnimateTarget(presentation, effect->target, effect->pseudo);
            visited = true;
        }
        prCssAnimationRelease(animation);
    }
    ready.reset();
    return visited;
}

} // namespace

void cssAnimateStopUnrendered(PrCssPresentation* presentation, const PrDomNode* target, const CssComputedStyle* base) {
    if (!displaysNone(base))
        return;
    const PrCssAnimation* display = transitionOf(presentation, target, PrCssProperty_Display);
    if (display != nullptr && !prF64IsNan(cssAnimationComputedTiming(display).progress))
        return;
    restyleAnimations(presentation, target, base, true);
}

void cssAnimateRestyled(PrCssPresentation* presentation, const PrDomNode* target,
        const CssComputedStyle* PR_NULLABLE oldBase, const CssComputedStyle* PR_NULLABLE old, const CssComputedStyle* base,
        const CssAnimateContext& context, const CssColorEnvironment& environment) {
    CssInterpolationContext interpolation = cssStyleInterpolationContext(base, environment);
    // The timelines that the element declares are there for the animations that name them.
    if (target->type != DomTargetType_PseudoElement)
        restyleTimelines(presentation, const_cast<PrDomElement*>(originOf(target)), base);
    // The after-change style holds the animations that the new style names (css-transitions-1/#after-change-style),
    // which stop while the target renders nothing (css-animations-1/#animations).
    restyleAnimations(presentation, target, base, rendersNothing(base, old != nullptr ? old : oldBase));
    // Every effect that targets the target computes its keyframes for its new style, before the transitions start,
    // which the properties that the keyframes animate there keep from starting.
    RawArray<PrCssKeyframeEffect*> stack;
    stackOf(presentation, target, stack);
    if (stack.count != 0) {
        KeyframeContext keyframes = keyframeContext(base, context);
        keyframes.presentation = presentation;
        keyframes.target = target;
        for (uint32_t i = 0; i < stack.count; ++i) {
            if (!cssEffectHasEndpoints(stack.data[i]))
                computeKeyframes(stack.data[i], keyframes);
        }
        cssComputedStyleRelease(keyframes.reverted);
    }
    restyleTransitions(presentation, target, oldBase, old, base, interpolation);
    // The transitions that the restyle cancelled are gone from the effects.
    stack.clear();
    stackOf(presentation, target, stack);
    bool animatesCustom = false;
    for (uint32_t i = 0; i < stack.count; ++i)
        animatesCustom = animatesCustom || stack.data[i]->customProperties.count != 0;
    for (uint32_t i = 0; i < stack.count; ++i) {
        PrCssAnimation* a = stack.data[i]->animation;
        if (!cssEffectHasEndpoints(stack.data[i]))
            a->composited = a->owner == presentation && compositedEffect(a, base, animatesCustom);
    }
    stack.reset();
}

const CssComputedStyle* cssAnimateCascade(PrCssPresentation* presentation, const PrDomNode* target,
        const CssComputedStyle* base, const CssCascadeInput& input, bool layered, const CssAnimateContext& context) {
    CssAnimations& a = animationsOf(presentation);
    uint32_t at = cssAnimatedTarget(a, originOf(target), pseudoOf(target));
    RawArray<PrCssKeyframeEffect*> stack;
    stackOf(presentation, target, stack);
    // The animations of the custom properties, in the order in which they apply: the animation origin, and then the
    // transitions over it, as cssAnimateApply applies the longhands'.
    a.custom.clear();
    for (int pass = 0; pass < 2; ++pass) {
        for (uint32_t i = 0; i < stack.count; ++i) {
            const PrCssKeyframeEffect* effect = stack.data[i];
            const PrCssAnimation* animation = effect->animation;
            bool transition = animation->kind == PrCssAnimationKind_Transition && animation->owner != nullptr;
            if (transition != (pass == 1) || !effect->computed || effect->customProperties.count == 0 ||
                    animation->replaceState == PrCssReplaceState_Removed)
                continue;
            PrLayoutComputedTiming timing = cssAnimationComputedTiming(animation);
            if (prF64IsNan(timing.progress))
                continue;
            for (uint32_t p = 0; p < effect->customProperties.count; ++p) {
                const CssAnimateCustomProperty& property = effect->customProperties.data[p];
                a.custom.push(CssCustomAnimation{
                    .name = property.name,
                    .hash = property.hash,
                    .frames = &effect->customFrames.data[property.first],
                    .count = property.count,
                    .progress = timing.progress,
                    .easing = listRun(effect->defaultEasing),
                    .iterations = iterationsBefore(effect, timing),
                    .transition = transition,
                });
            }
        }
    }
    // The element is rendered in the top layer while its overlay, as its effects leave it, is auto.
    bool topLayer = input.topLayer;
    if (layered)
        topLayer = animatedOverlay(presentation, stack, base) == PrCssKeyword_Auto;
    // The values of the properties that the cascade reads are declarations of the animation and the transition origins,
    // which it reads as it reads any other.
    collectCascadeValues(presentation, a, stack, base, a.cascadeValues, a.cascadePool);
    CssAnimatedTarget* kept = at != kHashMissing ? &a.targets.data[at] : nullptr;
    // Returns the style that the cascade gives with the values of the custom properties and those it reads, with one
    // reference that the caller holds. A style that no animation of a custom property decides is kept with what it
    // computed from, and the same inputs give it again.
    auto cascade = [&]() -> const CssComputedStyle* {
        if (a.custom.count == 0 && topLayer == input.topLayer && a.cascadeValues.count == 0) {
            cssComputedStyleRetain(base);
            return base;
        }
        bool keeps = a.custom.count == 0 && kept != nullptr;
        if (keeps && kept->cascaded != nullptr && kept->cascadedFrom == base && kept->cascadedTopLayer == topLayer &&
                sameCascadeValues(kept->cascadeValues, kept->cascadePool, a.cascadeValues, a.cascadePool)) {
            cssComputedStyleRetain(kept->cascaded);
            return kept->cascaded;
        }
        // The style is the element's at this time alone, which no memo of its styles keeps.
        CssCascadeInput animated = input;
        animated.fresh = false;
        animated.memo = nullptr;
        animated.customAnimations = a.custom.data;
        animated.customAnimationCount = a.custom.count;
        animated.animations = declareCascadeValues(a.cascadeValues, a.cascadePool, false, &a.animationDeclarations);
        animated.transitions = declareCascadeValues(a.cascadeValues, a.cascadePool, true, &a.transitionDeclarations);
        animated.topLayer = topLayer;
        PrCssPresentation* r = presentation;
        const CssComputedStyle* style =
            cssCascadeStyle(&r->rules, &r->threads.data[0].builder, &r->threads.data[0].scratch, animated);
        if (kept != nullptr) {
            cssAnimatedTargetForget(kept);
            if (keeps) {
                kept->cascadedFrom = base;
                cssComputedStyleRetain(base);
                kept->cascadedTopLayer = topLayer;
                for (const CssAnimatedCascadeValue& value : a.cascadeValues) {
                    CssAnimatedCascadeValue copy = value;
                    copy.value = cssValuePoolAddRun(&kept->cascadePool, cssValuePoolRun(&a.cascadePool, value.value));
                    kept->cascadeValues.push(copy);
                }
            }
        }
        return style;
    };
    const CssComputedStyle* style = cascade();
    // The keyframes that substitute custom properties compute again for those that the style presents, which keyframes
    // of the custom properties may animate (web-animations-1/#computing-property-values), and so do those relative to
    // the font, for the font and line height that the style's animated values give. If that changes a value that the
    // cascade reads, the style cascades again with it, and the keyframes compute again for the style it gives. The
    // cascade computes the custom properties, the font group, the line height and then the rest, each of which reads
    // only those before it, so that each round settles at least one more of them, and rounds past those settle nothing.
    const uint32_t kRounds = 4;
    for (uint32_t round = 0; round < kRounds; ++round) {
        bool contexted = false;
        bool reads = false;
        KeyframeContext keyframes{};
        for (uint32_t i = 0; i < stack.count; ++i) {
            PrCssKeyframeEffect* effect = stack.data[i];
            bool stale = (effect->substitutes && !cssCustomPropertiesEqual(effect->custom, style->custom)) ||
                readsOtherFont(effect, style);
            if (!effect->computed || cssEffectHasEndpoints(effect) || !stale)
                continue;
            if (!contexted) {
                keyframes = keyframeContext(style, context);
                keyframes.presentation = presentation;
                keyframes.target = target;
                contexted = true;
            }
            computeKeyframes(effect, keyframes);
            reads = reads || animatesRead(effect);
        }
        if (contexted)
            cssComputedStyleRelease(keyframes.reverted);
        if (!reads)
            break;
        RawArray<CssAnimatedCascadeValue> substituted;
        CssValuePool pool{};
        collectCascadeValues(presentation, a, stack, base, substituted, pool);
        bool same = sameCascadeValues(substituted, pool, a.cascadeValues, a.cascadePool);
        if (!same) {
            a.cascadeValues.clear();
            a.cascadePool.values.count = 0;
            a.cascadePool.text.count = 0;
            for (const CssAnimatedCascadeValue& value : substituted) {
                CssAnimatedCascadeValue copy = value;
                copy.value = cssValuePoolAddRun(&a.cascadePool, cssValuePoolRun(&pool, value.value));
                a.cascadeValues.push(copy);
            }
        }
        substituted.reset();
        cssValuePoolReset(&pool);
        if (same)
            break;
        cssComputedStyleRelease(style);
        style = cascade();
    }
    a.custom.clear();
    stack.reset();
    // The target is indexed while an effect targets it.
    if (kept != nullptr) {
        cssComputedStyleRelease(kept->cascaded);
        kept->cascaded = style != base ? style : nullptr;
        if (kept->cascaded != nullptr)
            cssComputedStyleRetain(kept->cascaded);
    }
    return style;
}

bool cssAnimateInvolvesCascade(PrCssPresentation* presentation, const PrDomNode* target, const CssComputedStyle* base,
        bool layered) {
    CssAnimations& a = animationsOf(presentation);
    uint32_t at = cssAnimatedTarget(a, originOf(target), pseudoOf(target));
    if (at == kHashMissing)
        return false;
    CssAnimatedTarget& kept = a.targets.data[at];
    for (uint32_t i = 0; i < kept.effects.count; ++i) {
        const PrCssKeyframeEffect* effect = kept.effects.data[i];
        if (effect->customProperties.count != 0 || effect->substitutes || animatesRead(effect) ||
                (layered && transitionsOverlay(effect)) || readsOtherFont(effect, base))
            return true;
    }
    cssAnimatedTargetForget(&kept);
    return false;
}

const CssComputedStyle* PR_NULLABLE cssAnimateCascadeStyle(const PrCssPresentation* presentation, const PrDomNode* target) {
    const CssAnimations& a = animationsOf(presentation);
    uint32_t at = cssAnimatedTarget(a, originOf(target), pseudoOf(target));
    return at != kHashMissing ? a.targets.data[at].cascaded : nullptr;
}

void cssAnimateCompositingChanged(PrCssPresentation* presentation) {
    const CssAnimations& a = animationsOf(presentation);
    for (const PrCssAnimation* animation : a.list) {
        const PrCssKeyframeEffect* effect = animation->effect;
        if (animation->composited && effect != nullptr && effect->target != nullptr)
            cssPresentationAnimateTarget(presentation, effect->target, effect->pseudo);
    }
}

const CssComputedStyle* cssAnimateApply(PrCssPresentation* presentation, const PrDomNode* target,
        const CssComputedStyle* base, bool composited, const CssColorEnvironment& environment) {
    CssAnimations& a = animationsOf(presentation);
    a.scratch.values.count = 0;
    a.scratch.text.count = 0;
    a.overridden.clear();
    a.overrides.clear();
    CssInterpolationContext interpolation = cssStyleInterpolationContext(base, environment);
    RawArray<PrCssKeyframeEffect*> stack;
    stackOf(presentation, target, stack);
    // The effects apply in composite order, each over what those below it give: the animation origin first, which
    // important declarations override, and then the transitions over it (css-cascade-5/#cascade-origin). Those of the
    // properties that the cascade reads apply in the cascade (cssAnimateCascade).
    bool inheritsReset = addEffectValues(presentation, a, stack, base, false, composited, false, interpolation);
    inheritsReset =
        addEffectValues(presentation, a, stack, base, true, composited, false, interpolation) || inheritsReset;
    stack.reset();
    if (a.overridden.count == 0) {
        cssComputedStyleRetain(base);
        return base;
    }
    CssStyleBuilder* builder = &presentation->threads.data[0].builder;
    CssComputedStyle* style = allocZeroed<CssComputedStyle>();
    style->references.storeRelaxed(1);
    style->custom = base->custom;
    if (style->custom != nullptr)
        cssCustomPropertiesRetain(style->custom);
    style->important = base->important;
    if (style->important != nullptr)
        cssImportantPropertiesRetain(style->important);
    style->locale = base->locale;
    style->appearance = base->appearance;
    style->flags = CssStyleFlags((base->flags & ~CssStyleFlag_Metrics) | (inheritsReset ? CssStyleFlag_InheritsReset : 0));
    for (uint32_t g = 0; g < CssStyleGroup_Count; ++g) {
        CssStyleGroupProperties members = cssStyleGroupProperties(CssStyleGroup(g));
        bool any = false;
        for (uint32_t o = 0; o < a.overridden.count && !any; ++o)
            any = cssStyleSlot(a.overridden.data[o]).group == g;
        if (!any) {
            cssStyleValuesRetain(base->groups[g]);
            style->groups[g] = base->groups[g];
            continue;
        }
        cssStyleBegin(builder);
        for (uint32_t p = 0; p < members.count; ++p) {
            CssValueRun run = cssStyleValue(base->groups[g], p);
            for (uint32_t o = 0; o < a.overridden.count; ++o) {
                if (a.overridden.data[o] == members.properties[p])
                    run = cssValuePoolRun(&a.scratch, a.overrides.data[o]);
            }
            cssStyleAddValue(builder, run);
        }
        style->groups[g] = cssStyleEnd(builder, CssStyleGroup(g));
    }
    // An animated justify-items passes its legacy position to the children whose own value is plain legacy.
    style->legacyItems = cssLegacyItems(cssComputedValue(style, PrCssProperty_JustifyItems));
    cssComputedStyleSetFontBases(style);
    return style;
}

CssAnimateSideEffects cssAnimateSideEffects(const PrCssPresentation* presentation, const PrDomNode* target) {
    CssAnimateSideEffects side{};
    const RawArray<PrCssKeyframeEffect*>* effects = effectsOf(presentation, target);
    for (uint32_t i = 0; effects != nullptr && i < effects->count; ++i) {
        const PrCssKeyframeEffect* effect = effects->data[i];
        PrLayoutComputedTiming timing = cssAnimationComputedTiming(effect->animation);
        // An effect is in effect while it has a progress. It is current before its active interval, and in it until its
        // animation finishes.
        PrCssPlayState state = prCssAnimationPlayState(effect->animation);
        bool finished = state == PrCssPlayState_Finished;
        bool started = timing.phase != PrLayoutEffectPhase_None && timing.phase != PrLayoutEffectPhase_Before;
        bool current = timing.phase == PrLayoutEffectPhase_Before || (started && !finished);
        // A composited effect on a progress-based timeline keeps its layer while its animation plays or finished, since
        // a scroll alone brings it back into effect, which the compositor then shows from its track.
        bool scrolled = cssTimelineIsProgress(effect->animation->timeline) && (state == PrCssPlayState_Running || finished);
        if (effect->animation->composited && presentation->compositing && scrolled)
            side.layer = true;
        if (prF64IsNan(timing.progress) && !current)
            continue;
        side.layer = side.layer || (effect->animation->composited && presentation->compositing);
        for (uint32_t k = 0; k < effect->frames.count; ++k)
            side.will |= cssWillChangeFromProperty(effect->frames.data[k].property);
    }
    return side;
}

void cssAnimateDependentScrolls(PrCssPresentation* presentation, AnimationNodeFn layoutNode, RawArray<PrLayoutNode>* out) {
    CssAnimations& a = animationsOf(presentation);
    out->clear();
    // Many effects follow one timeline, whose container the last layout finds once for them all.
    RawArray<const PrCssTimeline*> followed;
    for (const CssAnimatedTarget& animated : a.targets) {
        for (const PrCssKeyframeEffect* effect : animated.effects) {
            const PrCssAnimation* animation = effect->animation;
            PrCssPlayState state = prCssAnimationPlayState(animation);
            bool plays = state == PrCssPlayState_Running || state == PrCssPlayState_Finished;
            if (!plays || !cssTimelineIsProgress(animation->timeline) ||
                    animation->replaceState == PrCssReplaceState_Removed)
                continue;
            // A composited effect plays on its target's box wherever the compositor scrolls, once the target's box is a
            // layer for it.
            const PrDomNode* target = animated.element;
            if (animated.pseudo != CssPseudo_None)
                target = cssPresentationPseudoNode(presentation, animated.element, animated.pseudo);
            if (target == nullptr)
                continue;
            if (animation->composited && effect->computed && layoutNode(presentation, target) != kPrLayoutNodeNone)
                continue;
            followed.push(animation->timeline);
        }
    }
    sortItems(followed.span(), [](const PrCssTimeline* x, const PrCssTimeline* y) { return x < y; });
    for (uint32_t i = 0; i < followed.count; ++i) {
        PrLayoutNode container = kPrLayoutNodeNone;
        if ((i == 0 || followed.data[i] != followed.data[i - 1]) &&
                cssPresentationTimelineContainer(presentation, followed.data[i], &container))
            out->push(container);
    }
    followed.reset();
    // In order, and each once, so that the same containers make the same set whatever order the targets are in.
    sortItems(out->span(), [](PrLayoutNode x, PrLayoutNode y) { return x < y; });
    uint32_t kept = 0;
    for (uint32_t i = 0; i < out->count; ++i) {
        if (kept == 0 || out->data[i] != out->data[kept - 1])
            out->data[kept++] = out->data[i];
    }
    out->count = kept;
}

const RawArray<PrLayoutTrack>& cssAnimateTracks(PrCssPresentation* presentation, AnimationNodeFn layoutNode,
        AnimationBaseFn baseOf) {
    CssAnimations& a = animationsOf(presentation);
    a.tracks.clear();
    a.keyframes.clear();
    // A keyframe of a composited effect, from a computed value. A transform's keyframe holds the base's individual
    // transforms before the animated list, which interpolate as equal functions.
    auto frame = [](double offset, PrCssProperty property, CssValueRun value, PrLayoutEasing easing,
            const CssComputedStyle* base) {
        PrLayoutKeyframe made{};
        made.offset = offset;
        made.easing = easing;
        made.opacity = value.count == 1 && cssValueIsNumeric(value.values[0].kind) ? float(value.values[0].number) : 1;
        if (property == PrCssProperty_Transform)
            made.transform = cssTransformFunctions(cssComputedValue(base, PrCssProperty_Translate),
                cssComputedValue(base, PrCssProperty_Rotate), cssComputedValue(base, PrCssProperty_Scale), value);
        return made;
    };
    // Tracks refer to their keyframes by index until every keyframe is made, because the keyframes move while they are
    // added.
    RawArray<uint32_t> starts;
    RawArray<PrCssKeyframeEffect*> stack;
    for (uint32_t t = 0; t < a.targets.count; ++t) {
        const CssAnimatedTarget& animated = a.targets.data[t];
        const RawArray<PrCssKeyframeEffect*>& effects = animated.effects;
        stack.clear();
        stack.append(effects.data, effects.count);
        sortItems(stack.span(), [](PrCssKeyframeEffect* x, PrCssKeyframeEffect* y) {
            return cssAnimationBefore(x->animation, y->animation);
        });
        for (uint32_t i = 0; i < stack.count; ++i) {
            const PrCssKeyframeEffect* effect = stack.data[i];
            const PrCssAnimation* animation = effect->animation;
            // A frame makes every animation ready whose timeline is active, so one that is still pending has no time.
            if (!animation->composited || !effect->computed || animation->replaceState == PrCssReplaceState_Removed ||
                    animation->pending != CssPendingTask_None || prF64IsNan(cssAnimationCurrentTime(animation)))
                continue;
            const PrDomNode* target = animated.element;
            if (animated.pseudo != CssPseudo_None) {
                target = cssPresentationPseudoNode(presentation, animated.element, animated.pseudo);
                if (target == nullptr)
                    continue;
            }
            PrLayoutNode node = layoutNode(presentation, target);
            const CssComputedStyle* base = node != kPrLayoutNodeNone ? baseOf(presentation, target) : nullptr;
            if (base == nullptr)
                continue;
            // An animation on a progress-based timeline plays on its scroll, which an inactive timeline has none of.
            bool progress = cssTimelineIsProgress(animation->timeline);
            PrLayoutTrackScroll scroll{};
            if (progress && !cssPresentationTrackScroll(presentation, animation->timeline, &scroll))
                continue;
            CssValueRun defaultEasing = listRun(effect->defaultEasing);
            PrLayoutEasing easing = defaultEasing.count != 0 ? cssEasing(defaultEasing) : prLayoutEasingLinear();
            const PrCssProperty effects2[] = {PrCssProperty_Opacity, PrCssProperty_Transform};
            for (PrCssProperty property : effects2) {
                uint32_t start = a.keyframes.count;
                CssValueRun underlying = cssComputedValue(base, property);
                for (uint32_t k = 0; k < effect->frames.count; ++k) {
                    const CssAnimateKeyframe& key = effect->frames.data[k];
                    if (key.property != property)
                        continue;
                    // The base value stands in at the offsets that no keyframe gives.
                    if (a.keyframes.count == start && key.offset > 0)
                        a.keyframes.push(frame(0, property, underlying, easing, base));
                    CssValueRun own = cssValuePoolRun(&effect->values, key.easing);
                    a.keyframes.push(frame(key.offset, property, cssValuePoolRun(&effect->values, key.value),
                        own.count != 0 ? cssEasing(own) : easing, base));
                }
                if (a.keyframes.count == start)
                    continue;
                if (a.keyframes.data[a.keyframes.count - 1].offset < 1)
                    a.keyframes.push(frame(1, property, underlying, easing, base));
                PrLayoutTrack track{};
                track.node = node;
                track.effect = property == PrCssProperty_Opacity ? PrLayoutEffect_Opacity : PrLayoutEffect_Transform;
                track.playback = animation->playback;
                track.scrolled = progress;
                if (progress) {
                    track.scroll = scroll;
                    // A finished animation holds the time that it last sampled, past its end, until its timeline moves
                    // back (web-animations-1/#update-an-animations-finished-state). Its effect shows the same past its
                    // end without the hold, so a track on a scroll plays from its start time wherever the compositor
                    // scrolls.
                    if (!prF64IsNan(track.playback.startTime))
                        track.playback.holdTime = kPrF64Nan;
                } else if (animation->timeline != nullptr && !prF64IsNan(track.playback.startTime))
                    track.playback.startTime += animation->timeline->originTime;
                track.timing = cssEffectUsedTiming(effect);
                track.keyframeCount = a.keyframes.count - start;
                a.tracks.push(track);
                starts.push(start);
            }
        }
    }
    stack.reset();
    for (uint32_t i = 0; i < a.tracks.count; ++i)
        a.tracks.data[i].keyframes = a.keyframes.data + starts.data[i];
    starts.reset();
    return a.tracks;
}

bool cssAnimateHas(const PrCssPresentation* presentation, const PrDomNode* target) {
    return effectsOf(presentation, target) != nullptr;
}

bool cssAnimateDeclaresTimelines(const PrCssPresentation* presentation, const PrDomElement* element) {
    return declarationsOf(animationsOf(presentation), element) != kHashMissing;
}

void cssAnimateForget(PrCssPresentation* presentation, const PrDomNode* target) {
    if (target->type != DomTargetType_PseudoElement) {
        CssAnimations& a = animationsOf(presentation);
        uint32_t at = declarationsOf(a, originOf(target));
        if (at != kHashMissing)
            eraseDeclarations(a, at);
    }
    const RawArray<PrCssKeyframeEffect*>* effects = effectsOf(presentation, target);
    if (effects == nullptr)
        return;
    RawArray<PrCssAnimation*> owned;
    for (uint32_t i = 0; i < effects->count; ++i) {
        PrCssKeyframeEffect* effect = effects->data[i];
        effect->computed = cssEffectHasEndpoints(effect);
        if (effect->animation->owner == presentation)
            owned.push(effect->animation);
    }
    for (uint32_t i = 0; i < owned.count; ++i)
        disown(owned.data[i]);
    owned.reset();
}

bool cssAnimateResolveTimelines(PrCssPresentation* presentation) {
    CssAnimations& a = animationsOf(presentation);
    if (!a.namesStale)
        return false;
    a.namesStale = false;
    RawArray<PrCssAnimation*> named;
    for (uint32_t t = 0; t < a.targets.count; ++t) {
        const RawArray<PrCssKeyframeEffect*>& effects = a.targets.data[t].effects;
        for (uint32_t i = 0; i < effects.count; ++i) {
            PrCssAnimation* animation = effects.data[i]->animation;
            if (animation->owner == presentation && !prRawStringIsNull(&animation->timelineName))
                named.push(animation);
        }
    }
    bool changed = false;
    for (uint32_t i = 0; i < named.count; ++i) {
        PrCssAnimation* animation = named.data[i];
        PrCssTimeline* timeline =
            targetTimeline(a, animation->effect->target, prRawStringView(&animation->timelineName),
                animation->timelineTree);
        if (timeline == animation->timeline)
            continue;
        cssAnimationSetTimeline(animation, timeline);
        changed = true;
    }
    named.reset();
    return changed;
}

void cssAnimateAttach(PrCssPresentation* presentation) {
    animationsOf(presentation).active = true;
}

void cssAnimateDetach(PrCssPresentation* presentation) {
    CssAnimations& animations = animationsOf(presentation);
    RawArray<PrCssAnimation*> owned;
    for (uint32_t i = 0; i < animations.list.count; ++i) {
        if (animations.list.data[i]->owner == presentation)
            owned.push(animations.list.data[i]);
    }
    for (uint32_t i = 0; i < owned.count; ++i) {
        owned.data[i]->owner = nullptr;
        cssAnimationCancel(owned.data[i]);
    }
    owned.reset();
    while (animations.declarations.count != 0)
        eraseDeclarations(animations, animations.declarations.count - 1);
    animations.namesStale = false;
    animations.active = false;
    RawArray<PrCssAnimation*> listed = animations.list;
    animations.list = {};
    for (uint32_t i = 0; i < listed.count; ++i) {
        listed.data[i]->listed = false;
        if (animations.callback.listed != nullptr)
            animations.callback.listed(animations.callback.context, listed.data[i], false);
        domEventTargetUnhold(listed.data[i]);
    }
    listed.reset();
    for (uint32_t i = 0; i < animations.events.count; ++i)
        cssAnimateEventReset(&animations.events.data[i]);
    animations.events.clear();
}

void cssAnimateUpdate(PrCssPresentation* presentation, double time) {
    CssAnimations& a = animationsOf(presentation);
    a.active = true;
    bool moved = time != a.time;
    a.time = time;
    a.staleSampled = false;
    // The progress-based timelines take their times from the last layout (scroll-animations-1/#event-loop).
    RawArray<PrCssTimeline*> changed;
    sampleTimelines(presentation, &changed);
    updateAnimations(presentation, moved);
    placeKeyframes(a);
    revisitRanges(presentation, changed);
    changed.reset();
    // A driver may add or remove drivers while it updates. An added driver first updates in the next update. A driver
    // removed before its turn does not update.
    RawArray<CssAnimationDriver> drivers;
    drivers.append(a.drivers.span());
    for (uint32_t i = 0; i < drivers.count; ++i) {
        bool registered = false;
        for (uint32_t j = 0; j < a.drivers.count && !registered; ++j)
            registered = a.drivers.data[j].context == drivers.data[i].context;
        if (registered)
            drivers.data[i].update(drivers.data[i].context, time);
    }
    drivers.reset();
}

bool cssAnimateSettle(PrCssPresentation* presentation) {
    if (!animationsOf(presentation).active)
        return false;
    CssAnimations& a = animationsOf(presentation);
    bool timelines = !a.staleSampled && updateStaleTimelines(presentation);
    a.staleSampled = true;
    bool ready = makeReady(presentation);
    return timelines || ready;
}

void cssAnimateSampleStaleAgain(PrCssPresentation* presentation) {
    animationsOf(presentation).staleSampled = false;
}

void cssAnimateQueueCancelEvent(PrCssAnimation* animation) {
    // A CSS animation or transition that its style owns, and whose effect had not ended, reports its cancellation.
    if (animation->owner == nullptr || animation->effect == nullptr)
        return;
    AnimationPhase phase = animation->eventPhase;
    if (phase == AnimationPhase_Idle || phase == AnimationPhase_After)
        return;
    double current = cssAnimationCurrentTime(animation);
    const PrLayoutEffectTiming t = cssEffectUsedTiming(animation->effect);
    double active = cssAnimationComputedTiming(animation).activeDuration;
    double elapsed = prF64IsNan(current) ? 0 : prF64Max(prF64Min(current - t.delay, active), 0);
    double now = animation->timeline != nullptr ? prCssTimelineCurrentTime(animation->timeline) : kPrF64Nan;
    PrStringView type = animation->kind == PrCssAnimationKind_Transition ? "transitioncancel" : "animationcancel";
    queueCssEvent(animation, type, elapsed, cssAnimationDocumentTime(animation, now));
    animation->eventPhase = AnimationPhase_Idle;
}

RawArray<CssAnimateEvent> cssAnimateTakeEvents(PrDomDocument* document) {
    CssAnimations& a = cssAnimations(document);
    RawArray<CssAnimateEvent> events = a.events;
    a.events = {};
    // web-animations-1/#update-animations-and-send-events: by scheduled time, those with none first, and then in
    // composite order.
    stableSortItems(events.span(), [](const CssAnimateEvent& x, const CssAnimateEvent& y) {
        bool xNone = prF64IsNan(x.scheduled);
        bool yNone = prF64IsNan(y.scheduled);
        if (xNone != yNone)
            return xNone;
        if (!xNone && x.scheduled != y.scheduled)
            return x.scheduled < y.scheduled;
        return x.animation != y.animation && cssAnimationBefore(x.animation, y.animation);
    });
    return events;
}

void cssAnimateEventReset(CssAnimateEvent* event) {
    prRawStringReset(&event->name);
    if (event->kind == PrDomEventKind_AnimationPlayback)
        domEventTargetUnhold(static_cast<PrCssAnimation*>(event->target));
    else
        domNodeUnhold(static_cast<PrDomElement*>(event->target));
    prCssAnimationRelease(event->animation);
}

bool cssAnimateHaveEventsAhead(PrDomDocument* document) {
    const CssAnimations& a = cssAnimations(document);
    for (uint32_t i = 0; i < a.list.count; ++i) {
        const PrCssAnimation* animation = a.list.data[i];
        bool timed = animation->timeline != nullptr && !prF64IsNan(prCssTimelineCurrentTime(animation->timeline));
        if ((animation->pending != CssPendingTask_None && timed) || animation->finishScheduled)
            return true;
        // A running animation has its end ahead, unless it has none. The iterations of an infinite CSS animation do not
        // count, so a page with one can be idle once it has started. One on a progress-based timeline moves only as its
        // timeline does, which time does not move.
        if (prCssAnimationPlayState(animation) != PrCssPlayState_Running || animation->effect == nullptr ||
                cssTimelineIsProgress(animation->timeline))
            continue;
        PrLayoutComputedTiming timing = cssAnimationComputedTiming(animation);
        if (timing.phase == PrLayoutEffectPhase_Before || prF64IsFinite(timing.endTime))
            return true;
    }
    for (uint32_t i = 0; i < a.drivers.count; ++i) {
        if (a.drivers.data[i].nextEventTime(a.drivers.data[i].context, a.time) >= 0)
            return true;
    }
    return false;
}

double cssAnimateNextEventTime(PrDomDocument* document) {
    const CssAnimations& a = cssAnimations(document);
    double time = a.time;
    double next = -1;
    auto ahead = [&](double at) {
        if (at > time && (next < 0 || at < next))
            next = at;
    };
    for (uint32_t i = 0; i < a.list.count; ++i) {
        const PrCssAnimation* animation = a.list.data[i];
        bool timed = animation->timeline != nullptr && !prF64IsNan(prCssTimelineCurrentTime(animation->timeline));
        if (animation->pending != CssPendingTask_None && timed)
            return time;
        if (animation->effect == nullptr || !prLayoutPlaybackMoves(&animation->playback) ||
                prF64IsNan(animation->playback.startTime) || cssTimelineIsProgress(animation->timeline))
            continue;
        if (animation->owner != nullptr && eventPhaseOf(animation) != animation->eventPhase)
            return time;
        // The boundaries of the effect's phases and iterations, and its end, on the document's timeline.
        const PrLayoutEffectTiming& t = animation->effect->timing;
        PrLayoutComputedTiming computed = cssAnimationComputedTiming(animation);
        double origin = animation->timeline != nullptr ? animation->timeline->originTime : 0;
        auto at = [&](double local) {
            return animation->playback.startTime + local / animation->playback.rate + origin;
        };
        ahead(at(t.delay));
        ahead(at(t.delay + computed.activeDuration));
        ahead(at(computed.endTime));
        if (computed.phase == PrLayoutEffectPhase_Active && t.duration > 0 && prF64IsFinite(computed.currentIteration)) {
            double boundary = (computed.currentIteration + (animation->playback.rate > 0 ? 1 : 0) - t.iterationStart);
            ahead(at(t.delay + boundary * t.duration));
        }
    }
    for (uint32_t i = 0; i < a.drivers.count; ++i) {
        double at = a.drivers.data[i].nextEventTime(a.drivers.data[i].context, time);
        if (at == time)
            return time;
        ahead(at);
    }
    return next;
}

bool cssAnimateIsAnimating(PrDomDocument* document) {
    const CssAnimations& a = cssAnimations(document);
    for (uint32_t i = 0; i < a.list.count; ++i) {
        const PrCssAnimation* animation = a.list.data[i];
        bool timed = animation->timeline != nullptr && !prF64IsNan(prCssTimelineCurrentTime(animation->timeline));
        if (animation->pending != CssPendingTask_None && timed)
            return true;
        // An animation on a progress-based timeline moves only as its timeline does, which time does not move.
        if (animation->effect != nullptr && prLayoutPlaybackMoves(&animation->playback) &&
                prCssAnimationPlayState(animation) == PrCssPlayState_Running &&
                !cssTimelineIsProgress(animation->timeline))
            return true;
    }
    for (uint32_t i = 0; i < a.drivers.count; ++i) {
        if (a.drivers.data[i].animating(a.drivers.data[i].context))
            return true;
    }
    return false;
}

} // namespace pr_impl
