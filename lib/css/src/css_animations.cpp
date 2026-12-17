// The animation model of a document: its timelines, keyframe effects and animations, and the algorithms of their
// interfaces (web-animations-1/#animations, #keyframe-effects).
//
// web-animations-1 - https://drafts.csswg.org/web-animations-1/
// web-animations-2 - https://drafts.csswg.org/web-animations-2/
// css-animations-2 - https://drafts.csswg.org/css-animations-2/

#include "css/src/css_animations.h"

#include "pr/alloc.h"
#include "pr/css_presentation.h"
#include "pr/float.h"
#include "pr/hash_index.h"
#include "pr/sort.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "css/src/css_animate.h"
#include "css/src/css_math.h"
#include "css/src/css_parse.h"
#include "css/src/css_presentation.h"
#include "css/src/css_presentation_hooks.h"
#include "css/src/css_property.h"
#include "css/src/css_root.h"
#include "css/src/css_selector.h"
#include "css/src/css_selector_match.h"
#include "css/src/css_serialize.h"
#include "css/src/css_shorthand.h"
#include "css/src/css_style.h"
#include "css/src/css_syntax.h"
#include "css/src/css_unit.h"
#include "dom/src/dom_event.h"
#include "dom/src/dom_node.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Promises

void settle(PrCssAnimation* animation, PrCssAnimationPromise promise, PrCssPromiseState state) {
    PrCssPromiseState& at = promise == PrCssAnimationPromise_Ready ? animation->ready : animation->finished;
    if (at != PrCssPromiseState_Pending)
        return;
    at = state;
    uint32_t generation =
        promise == PrCssAnimationPromise_Ready ? animation->readyGeneration : animation->finishedGeneration;
    const PrCssAnimationCallback& callback = cssAnimations(animation->document).callback;
    if (callback.promiseSettled != nullptr)
        callback.promiseSettled(callback.context, animation, promise, generation, state);
}

// Replaces the promise with a new pending one.
void renew(PrCssAnimation* animation, PrCssAnimationPromise promise) {
    if (promise == PrCssAnimationPromise_Ready) {
        ++animation->readyGeneration;
        animation->ready = PrCssPromiseState_Pending;
    } else {
        ++animation->finishedGeneration;
        animation->finished = PrCssPromiseState_Pending;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Times

double timelineTime(const PrCssAnimation* animation) {
    return animation->timeline != nullptr ? prCssTimelineCurrentTime(animation->timeline) : kPrF64Nan;
}

bool timelineActive(const PrCssAnimation* animation) {
    return !prF64IsNan(timelineTime(animation));
}

double effectiveRate(const PrCssAnimation* animation) {
    return animation->hasPendingRate ? animation->pendingRate : animation->playback.rate;
}

void applyPendingRate(PrCssAnimation* animation) {
    if (!animation->hasPendingRate)
        return;
    animation->playback.rate = animation->pendingRate;
    animation->hasPendingRate = false;
}

// The current time with the hold time taken as unresolved (web-animations-1/#update-an-animations-finished-state).
double unheldTime(const PrCssAnimation* animation) {
    PrLayoutPlayback playback = animation->playback;
    playback.holdTime = kPrF64Nan;
    return prLayoutPlaybackCurrentTime(&playback, timelineTime(animation));
}

double effectEnd(const PrCssAnimation* animation) {
    return animation->effect != nullptr ? cssEffectEndTime(animation->effect) : 0;
}

// An animation's playback with its pending playback rate, which aligning its start time and running its pending task
// change together (web-animations-1/#pending-playback-rate).
struct PendingPlayback {
    PrLayoutPlayback playback;
    bool hasPendingRate;
    double pendingRate;
};

PendingPlayback pendingPlaybackOf(const PrCssAnimation* animation) {
    return PendingPlayback{
        .playback = animation->playback,
        .hasPendingRate = animation->hasPendingRate,
        .pendingRate = animation->pendingRate,
    };
}

void storePendingPlayback(PrCssAnimation* animation, const PendingPlayback& p) {
    animation->playback = p.playback;
    animation->hasPendingRate = p.hasPendingRate;
    animation->pendingRate = p.pendingRate;
}

void applyRate(PendingPlayback& p) {
    if (!p.hasPendingRate)
        return;
    p.playback.rate = p.pendingRate;
    p.hasPendingRate = false;
}

// Records whether the animation's finish notification steps wait for a microtask. Those steps settle the animation's
// finished promise and queue its finish event, so a scheduled notification holds the animation (domEventTargetHold).
void setFinishScheduled(PrCssAnimation* animation, bool scheduled) {
    if (animation->finishScheduled == scheduled)
        return;
    animation->finishScheduled = scheduled;
    if (scheduled)
        domEventTargetHold(animation);
    else
        domEventTargetUnhold(animation);
}

// Returns true if the animation's timeline is progress-based, which web-animations-2 calls a finite timeline.
bool finiteTimeline(const PrCssAnimation* animation) {
    return cssTimelineIsProgress(animation->timeline);
}

// Writes the attachment range of an animation on a progress-based timeline as times on the timeline: its range while
// the timeline is active, and the whole timeline otherwise (scroll-animations-1/#named-range-animation-declaration).
void attachmentRange(const PrCssAnimation* animation, double* start, double* end) {
    *start = 0;
    *end = 100;
    if (!timelineActive(animation))
        return;
    *start = cssTimelineOffsetTime(animation->timeline, cssValueListRun(&animation->rangeStart), false);
    *end = cssTimelineOffsetTime(animation->timeline, cssValueListRun(&animation->rangeEnd), true);
}

// Returns true if the animation's start time aligns to its attachment range
// (web-animations-2/#auto-aligning-start-time).
bool alignsStart(const PrCssAnimation* animation) {
    if (!animation->autoAlign || !timelineActive(animation))
        return false;
    PrCssPlayState state = prCssAnimationPlayState(animation);
    return state != PrCssPlayState_Idle && (state != PrCssPlayState_Paused || prF64IsNan(animation->playback.holdTime));
}

// Aligns `p`, the animation's playback, to its attachment range, which alignsStart says it does.
void alignStart(const PrCssAnimation* animation, PendingPlayback& p) {
    double start = 0;
    double end = 0;
    attachmentRange(animation, &start, &end);
    p.playback.startTime = (p.hasPendingRate ? p.pendingRate : p.playback.rate) >= 0 ? start : end;
    applyRate(p);
    p.playback.holdTime = kPrF64Nan;
}

// Runs `task` on `p` at `readyTime` (web-animations-1/#pending-play-task and #pending-pause-task).
void runTask(CssPendingTask task, PendingPlayback& p, double readyTime) {
    PrLayoutPlayback& b = p.playback;
    if (task == CssPendingTask_Play) {
        if (!prF64IsNan(b.holdTime)) {
            applyRate(p);
            b.startTime = b.rate != 0 ? readyTime - b.holdTime / b.rate : readyTime;
            if (b.rate != 0)
                b.holdTime = kPrF64Nan;
        } else if (!prF64IsNan(b.startTime) && p.hasPendingRate) {
            double match = (readyTime - b.startTime) * b.rate;
            applyRate(p);
            if (b.rate == 0)
                b.holdTime = match;
            b.startTime = b.rate != 0 ? readyTime - match / b.rate : readyTime;
        }
    } else if (task == CssPendingTask_Pause) {
        if (!prF64IsNan(b.startTime) && prF64IsNan(b.holdTime))
            b.holdTime = (readyTime - b.startTime) * b.rate;
        applyRate(p);
        b.startTime = kPrF64Nan;
    }
}

// Records that the animation's task became pending, which asks for a frame to make it ready.
void awaitRender(PrCssAnimation* animation) {
    cssAnimations(animation->document).awaitsRender = true;
}

// Schedules the animation's pending play task, with a new ready promise unless a task was already pending.
void schedulePlay(PrCssAnimation* animation) {
    if (animation->pending == CssPendingTask_None)
        renew(animation, PrCssAnimationPromise_Ready);
    animation->pending = CssPendingTask_Play;
    awaitRender(animation);
}

// Returns `timeline`, which a script made, sampled at once as the document is laid out now, rather than waiting for the
// next update of the animations to give it a time.
PrCssTimeline* sampledNow(PrDomDocument* document, PrCssTimeline* timeline) {
    if (PrCssPresentation* presentation = cssPresentationOf(document)) {
        cssPresentationFlush(presentation);
        cssPresentationSampleTimeline(presentation, timeline);
    }
    return timeline;
}

// Reads `text`, one item of the list that `property` takes, into `out`. Returns false if it is not one, as a CSS-wide
// keyword and a substitution, which a declaration of the property takes, are not, or if it has a length relative to a
// font, the viewport or a container, which no element's style computes here.
bool parseItem(PrCssProperty property, PrStringView text, CssValueList* out) {
    CssTokenScratch scratch{};
    CssTokenArray tokens{};
    cssTokenize(&tokens, &scratch, text);
    CssTokenStream ts = cssStream(&tokens);
    CssValuePool pool{};
    CssMatchState state{};
    CssValueSpan span{};
    bool parsed = cssParsePropertyValue(property, CssValueOwner_Element, &ts, &pool, &state, &span);
    CssValueRun run = cssValuePoolRun(&pool, span);
    for (uint32_t i = 0; parsed && i < run.count; i += run.values[i].next) {
        const CssValueNode* value = &run.values[i];
        bool wide = value->kind == PrCssValueKind_Keyword && cssIsCssWideKeyword(cssValueKeyword(value));
        parsed = !cssValueIsLiteral(value, ',') && !wide && value->kind != PrCssValueKind_Tokens;
    }
    for (uint32_t i = 0; parsed && i < run.count; ++i) {
        const CssValueNode* value = &run.values[i];
        parsed = value->kind != PrCssValueKind_Dimension || cssUnitCategory(value->unit) != CssUnitCategory_Length ||
            cssUnitScale(value->unit) != 0;
    }
    if (parsed)
        *out = cssValueListCopy(run);
    cssMatchStateReset(&state);
    cssValuePoolReset(&pool);
    cssTokenArrayReset(&tokens);
    cssTokenScratchReset(&scratch);
    return parsed;
}

// Writes the distances along the axis of a progress-based timeline of `kind`, over `g`, at which the named timeline
// range `range` starts and ends (scroll-animations-1/#view-timelines-ranges). Every range of a scroll progress
// timeline, and the scroll range of a view progress timeline, is the whole scroll range; normal is the cover range.
void rangeBounds(PrCssTimelineKind kind, const CssTimelineGeometry& g, PrCssKeyword range, double* from, double* to) {
    if (kind != PrCssTimelineKind_View || range == PrCssKeyword_Scroll) {
        *from = 0;
        *to = g.range;
        return;
    }
    // The scroll offsets at which an edge of the subject meets an edge of the visibility range.
    double startAtEnd = g.subjectStart - g.visibleEnd;
    double endAtStart = g.subjectEnd - g.visibleStart;
    double startAtStart = g.subjectStart - g.visibleStart;
    double endAtEnd = g.subjectEnd - g.visibleEnd;
    double containStart = prF64Min(startAtStart, endAtEnd);
    double containEnd = prF64Max(startAtStart, endAtEnd);
    switch (range) {
        case PrCssKeyword_Contain: *from = containStart; *to = containEnd; return;
        case PrCssKeyword_Entry: *from = startAtEnd; *to = containStart; return;
        case PrCssKeyword_Exit: *from = containEnd; *to = endAtStart; return;
        case PrCssKeyword_EntryCrossing: *from = startAtEnd; *to = endAtEnd; return;
        case PrCssKeyword_ExitCrossing: *from = startAtStart; *to = endAtStart; return;
        default: *from = startAtEnd; *to = endAtStart; return;
    }
}

// Returns the time of a progress-based timeline, which is active, at the scroll offset `distance`: its progress through
// its cover range, a percentage (scroll-animations-1/#scroll-timeline-progress,
// scroll-animations-1/#view-timeline-progress). A view progress timeline's time runs on outside [0, 100].
double timeAt(const PrCssTimeline* timeline, double distance) {
    double start = 0;
    double end = 0;
    rangeBounds(timeline->kind, timeline->geometry, PrCssKeyword_Cover, &start, &end);
    return end > start ? (distance - start) / (end - start) * 100 : 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// The document's list

void list(PrCssAnimation* animation) {
    if (animation->listed || !cssAnimations(animation->document).active)
        return;
    animation->listed = true;
    domEventTargetHold(animation);
    CssAnimations& animations = cssAnimations(animation->document);
    animations.list.push(animation);
    if (animations.callback.listed != nullptr)
        animations.callback.listed(animations.callback.context, animation, true);
}

// Returns true if the animation may still apply its effect, run a task, or notify something, so that the document runs
// it. An animation that a style owns runs while the style does.
bool runs(const PrCssAnimation* animation) {
    if (animation->owner != nullptr)
        return true;
    // A progress-based timeline moves either way, and becomes active as a layout gives it a scroll container, so an
    // animation on one that plays, or is to, runs: it may become ready, finish, or play again from its end. A paused
    // one holds its time.
    if (finiteTimeline(animation))
        return animation->pending != CssPendingTask_None || !prF64IsNan(animation->playback.startTime) ||
            animation->finishScheduled;
    // An animation off an active document timeline never becomes ready, and its time does not move.
    if (!timelineActive(animation))
        return false;
    // A pending task waits for the frame that makes the animation ready (cssAnimateSettle), whatever its state.
    if (animation->pending != CssPendingTask_None)
        return true;
    PrCssPlayState state = prCssAnimationPlayState(animation);
    if (state == PrCssPlayState_Idle)
        return false;
    if (state != PrCssPlayState_Finished || animation->finishScheduled)
        return true;
    // A finished animation runs while its effect fills, or until its finished promise settles.
    return animation->finished == PrCssPromiseState_Pending ||
        (animation->effect != nullptr && !prF64IsNan(cssAnimationComputedTiming(animation).activeTime));
}

uint32_t targetHash(const PrDomElement* element, CssPseudo pseudo) {
    uint64_t key = uint64_t(uintptr_t(element)) ^ (uint64_t(pseudo) << 1);
    return KeyIndex::hashOf(key);
}

// The class of an animation in composite order: transitions, then CSS animations, then the rest
// (css-transitions-2/#animation-composite-order, css-animations-2/#animation-composite-order). An animation that its
// style no longer owns sorts with the rest.
int compositeClass(const PrCssAnimation* animation) {
    if (animation->owner == nullptr)
        return 2;
    return animation->kind == PrCssAnimationKind_Transition ? 0 : 1;
}

// Writes the pseudo-element that a selector names (web-animations-1/#dom-keyframeeffect-pseudoelement), which is
// CssPseudo_Count for one that no presentation animates, and its text, with a legacy single colon made double. Returns
// false if `text` is not a <pseudo-element-selector>.
bool parsePseudo(PrStringView text, CssPseudo* pseudo, PrRawString* name) {
    if (text.size < 2 || text.data[0] != ':')
        return false;
    PrCssSelectors* selectors = cssParseDomSelectors(text);
    if (selectors == nullptr)
        return false;
    bool valid = false;
    const CssComplexSelector* complex = &selectors->complex[selectors->list.first];
    if (selectors->list.count == 1 && (complex->flags & CssComplexFlag_Invalid) == 0 && complex->compoundCount == 1) {
        const CssCompoundSelector* compound = &selectors->compounds[complex->compound];
        valid = compound->simpleCount == 1 && selectors->simple[compound->simple].kind == CssSimpleKind_PseudoElement;
    }
    if (valid) {
        CssPseudo found = cssSelectorPseudo(selectors, selectors->list.first);
        bool animated = found == CssPseudo_Before || found == CssPseudo_After || found == CssPseudo_Marker ||
            found == CssPseudo_Backdrop;
        *pseudo = animated ? found : CssPseudo_Count;
        if (*pseudo != CssPseudo_Count) {
            *name = prRawStringCopy(cssPseudoName(*pseudo));
        } else if (text.size > 1 && text.data[1] != ':') {
            PrTextBuffer doubled{};
            prTextBufferAppend(&doubled, ":");
            prTextBufferAppend(&doubled, text);
            *name = prRawStringCopy(prTextBufferView(&doubled));
            prTextBufferReset(&doubled);
        } else {
            *name = prRawStringCopy(text);
        }
    }
    cssSelectorsDestroy(selectors);
    return valid;
}

// Returns true if the members of `timing` that `members` names are values that an effect takes
// (web-animations-1/#updating-animationeffect-timing). The easing is checked as it is parsed.
bool timingValid(const PrCssEffectTiming& timing, PrCssTimingMembers members) {
    if ((members & PrCssTimingMember_IterationStart) != 0 && !(timing.iterationStart >= 0))
        return false;
    if ((members & PrCssTimingMember_Iterations) != 0 && !(timing.iterations >= 0))
        return false;
    if ((members & PrCssTimingMember_Duration) != 0 && !prF64IsNan(timing.duration) && !(timing.duration >= 0))
        return false;
    if ((members & PrCssTimingMember_Delay) != 0 && !prF64IsFinite(timing.delay))
        return false;
    if ((members & PrCssTimingMember_EndDelay) != 0 && !prF64IsFinite(timing.endDelay))
        return false;
    return true;
}

PrLayoutFill layoutFill(PrCssFillMode fill) {
    switch (fill) {
        case PrCssFillMode_Forwards: return PrLayoutFill_Forwards;
        case PrCssFillMode_Backwards: return PrLayoutFill_Backwards;
        case PrCssFillMode_Both: return PrLayoutFill_Both;
        default: return PrLayoutFill_None;
    }
}

// Applies the members of `timing` that `members` names, whose easing, if named, is already parsed into `easing`.
void applyTiming(PrCssKeyframeEffect* effect, const PrCssEffectTiming& timing, PrCssTimingMembers members,
        const CssValueList* PR_NULLABLE easing) {
    PrLayoutEffectTiming& t = effect->timing;
    if ((members & PrCssTimingMember_Delay) != 0)
        t.delay = timing.delay;
    if ((members & PrCssTimingMember_EndDelay) != 0)
        t.endDelay = timing.endDelay;
    if ((members & PrCssTimingMember_IterationStart) != 0)
        t.iterationStart = timing.iterationStart;
    if ((members & PrCssTimingMember_Iterations) != 0)
        t.iterations = timing.iterations;
    if ((members & PrCssTimingMember_Duration) != 0) {
        effect->duration = timing.duration;
        t.duration = prF64IsNan(timing.duration) ? 0 : timing.duration;
    }
    if ((members & PrCssTimingMember_Fill) != 0) {
        effect->fill = timing.fill;
        t.fill = layoutFill(timing.fill);
    }
    if ((members & PrCssTimingMember_Direction) != 0)
        t.direction = PrLayoutPlaybackDirection(timing.direction);
    if ((members & PrCssTimingMember_Easing) != 0 && easing != nullptr) {
        t.easing = cssEasing(cssValueListRun(easing));
        PrTextBuffer text{};
        cssSerializeValues(&text, cssValueListRun(easing));
        prRawStringReplace(&effect->easing, prTextBufferView(&text));
        prTextBufferReset(&text);
    }
}

// Parses the easing of `timing`, if `members` names it. Returns false if it is not an <easing-function>.
bool parseTimingEasing(const PrCssEffectTiming& timing, PrCssTimingMembers members, CssValueList* out) {
    *out = CssValueList{};
    if ((members & PrCssTimingMember_Easing) == 0)
        return true;
    return cssParseEasing(timing.easing, out);
}

// Makes keyframes from a script's. Writes null for none.
PrStatus makeKeyframes(const PrCssKeyframe* PR_NULLABLE keyframes, uint32_t count, CssKeyframes* PR_NULLABLE* out) {
    *out = nullptr;
    RawArray<CssKeyframeInput> inputs;
    bool valid = true;
    for (uint32_t i = 0; i < count && valid; ++i) {
        const PrCssKeyframe& k = keyframes[i];
        CssKeyframeInput& input = inputs.emplace();
        input = CssKeyframeInput{
            .offset = k.offset,
            .computedOffset = k.computedOffset,
            .range = PrCssKeyword_Normal,
            .rangeOffset = 0,
            .easing = k.easing,
            .composite = k.composite,
            .properties = k.properties,
            .propertyCount = k.propertyCount,
        };
        if (k.range != PrCssKeyword_Normal) {
            valid = cssIsTimelineRangeName(k.range) && prF64IsFinite(k.rangeOffset);
            input.range = k.range;
            input.rangeOffset = k.rangeOffset;
        }
    }
    CssKeyframesError error = valid ? cssKeyframesFromInput(inputs.data, inputs.count, out) : CssKeyframesError_Offset;
    inputs.reset();
    return error == CssKeyframesError_None ? PrStatus_Ok : PrStatus_InvalidData;
}

// The pseudo-elements of an element in the order that composite order sorts them
// (css-animations-2/#animation-composite-order).
int pseudoRank(CssPseudo pseudo) {
    switch (pseudo) {
        case CssPseudo_None: return 0;
        case CssPseudo_Marker: return 1;
        case CssPseudo_Before: return 2;
        case CssPseudo_After: return 3;
        default: return 4;
    }
}

// Returns true if the animation is relevant: its effect is current or in effect, and nothing replaced it
// (web-animations-1/#relevant-animations).
bool relevant(const PrCssAnimation* animation) {
    if (animation->effect == nullptr || animation->replaceState == PrCssReplaceState_Removed)
        return false;
    PrLayoutComputedTiming timing = cssAnimationComputedTiming(animation);
    if (!prF64IsNan(timing.activeTime))
        return true;
    // Scrolling moves a progress-based timeline either way, so an animation on one is current while it plays.
    if (finiteTimeline(animation) && prCssAnimationPlayState(animation) != PrCssPlayState_Idle)
        return true;
    if (timing.phase == PrLayoutEffectPhase_Before || timing.phase == PrLayoutEffectPhase_Active)
        return true;
    return timing.phase != PrLayoutEffectPhase_None && prCssAnimationPlayState(animation) != PrCssPlayState_Finished;
}

struct PlaybackEventData : DomEventExtra {
    double currentTime;
    double timelineTime;
    bool currentPercent;
    bool timelinePercent;
};

// Changes the effect's target, taking it out of the document's index of animated targets and putting it back.
template <typename Change>
void retarget(PrCssKeyframeEffect* effect, Change change) {
    cssAnimationEffectChanged(effect);
    PrCssAnimation* animation = effect->animation;
    effect->animation = nullptr;
    cssAnimationIndexEffect(effect);
    change();
    effect->animation = animation;
    cssAnimationIndexEffect(effect);
    cssAnimationEffectChanged(effect);
}

// Makes an animation another document's: the document that ran it no longer does, and the other runs it from now on, if
// it runs at all.
void moveToDocument(PrCssAnimation* animation, PrDomDocument* document) {
    CssAnimations& from = cssAnimations(animation->document);
    if (animation->listed) {
        from.list.removeFirst(animation);
        animation->listed = false;
        if (from.callback.listed != nullptr)
            from.callback.listed(from.callback.context, animation, false);
        domEventTargetUnhold(animation);
    }
    domNodeRetain(document);
    domNodeRelease(animation->document);
    animation->document = document;
    animation->sequence = cssAnimations(document).sequence++;
    // A pending task waits for a frame of the document that now runs it.
    if (animation->pending != CssPendingTask_None)
        awaitRender(animation);
    cssAnimationRelist(animation);
}

// Adds keyframes, and the properties of the last, to a list.
struct KeyframeReport {
    PrCssKeyframeList* list;

    uint32_t add(PrStringView text) {
        uint32_t at = list->text.size;
        prTextBufferAppend(&list->text, text);
        return at;
    }

    PrCssComputedKeyframe& frame(double offset, double computedOffset, PrStringView easing, PrCssComposite composite) {
        CssListedKeyframe& listed = list->frames.emplace();
        listed = CssListedKeyframe{
            .frame = PrCssComputedKeyframe{
                .offset = offset,
                .computedOffset = computedOffset,
                .unresolved = false,
                .range = PrCssKeyword_Normal,
                .rangeOffset = 0,
                .easing = {},
                .composite = composite,
                .propertyCount = 0,
            },
            .easing = add(easing),
            .easingSize = uint32_t(easing.size),
            .first = list->properties.count,
        };
        return listed.frame;
    }

    void property(PrStringView name, PrStringView value) {
        uint32_t at = add(name);
        list->properties.push(CssListedProperty{at, uint32_t(name.size), add(value), uint32_t(value.size)});
        ++list->frames.last().frame.propertyCount;
    }
};

// Calls `fn` with each declaration of a keyframe of a @keyframes rule that sets a property's value: not an important
// one, which a keyframe ignores, nor its animation-timing-function or animation-composition, nor one that a later block
// of the keyframe overrides. `fn` takes the longhand, or PrCssProperty_Count for a custom property, the block's index,
// and the declaration.
template <typename Fn>
void forEachKeyframeProperty(const CssKeyframeRecord& frame, Fn fn) {
    for (uint32_t b = 0; b < cssKeyframeBlockCount(frame); ++b) {
        const CssDeclarationBlock* block = cssKeyframeBlock(frame, b);
        const CssDeclaration* declarations = cssDeclarations(block);
        for (uint32_t d = 0; d < block->count; ++d) {
            PrCssProperty property = declarations[d].property;
            if (declarations[d].important || declarations[d].descriptor != PrCssDescriptor_None ||
                    property == PrCssProperty_AnimationTimingFunction || property == PrCssProperty_AnimationComposition)
                continue;
            PrStringView name =
                property == PrCssProperty_Count ? cssDeclarationName(block, &declarations[d]) : PrStringView{};
            if (cssKeyframeOverridden(frame, b, property, name))
                continue;
            fn(property, b, &declarations[d]);
        }
    }
}

// Returns the style of the effect's target without its animations, as its presentation last computed it, or null.
const CssComputedStyle* PR_NULLABLE targetBaseStyle(const PrCssKeyframeEffect* effect) {
    PrCssPresentation* presentation = effect->target != nullptr ? cssPresentationOf(effect->document) : nullptr;
    if (presentation == nullptr)
        return nullptr;
    const PrDomNode* node = effect->target;
    if (effect->pseudo != CssPseudo_None)
        node = cssPresentationPseudoNode(presentation, effect->target, effect->pseudo);
    return node != nullptr ? cssPresentationBaseStyle(presentation, node) : nullptr;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Internal

void cssAnimatedTargetForget(CssAnimatedTarget* target) {
    cssComputedStyleRelease(target->cascaded);
    target->cascaded = nullptr;
    cssComputedStyleRelease(target->cascadedFrom);
    target->cascadedFrom = nullptr;
    target->cascadeValues.reset();
    cssValuePoolReset(&target->cascadePool);
}

CssAnimations& cssAnimations(PrDomDocument* document) {
    return cssDocumentRoot(document)->animations;
}

void cssAnimationDriverAdd(PrDomDocument* document, const CssAnimationDriver& driver) {
    cssAnimations(document).drivers.push(driver);
}

void cssAnimationDriverRemove(PrDomDocument* document, void* PR_NULLABLE context) {
    RawArray<CssAnimationDriver>& drivers = cssAnimations(document).drivers;
    for (uint32_t i = 0; i < drivers.count; ++i) {
        if (drivers.data[i].context == context) {
            drivers.erase(i);
            return;
        }
    }
}

void cssAnimationsReset(CssAnimations* animations) {
    PR_ASSERT(animations->list.count == 0);
    if (animations->callback.releaseFn != nullptr)
        animations->callback.releaseFn(animations->callback.context);
    animations->callback = {};
    animations->list.reset();
    PR_ASSERT(animations->declarations.count == 0);
    animations->declarations.reset();
    animations->declarationIndex.reset();
    PR_ASSERT(animations->progress.count == 0);
    animations->progress.reset();
    for (uint32_t i = 0; i < animations->events.count; ++i)
        cssAnimateEventReset(&animations->events.data[i]);
    animations->events.reset();
    animations->drivers.reset();
    PrCssTimeline* owned[] = {animations->timeline, animations->unresolved};
    for (PrCssTimeline* own : owned) {
        if (own != nullptr) {
            own->document = nullptr;
            prCssTimelineRelease(own);
        }
    }
    animations->timeline = nullptr;
    animations->unresolved = nullptr;
    for (uint32_t i = 0; i < animations->targets.count; ++i) {
        animations->targets.data[i].effects.reset();
        cssAnimatedTargetForget(&animations->targets.data[i]);
    }
    animations->targets.reset();
    animations->targetIndex.reset();
    cssValuePoolReset(&animations->scratch);
    animations->overridden.reset();
    animations->overrides.reset();
    animations->custom.reset();
    animations->cascadeValues.reset();
    cssValuePoolReset(&animations->cascadePool);
    cssDeclarationBlockReset(&animations->animationDeclarations);
    cssDeclarationBlockReset(&animations->transitionDeclarations);
    animations->tracks.reset();
    animations->keyframes.reset();
}

PrCssTimeline* cssTimelineMakeProgress(PrDomDocument* document, PrCssTimelineKind kind,
        PrDomElement* PR_NULLABLE element, const CssTimelineSource& source) {
    PrCssTimeline* timeline = allocZeroed<PrCssTimeline>();
    timeline->references = 1;
    domNodeRetain(document);
    timeline->document = document;
    timeline->kind = kind;
    timeline->source = source;
    if (element != nullptr)
        domNodeRetain(element);
    timeline->element = element;
    timeline->stale = true;
    CssAnimations& animations = cssAnimations(document);
    animations.progress.push(timeline);
    return timeline;
}

void cssTimelineSetSource(PrCssTimeline* timeline, PrCssTimelineKind kind, const CssTimelineSource& source) {
    cssValueListReset(&timeline->source.inset);
    timeline->kind = kind;
    timeline->source = source;
    timeline->stale = true;
}

bool cssTimelineIsProgress(const PrCssTimeline* PR_NULLABLE timeline) {
    return timeline != nullptr && timeline->kind != PrCssTimelineKind_Document;
}

PrCssTimeline* cssUnresolvedTimeline(PrDomDocument* document) {
    // A scroll progress timeline of no element, which no layout samples, and so is never active.
    CssAnimations& animations = cssAnimations(document);
    if (animations.unresolved == nullptr) {
        PrCssTimeline* timeline = allocZeroed<PrCssTimeline>();
        timeline->references = 1;
        timeline->document = document;
        timeline->own = true;
        timeline->kind = PrCssTimelineKind_Scroll;
        timeline->source.scroller = CssTimelineScroller_Self;
        animations.unresolved = timeline;
    }
    return animations.unresolved;
}

void cssTimelineCoverRange(PrCssTimelineKind kind, const CssTimelineGeometry& geometry, double* start, double* end) {
    rangeBounds(kind, geometry, PrCssKeyword_Cover, start, end);
}

void cssTimelineSample(PrCssTimeline* timeline, PrDomElement* PR_NULLABLE scroller,
        const CssTimelineGeometry* PR_NULLABLE geometry) {
    // A timeline whose 0% and 100% coincide is inactive (scroll-animations-1/#scroll-timeline-progress).
    bool active = geometry != nullptr;
    if (active) {
        double start = 0;
        double end = 0;
        rangeBounds(timeline->kind, *geometry, PrCssKeyword_Cover, &start, &end);
        active = end > start;
    }
    CssTimelineGeometry g = active ? *geometry : CssTimelineGeometry{};
    const CssTimelineGeometry& was = timeline->geometry;
    bool same = g.position == was.position && g.range == was.range && g.subjectStart == was.subjectStart &&
        g.subjectEnd == was.subjectEnd && g.visibleStart == was.visibleStart && g.visibleEnd == was.visibleEnd;
    if (active != timeline->active || !same || !timeline->sampled)
        timeline->moved = true;
    if (active != timeline->active || g.range != was.range || g.subjectStart != was.subjectStart ||
            g.subjectEnd != was.subjectEnd || g.visibleStart != was.visibleStart || g.visibleEnd != was.visibleEnd)
        ++timeline->ranges;
    timeline->active = active;
    timeline->sampled = true;
    timeline->geometry = g;
    if (scroller != timeline->scroller) {
        if (scroller != nullptr)
            domNodeRetain(scroller);
        domNodeRelease(timeline->scroller);
        timeline->scroller = scroller;
    }
}

double cssTimelineOffsetTime(const PrCssTimeline* timeline, CssValueRun offset, bool end) {
    // The range name, if any, and the <length-percentage> into it, which is 0% at the start and 100% at the end if
    // omitted.
    PrCssKeyword range = PrCssKeyword_Normal;
    uint32_t length = offset.count;
    for (uint32_t i = 0; i < offset.count; i += offset.values[i].next) {
        if (offset.values[i].kind == PrCssValueKind_Keyword)
            range = cssValueKeyword(&offset.values[i]);
        else
            length = i;
    }
    if (range == PrCssKeyword_Normal && length == offset.count)
        return end ? 100 : 0;
    double from = 0;
    double to = 0;
    rangeBounds(timeline->kind, timeline->geometry, range == PrCssKeyword_Normal ? PrCssKeyword_Cover : range, &from, &to);
    double distance = end ? to - from : 0;
    if (length != offset.count && !cssResolveLength(offset, length, to - from, &distance))
        distance = end ? to - from : 0;
    return timeAt(timeline, from + distance);
}

double cssAnimationDocumentTime(const PrCssAnimation* animation, double time) {
    if (prF64IsNan(time) || animation->timeline == nullptr || finiteTimeline(animation))
        return kPrF64Nan;
    return time + animation->timeline->originTime;
}

PrLayoutEffectTiming cssEffectUsedTiming(const PrCssKeyframeEffect* effect) {
    PrLayoutEffectTiming t = effect->timing;
    const PrCssAnimation* animation = effect->animation;
    if (animation == nullptr || !finiteTimeline(animation))
        return t;
    double start = 0;
    double end = 0;
    attachmentRange(animation, &start, &end);
    double length = prF64Max(end - start, 0);
    // An effect without an end time to scale by, whose duration is auto or which repeats or lasts forever, fills the
    // range, as many times as it repeats. Its delays are times, which do not convert to proportions without one.
    double total = prLayoutEffectTimingCompute(&effect->timing, kPrF64Nan, 1, false).endTime;
    if (prF64IsNan(effect->duration) || !prF64IsFinite(total)) {
        t.delay = 0;
        t.endDelay = 0;
        t.duration = t.iterations > 0 && prF64IsFinite(t.iterations) ? length / t.iterations : 0;
        return t;
    }
    double scale = total > 0 ? length / total : 0;
    t.delay *= scale;
    t.endDelay *= scale;
    t.duration *= scale;
    return t;
}

bool cssAnimationAtTimelineBoundary(const PrCssAnimation* animation) {
    // The boundary is where the timeline can move no further, which for a view timeline is the scroll container's limit
    // rather than its cover range's ends, as WPT's view timeline tests expect.
    if (!finiteTimeline(animation) || !timelineActive(animation))
        return false;
    const CssTimelineGeometry& g = animation->timeline->geometry;
    return (g.position <= 0 || g.position >= g.range) && unheldTime(animation) == cssAnimationCurrentTime(animation);
}

void cssAnimationSetTimeline(PrCssAnimation* animation, PrCssTimeline* PR_NULLABLE timeline) {
    // web-animations-2/#setting-the-timeline
    if (animation->timeline == timeline)
        return;
    PrCssPlayState previousState = prCssAnimationPlayState(animation);
    double previousTime = cssAnimationCurrentTime(animation);
    double previousEnd = effectEnd(animation);
    double previousProgress = prF64IsNan(previousTime) ? kPrF64Nan : previousEnd == 0 ? 0 : previousTime / previousEnd;
    bool fromFinite = finiteTimeline(animation);
    if (timeline != nullptr)
        prCssTimelineRetain(timeline);
    prCssTimelineRelease(animation->timeline);
    animation->timeline = timeline;
    // An animation is its timeline's document's (web-animations-1/#animation-document-for-timing), which runs it as
    // that document's time moves.
    PrDomDocument* document = timeline != nullptr ? prCssTimelineDocument(timeline) : nullptr;
    if (document != nullptr && document != animation->document)
        moveToDocument(animation, document);
    if (finiteTimeline(animation)) {
        applyPendingRate(animation);
        animation->autoAlign = true;
        animation->playback.startTime = kPrF64Nan;
        animation->playback.holdTime = kPrF64Nan;
        if (previousState == PrCssPlayState_Finished || previousState == PrCssPlayState_Running)
            schedulePlay(animation);
        if (previousState == PrCssPlayState_Paused && !prF64IsNan(previousProgress))
            animation->playback.holdTime = previousProgress * effectEnd(animation);
    } else if (fromFinite && !prF64IsNan(previousProgress)) {
        animation->autoAlign = false;
        cssAnimationSilentlySetCurrentTime(animation, previousProgress * effectEnd(animation));
    }
    if (!prF64IsNan(animation->playback.startTime))
        animation->playback.holdTime = kPrF64Nan;
    cssAnimationUpdateFinishedState(animation, false, false);
    if (animation->effect != nullptr)
        cssAnimationEffectChanged(animation->effect);
}

double cssEffectEndTime(const PrCssKeyframeEffect* effect) {
    PrLayoutEffectTiming timing = cssEffectUsedTiming(effect);
    return prLayoutEffectTimingCompute(&timing, kPrF64Nan, 1, false).endTime;
}

double cssKeyframeComputedOffset(const PrCssKeyframeEffect* effect, const CssKeyframeRecord& frame,
        bool* PR_NULLABLE unresolved) {
    if (unresolved != nullptr)
        *unresolved = false;
    if (frame.range == PrCssKeyword_Normal)
        return frame.computedOffset;
    const PrCssAnimation* animation = effect->animation;
    if (animation == nullptr || !finiteTimeline(animation) || !timelineActive(animation)) {
        if (unresolved != nullptr)
            *unresolved = true;
        return kPrF64Nan;
    }
    // The point on the timeline, and the attachment range, as times of the timeline.
    const PrCssTimeline* timeline = animation->timeline;
    double from = 0;
    double to = 0;
    rangeBounds(timeline->kind, timeline->geometry, frame.range, &from, &to);
    double at = timeAt(timeline, from + (to - from) * frame.rangeOffset / 100);
    double start = 0;
    double end = 0;
    attachmentRange(animation, &start, &end);
    return end > start ? (at - start) / (end - start) : kPrF64Nan;
}

CssKeyframePlacement cssKeyframePlacement(const PrCssKeyframeEffect* effect) {
    const PrCssAnimation* animation = effect->animation;
    CssKeyframePlacement placement{.timeline = nullptr, .ranges = 0, .start = 0, .end = 0};
    if (animation == nullptr || !finiteTimeline(animation))
        return placement;
    placement.timeline = animation->timeline;
    placement.ranges = animation->timeline->ranges;
    attachmentRange(animation, &placement.start, &placement.end);
    return placement;
}

void cssKeyframesPlace(PrCssKeyframeEffect* effect) {
    if (!effect->computed || effect->keyframes == nullptr || !cssKeyframesHaveRanges(effect->keyframes))
        return;
    CssKeyframePlacement now = cssKeyframePlacement(effect);
    const CssKeyframePlacement& was = effect->placement;
    if (now.timeline != was.timeline || now.ranges != was.ranges || now.start != was.start || now.end != was.end)
        cssAnimationEffectChanged(effect);
}

double cssAnimationCurrentTime(const PrCssAnimation* animation) {
    return prLayoutPlaybackCurrentTime(&animation->playback, timelineTime(animation));
}

PrLayoutComputedTiming cssAnimationComputedTiming(const PrCssAnimation* animation) {
    PR_ASSERT(animation->effect != nullptr);
    PrLayoutEffectTiming timing = cssEffectUsedTiming(animation->effect);
    return prLayoutEffectTimingCompute(&timing, cssAnimationCurrentTime(animation), animation->playback.rate,
        cssAnimationAtTimelineBoundary(animation));
}

void cssAnimationEffectChanged(PrCssKeyframeEffect* effect) {
    effect->computed = cssEffectHasEndpoints(effect);
    if (effect->target == nullptr)
        return;
    CssRoot* root = cssDocumentRoot(effect->document);
    if (root->presentationHooks != nullptr)
        root->presentationHooks->effectChanged(root->presentation, effect->target);
}

bool cssEffectHasEndpoints(const PrCssKeyframeEffect* effect) {
    return effect->animation != nullptr && effect->animation->kind == PrCssAnimationKind_Transition &&
        effect->keyframes == nullptr;
}

void cssAnimationIndexEffect(PrCssKeyframeEffect* effect) {
    bool indexed = effect->animation != nullptr && effect->target != nullptr;
    if (indexed == effect->indexed)
        return;
    CssAnimations& animations = cssAnimations(effect->document);
    uint32_t hash = targetHash(effect->target, effect->pseudo);
    uint32_t at = cssAnimatedTarget(animations, effect->target, effect->pseudo);
    if (indexed) {
        if (at == kHashMissing) {
            at = animations.targets.count;
            animations.targets.push(CssAnimatedTarget{.element = effect->target, .pseudo = effect->pseudo});
            animations.targetIndex.insert(hash, at);
        }
        animations.targets.data[at].effects.push(effect);
    } else {
        PR_ASSERT(at != kHashMissing);
        RawArray<PrCssKeyframeEffect*>& effects = animations.targets.data[at].effects;
        effects.removeFirst(effect);
        if (effects.count == 0) {
            effects.reset();
            cssAnimatedTargetForget(&animations.targets.data[at]);
            // The last target moves into the place of the one that goes.
            uint32_t last = animations.targets.count - 1;
            animations.targetIndex.erase(hash, at);
            if (at != last) {
                const CssAnimatedTarget& moved = animations.targets.data[last];
                animations.targetIndex.relocate(targetHash(moved.element, moved.pseudo), last, at);
                animations.targets.data[at] = moved;
            }
            animations.targets.pop();
        }
    }
    effect->indexed = indexed;
}

uint32_t cssAnimatedTarget(const CssAnimations& animations, const PrDomElement* element, CssPseudo pseudo) {
    return animations.targetIndex.find(targetHash(element, pseudo), [&](uint32_t at) {
        const CssAnimatedTarget& target = animations.targets.data[at];
        return target.element == element && target.pseudo == pseudo;
    });
}

void cssAnimationRelist(PrCssAnimation* animation) {
    if (runs(animation))
        list(animation);
}

void cssAnimationUnlistIdle(CssAnimations& animations) {
    for (uint32_t i = 0; i < animations.list.count;) {
        PrCssAnimation* a = animations.list.data[i];
        if (runs(a)) {
            ++i;
            continue;
        }
        animations.list.erase(i);
        a->listed = false;
        if (animations.callback.listed != nullptr)
            animations.callback.listed(animations.callback.context, a, false);
        domEventTargetUnhold(a);
    }
}

PrCssAnimation* cssAnimationMake(PrDomDocument* document, PrCssAnimationKind kind) {
    PrCssAnimation* animation = allocZeroed<PrCssAnimation>();
    animation->type = DomTargetType_Animation;
    animation->references = 1;
    animation->destroy = [](DomCountedTarget* target) {
        PrCssAnimation* animation = static_cast<PrCssAnimation*>(target);
        PR_ASSERT(!animation->listed);
        if (animation->effect != nullptr) {
            animation->effect->animation = nullptr;
            cssAnimationIndexEffect(animation->effect);
        }
        prCssKeyframeEffectRelease(animation->effect);
        prCssTimelineRelease(animation->timeline);
        prRawStringReset(&animation->id);
        prRawStringReset(&animation->name);
        cssValueListReset(&animation->transitionTo);
        cssValueListReset(&animation->reversingStart);
        cssValueListReset(&animation->rangeStart);
        cssValueListReset(&animation->rangeEnd);
        prRawStringReset(&animation->timelineName);
        prRawStringReset(&animation->customTo);
        prRawStringReset(&animation->customReversingStart);
        domListenersDestroy(animation->listeners);
        PrDomDocument* document = animation->document;
        prMemoryFree(animation);
        domNodeRelease(document);
    };
    domNodeRetain(document);
    animation->document = document;
    animation->kind = kind;
    CssAnimations& animations = cssAnimations(document);
    animation->sequence = animations.sequence++;
    animation->id = prRawStringEmpty();
    animation->playback = prLayoutPlaybackDefault();
    animation->previousCurrentTime = kPrF64Nan;
    animation->ready = PrCssPromiseState_Fulfilled;
    animation->finished = PrCssPromiseState_Pending;
    animation->replaceState = PrCssReplaceState_Active;
    animation->reversingFactor = 1;
    animation->eventIteration = kPrF64Nan;
    return animation;
}

// web-animations-1/#animation-reset-an-animations-pending-tasks
void cssAnimationResetPendingTasks(PrCssAnimation* animation) {
    if (animation->pending == CssPendingTask_None)
        return;
    animation->pending = CssPendingTask_None;
    applyPendingRate(animation);
    settle(animation, PrCssAnimationPromise_Ready, PrCssPromiseState_Rejected);
    renew(animation, PrCssAnimationPromise_Ready);
    animation->ready = PrCssPromiseState_Fulfilled;
}

// web-animations-1/#update-an-animations-finished-state
void cssAnimationUpdateFinishedState(PrCssAnimation* animation, bool didSeek, bool sync) {
    double unconstrained = didSeek ? cssAnimationCurrentTime(animation) : unheldTime(animation);
    double rate = animation->playback.rate;
    if (!prF64IsNan(unconstrained) && !prF64IsNan(animation->playback.startTime) &&
            animation->pending == CssPendingTask_None) {
        double end = effectEnd(animation);
        double previous = animation->previousCurrentTime;
        if (rate > 0 && unconstrained >= end) {
            animation->playback.holdTime = didSeek ? unconstrained : prF64IsNan(previous) ? end : prF64Max(previous, end);
        } else if (rate < 0 && unconstrained <= 0) {
            animation->playback.holdTime = didSeek ? unconstrained : prF64IsNan(previous) ? 0 : prF64Min(previous, 0);
        } else if (rate != 0 && timelineActive(animation)) {
            if (didSeek && !prF64IsNan(animation->playback.holdTime))
                animation->playback.startTime = timelineTime(animation) - animation->playback.holdTime / rate;
            animation->playback.holdTime = kPrF64Nan;
        }
    }
    animation->previousCurrentTime = cssAnimationCurrentTime(animation);
    bool finished = prCssAnimationPlayState(animation) == PrCssPlayState_Finished;
    if (finished && animation->finished == PrCssPromiseState_Pending) {
        if (sync) {
            setFinishScheduled(animation, false);
            cssAnimationFinishNotification(animation);
        } else if (!animation->finishScheduled) {
            setFinishScheduled(animation, true);
            const PrCssAnimationCallback& callback = cssAnimations(animation->document).callback;
            if (callback.scheduleFinish != nullptr) {
                callback.scheduleFinish(callback.context, animation);
            } else {
                setFinishScheduled(animation, false);
                cssAnimationFinishNotification(animation);
            }
        }
    } else if (!finished && animation->finished == PrCssPromiseState_Fulfilled) {
        renew(animation, PrCssAnimationPromise_Finished);
    }
    if (!finished)
        setFinishScheduled(animation, false);
    cssAnimationRelist(animation);
}

// web-animations-1/#finish-notification-steps
void cssAnimationFinishNotification(PrCssAnimation* animation) {
    if (prCssAnimationPlayState(animation) != PrCssPlayState_Finished)
        return;
    settle(animation, PrCssAnimationPromise_Finished, PrCssPromiseState_Fulfilled);
    // The event's scheduled time is when the effect reached the end that it plays toward.
    double scheduled = kPrF64Nan;
    if (!prF64IsNan(animation->playback.startTime) && animation->playback.rate != 0) {
        double end = animation->playback.rate > 0 ? effectEnd(animation) : 0;
        scheduled = cssAnimationDocumentTime(animation,
            prF64Min(animation->playback.startTime + end / animation->playback.rate, timelineTime(animation)));
    }
    cssAnimationQueuePlaybackEvent(animation, "finish", cssAnimationCurrentTime(animation), scheduled);
}

// web-animations-1/#playing-an-animation-section, as web-animations-2/#playing-an-animation-section amends it for a
// progress-based timeline, on which the animation aligns its start time to its attachment range instead of seeking.
PrStatus cssAnimationPlay(PrCssAnimation* animation, bool autoRewind) {
    bool abortedPause = animation->pending == CssPendingTask_Pause;
    bool pendingReady = false;
    double seek = kPrF64Nan;
    double rate = effectiveRate(animation);
    double current = cssAnimationCurrentTime(animation);
    double end = effectEnd(animation);
    bool finite = finiteTimeline(animation);
    if (autoRewind && !finite) {
        if (rate >= 0 && (prF64IsNan(current) || current < 0 || current >= end)) {
            seek = 0;
        } else if (rate < 0 && (prF64IsNan(current) || current <= 0 || current > end)) {
            if (!prF64IsFinite(end))
                return PrStatus_InvalidState;
            seek = end;
        }
    }
    if (prF64IsNan(seek) && prF64IsNan(animation->playback.startTime) && prF64IsNan(current))
        seek = 0;
    if (!prF64IsNan(seek))
        animation->playback.holdTime = seek;
    if (finite && (autoRewind || prF64IsNan(current))) {
        animation->autoAlign = true;
        animation->playback.holdTime = current;
    }
    if (!prF64IsNan(animation->playback.holdTime))
        animation->playback.startTime = kPrF64Nan;
    if (animation->pending != CssPendingTask_None) {
        animation->pending = CssPendingTask_None;
        pendingReady = true;
    }
    if (prF64IsNan(animation->playback.holdTime) && prF64IsNan(seek) && !abortedPause && !animation->hasPendingRate &&
            !animation->autoAlign)
        return PrStatus_Ok;
    if (!pendingReady)
        renew(animation, PrCssAnimationPromise_Ready);
    animation->pending = CssPendingTask_Play;
    awaitRender(animation);
    cssAnimationUpdateFinishedState(animation, false, false);
    return PrStatus_Ok;
}

// web-animations-1/#pausing-an-animation-section, as web-animations-2/#pausing-an-animation-section amends it for a
// progress-based timeline, on which an animation without a current time pauses where its start time aligns.
PrStatus cssAnimationPause(PrCssAnimation* animation) {
    if (animation->pending == CssPendingTask_Pause || prCssAnimationPlayState(animation) == PrCssPlayState_Paused)
        return PrStatus_Ok;
    double seek = kPrF64Nan;
    if (prF64IsNan(cssAnimationCurrentTime(animation)) && finiteTimeline(animation)) {
        animation->autoAlign = true;
    } else if (prF64IsNan(cssAnimationCurrentTime(animation))) {
        if (animation->playback.rate >= 0) {
            seek = 0;
        } else {
            double end = effectEnd(animation);
            if (!prF64IsFinite(end))
                return PrStatus_InvalidState;
            seek = end;
        }
    }
    if (!prF64IsNan(seek))
        animation->playback.holdTime = seek;
    bool pendingReady = false;
    if (animation->pending == CssPendingTask_Play) {
        animation->pending = CssPendingTask_None;
        pendingReady = true;
    }
    if (!pendingReady)
        renew(animation, PrCssAnimationPromise_Ready);
    animation->pending = CssPendingTask_Pause;
    awaitRender(animation);
    cssAnimationUpdateFinishedState(animation, false, false);
    return PrStatus_Ok;
}

// web-animations-1/#canceling-an-animation-section. A CSS animation or transition that is canceled also queues its
// cancel event, which `cancelEvent` does.
void cssAnimationCancel(PrCssAnimation* animation) {
    if (prCssAnimationPlayState(animation) != PrCssPlayState_Idle) {
        cssAnimateQueueCancelEvent(animation);
        cssAnimationResetPendingTasks(animation);
        settle(animation, PrCssAnimationPromise_Finished, PrCssPromiseState_Rejected);
        renew(animation, PrCssAnimationPromise_Finished);
        double scheduled = cssAnimationDocumentTime(animation, timelineTime(animation));
        cssAnimationQueuePlaybackEvent(animation, "cancel", kPrF64Nan, scheduled);
    }
    animation->playback.holdTime = kPrF64Nan;
    animation->playback.startTime = kPrF64Nan;
    setFinishScheduled(animation, false);
}

// web-animations-1/#animation-silently-set-the-current-time
PrStatus cssAnimationSilentlySetCurrentTime(PrCssAnimation* animation, double time) {
    if (prF64IsNan(time))
        return prF64IsNan(cssAnimationCurrentTime(animation)) ? PrStatus_Ok : PrStatus_InvalidData;
    animation->autoAlign = false;
    if (!prF64IsNan(animation->playback.holdTime) || prF64IsNan(animation->playback.startTime) ||
            !timelineActive(animation) || animation->playback.rate == 0)
        animation->playback.holdTime = time;
    else
        animation->playback.startTime = timelineTime(animation) - time / animation->playback.rate;
    if (!timelineActive(animation))
        animation->playback.startTime = kPrF64Nan;
    animation->previousCurrentTime = kPrF64Nan;
    return PrStatus_Ok;
}

void cssAnimationAutoAlign(PrCssAnimation* animation) {
    if (!alignsStart(animation))
        return;
    PendingPlayback p = pendingPlaybackOf(animation);
    alignStart(animation, p);
    storePendingPlayback(animation, p);
}

void cssAnimationRunPendingTask(PrCssAnimation* animation, double readyTime) {
    if (animation->pending == CssPendingTask_None)
        return;
    PendingPlayback p = pendingPlaybackOf(animation);
    runTask(animation->pending, p, readyTime);
    storePendingPlayback(animation, p);
    animation->pending = CssPendingTask_None;
    settle(animation, PrCssAnimationPromise_Ready, PrCssPromiseState_Fulfilled);
    cssAnimationUpdateFinishedState(animation, false, false);
}

double cssAnimationReadyTime(const PrCssAnimation* animation, double time) {
    // A progress-based timeline is ready at its own time, which does not run with the document's.
    if (finiteTimeline(animation))
        return timelineTime(animation);
    double origin = animation->timeline != nullptr ? animation->timeline->originTime : 0;
    return time - origin;
}

void cssAnimationQueuePlaybackEvent(PrCssAnimation* animation, PrStringView type, double currentTime, double scheduled) {
    CssAnimations& animations = cssAnimations(animation->document);
    if (!animations.recordsEvents)
        return;
    // A queued playback event holds its target, and keeps a second reference to the animation as its sort key.
    domEventTargetHold(animation);
    prCssAnimationRetain(animation);
    animations.events.push(CssAnimateEvent{
        .target = animation,
        .animation = animation,
        .type = type,
        .kind = PrDomEventKind_AnimationPlayback,
        .pseudo = CssPseudo_None,
        .name = prRawStringNull(),
        .elapsedTime = 0,
        .currentTime = currentTime,
        .timelineTime = timelineTime(animation),
        .percent = finiteTimeline(animation),
        .scheduled = scheduled,
    });
}

bool cssAnimationBefore(const PrCssAnimation* animation, const PrCssAnimation* other) {
    int x = compositeClass(animation);
    int y = compositeClass(other);
    if (x != y)
        return x < y;
    if (x != 2 && animation->effect != nullptr && other->effect != nullptr &&
            animation->effect->target != other->effect->target &&
            animation->effect->target != nullptr && other->effect->target != nullptr) {
        // Animations of owning elements sort in tree order of those elements.
        PrDomNodePosition position = prDomNodeCompareDocumentPosition(animation->effect->target, other->effect->target);
        return (position & PrDomNodePosition_Following) != 0;
    }
    if (x == 1 && animation->nameIndex != other->nameIndex)
        return animation->nameIndex < other->nameIndex;
    return animation->sequence < other->sequence;
}

} // namespace pr_impl

using namespace pr_impl;

// ---------------------------------------------------------------------------------------------------------------------
// Timelines

PrCssTimeline* prCssDocumentTimeline(PrDomDocument* document) {
    CssAnimations& animations = cssAnimations(document);
    if (animations.timeline == nullptr) {
        PrCssTimeline* timeline = allocZeroed<PrCssTimeline>();
        timeline->references = 1;
        timeline->document = document;
        timeline->own = true;
        animations.timeline = timeline;
    }
    return animations.timeline;
}

PrCssTimeline* prCssTimelineCreate(PrDomDocument* document, double originTime) {
    PrCssTimeline* timeline = allocZeroed<PrCssTimeline>();
    timeline->references = 1;
    domNodeRetain(document);
    timeline->document = document;
    timeline->originTime = originTime;
    return timeline;
}

void prCssTimelineRetain(PrCssTimeline* timeline) {
    ++timeline->references;
}

void prCssTimelineRelease(PrCssTimeline* PR_NULLABLE timeline) {
    if (timeline == nullptr || --timeline->references != 0)
        return;
    PrDomDocument* document = timeline->own ? nullptr : timeline->document;
    if (timeline->kind != PrCssTimelineKind_Document && document != nullptr) {
        RawArray<PrCssTimeline* PR_NONNULL>& progress = cssAnimations(document).progress;
        for (uint32_t i = 0; i < progress.count; ++i) {
            if (progress.data[i] == timeline) {
                progress.erase(i);
                break;
            }
        }
    }
    domNodeRelease(timeline->element);
    domNodeRelease(timeline->scroller);
    cssValueListReset(&timeline->source.inset);
    prMemoryFree(timeline);
    domNodeRelease(document);
}

PrDomDocument* PR_NULLABLE prCssTimelineDocument(const PrCssTimeline* timeline) {
    return timeline->document;
}

double prCssTimelineCurrentTime(const PrCssTimeline* timeline) {
    if (timeline->document == nullptr)
        return kPrF64Nan;
    if (timeline->kind != PrCssTimelineKind_Document)
        return timeline->active ? timeAt(timeline, timeline->geometry.position) : kPrF64Nan;
    const CssAnimations& animations = cssAnimations(timeline->document);
    if (!animations.active)
        return kPrF64Nan;
    return animations.time - timeline->originTime;
}

PrCssTimelineKind prCssTimelineKind(const PrCssTimeline* timeline) {
    return timeline->kind;
}

PrCssTimeline* prCssTimelineCreateScroll(PrDomDocument* document, PrDomElement* PR_NULLABLE source, PrCssScrollAxis axis) {
    CssTimelineSource from{.scroller = CssTimelineScroller_Self, .axis = axis, .pseudo = CssPseudo_None};
    return sampledNow(document, cssTimelineMakeProgress(document, PrCssTimelineKind_Scroll, source, from));
}

PrStatus prCssTimelineCreateView(PrDomDocument* document, PrDomElement* PR_NULLABLE subject, PrCssScrollAxis axis,
        PrStringView inset, PrCssTimeline* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    CssTimelineSource from{.scroller = CssTimelineScroller_Nearest, .axis = axis, .pseudo = CssPseudo_None};
    if (prStringTrim(inset).size != 0 && !parseItem(PrCssProperty_ViewTimelineInset, inset, &from.inset))
        return PrStatus_InvalidData;
    *out = sampledNow(document, cssTimelineMakeProgress(document, PrCssTimelineKind_View, subject, from));
    return PrStatus_Ok;
}

PrCssScrollAxis prCssTimelineAxis(const PrCssTimeline* timeline) {
    if (timeline->kind == PrCssTimelineKind_Document)
        return PrCssScrollAxis_Block;
    return timeline->source.axis;
}

PrDomElement* PR_NULLABLE prCssTimelineSource(PrCssTimeline* timeline) {
    // A ScrollTimeline's source is the element that it was made with, whatever scroll it follows.
    if (timeline->kind == PrCssTimelineKind_Document)
        return nullptr;
    if (timeline->kind == PrCssTimelineKind_Scroll && timeline->source.scroller == CssTimelineScroller_Self &&
            timeline->source.pseudo == CssPseudo_None)
        return timeline->element;
    // The source is not part of the time that the timeline last sampled, and follows the boxes as they are.
    PrCssPresentation* presentation = timeline->document != nullptr ? cssPresentationOf(timeline->document) : nullptr;
    if (presentation == nullptr)
        return timeline->scroller;
    cssPresentationFlush(presentation);
    CssTimelineGeometry geometry{};
    PrDomElement* scroller = nullptr;
    return cssPresentationMeasureTimeline(presentation, timeline, &geometry, &scroller) ? scroller : nullptr;
}

PrDomElement* PR_NULLABLE prCssTimelineSubject(const PrCssTimeline* timeline) {
    return timeline->kind == PrCssTimelineKind_View ? timeline->element : nullptr;
}

bool prCssTimelineViewOffsets(const PrCssTimeline* timeline, double* start, double* end) {
    if (timeline->kind != PrCssTimelineKind_View || !timeline->active) {
        *start = kPrF64Nan;
        *end = kPrF64Nan;
        return false;
    }
    rangeBounds(timeline->kind, timeline->geometry, PrCssKeyword_Cover, start, end);
    return true;
}

PrCssEffectTiming prCssEffectTimingDefault(void) {
    return PrCssEffectTiming{
        .delay = 0,
        .endDelay = 0,
        .iterationStart = 0,
        .iterations = 1,
        .duration = kPrF64Nan,
        .easing = "linear",
        .fill = PrCssFillMode_Auto,
        .direction = PrCssPlaybackDirection_Normal,
    };
}

bool prCssTimelineOffsetParse(PrStringView text, PrCssKeyword* range, double* percent) {
    return cssParseTimelineOffset(text, range, percent);
}

PrStatus prCssKeyframeEffectCreate(PrDomDocument* document, PrDomElement* PR_NULLABLE target, PrStringView pseudo,
        const PrCssKeyframe* PR_NULLABLE keyframes, uint32_t count, const PrCssEffectTiming* timing,
        PrCssKeyframeEffect* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    // web-animations-1/#dom-keyframeeffect-keyframeeffect: the timing is checked before the keyframes.
    CssValueList easing{};
    if (!timingValid(*timing, PrCssTimingMember_All) || !parseTimingEasing(*timing, PrCssTimingMember_All, &easing))
        return PrStatus_InvalidData;
    CssPseudo parsed = CssPseudo_None;
    PrRawString pseudoText = prRawStringNull();
    if (pseudo.data != nullptr && !parsePseudo(pseudo, &parsed, &pseudoText)) {
        cssValueListReset(&easing);
        return PrStatus_Syntax;
    }
    CssKeyframes* frames = nullptr;
    PrStatus status = makeKeyframes(keyframes, count, &frames);
    if (status != PrStatus_Ok) {
        cssValueListReset(&easing);
        prRawStringReset(&pseudoText);
        return status;
    }
    PrCssKeyframeEffect* effect = allocZeroed<PrCssKeyframeEffect>();
    effect->references = 1;
    domNodeRetain(document);
    effect->document = document;
    if (target != nullptr)
        domNodeRetain(target);
    effect->target = target;
    effect->pseudoText = pseudoText;
    effect->pseudo = parsed;
    effect->timing = prLayoutEffectTimingDefault();
    effect->duration = kPrF64Nan;
    effect->fill = PrCssFillMode_Auto;
    effect->easing = prRawStringCopy("linear");
    applyTiming(effect, *timing, PrCssTimingMember_All, &easing);
    cssValueListReset(&easing);
    effect->keyframes = frames;
    *out = effect;
    return PrStatus_Ok;
}

PrCssKeyframeEffect* prCssKeyframeEffectClone(const PrCssKeyframeEffect* source) {
    PrCssKeyframeEffect* effect = allocZeroed<PrCssKeyframeEffect>();
    effect->references = 1;
    domNodeRetain(source->document);
    effect->document = source->document;
    if (source->target != nullptr)
        domNodeRetain(source->target);
    effect->target = source->target;
    effect->pseudoText = prRawStringClone(&source->pseudoText);
    effect->pseudo = source->pseudo;
    effect->timing = source->timing;
    effect->duration = source->duration;
    effect->fill = source->fill;
    effect->easing = prRawStringClone(&source->easing);
    effect->composite = source->composite;
    effect->iterationComposite = source->iterationComposite;
    if (source->keyframes != nullptr)
        cssKeyframesRetain(source->keyframes);
    effect->keyframes = source->keyframes;
    effect->defaultEasing = cssValueListCopy(cssValueListRun(&source->defaultEasing));
    return effect;
}

void prCssKeyframeEffectRetain(PrCssKeyframeEffect* effect) {
    ++effect->references;
}

void prCssKeyframeEffectRelease(PrCssKeyframeEffect* PR_NULLABLE effect) {
    if (effect == nullptr || --effect->references != 0)
        return;
    PR_ASSERT(effect->animation == nullptr && !effect->indexed);
    PrDomDocument* document = effect->document;
    domNodeRelease(effect->target);
    prRawStringReset(&effect->pseudoText);
    prRawStringReset(&effect->easing);
    cssKeyframesRelease(effect->keyframes);
    cssValueListReset(&effect->defaultEasing);
    cssValuePoolReset(&effect->values);
    effect->frames.reset();
    effect->customFrames.reset();
    effect->customProperties.reset();
    prTextBufferReset(&effect->customText);
    cssCustomPropertiesRelease(effect->custom);
    cssComputedStyleRelease(effect->font);
    prMemoryFree(effect);
    domNodeRelease(document);
}

PrCssAnimation* PR_NULLABLE prCssKeyframeEffectAnimation(const PrCssKeyframeEffect* effect) {
    return effect->animation;
}

PrDomElement* PR_NULLABLE prCssKeyframeEffectTarget(const PrCssKeyframeEffect* effect) {
    return effect->target;
}

PrStringView prCssKeyframeEffectPseudoElement(const PrCssKeyframeEffect* effect) {
    return prRawStringView(&effect->pseudoText);
}

void prCssKeyframeEffectSetTarget(PrCssKeyframeEffect* effect, PrDomElement* PR_NULLABLE target) {
    if (effect->target == target)
        return;
    retarget(effect, [&] {
        if (target != nullptr)
            domNodeRetain(target);
        domNodeRelease(effect->target);
        effect->target = target;
    });
}

PrStatus prCssKeyframeEffectSetPseudoElement(PrCssKeyframeEffect* effect, PrStringView pseudo) {
    CssPseudo parsed = CssPseudo_None;
    PrRawString text = prRawStringNull();
    if (pseudo.data != nullptr && !parsePseudo(pseudo, &parsed, &text))
        return PrStatus_Syntax;
    retarget(effect, [&] {
        prRawStringReset(&effect->pseudoText);
        effect->pseudoText = text;
        effect->pseudo = parsed;
    });
    return PrStatus_Ok;
}

PrCssComposite prCssKeyframeEffectComposite(const PrCssKeyframeEffect* effect) {
    return PrCssComposite(effect->composite);
}

void prCssKeyframeEffectSetComposite(PrCssKeyframeEffect* effect, PrCssComposite composite) {
    effect->composite = composite == PrCssComposite_Auto ? PrCssComposite_Replace : PrCssComposite(composite);
    cssAnimationEffectChanged(effect);
}

PrCssComposite prCssKeyframeEffectIterationComposite(const PrCssKeyframeEffect* effect) {
    return PrCssComposite(effect->iterationComposite);
}

void prCssKeyframeEffectSetIterationComposite(PrCssKeyframeEffect* effect, PrCssComposite composite) {
    // Only replace and accumulate apply between iterations (web-animations-2/#effect-accumulation-section).
    bool accumulates = composite == PrCssComposite_Accumulate;
    effect->iterationComposite = accumulates ? PrCssComposite_Accumulate : PrCssComposite_Replace;
    cssAnimationEffectChanged(effect);
}

void prCssKeyframeEffectTiming(const PrCssKeyframeEffect* effect, PrCssEffectTiming* out) {
    const PrLayoutEffectTiming& t = effect->timing;
    *out = PrCssEffectTiming{
        .delay = t.delay,
        .endDelay = t.endDelay,
        .iterationStart = t.iterationStart,
        .iterations = t.iterations,
        .duration = effect->duration,
        .easing = prRawStringView(&effect->easing),
        .fill = effect->fill,
        .direction = PrCssPlaybackDirection(t.direction),
    };
}

void prCssKeyframeEffectComputedTiming(const PrCssKeyframeEffect* effect, PrCssEffectTiming* timing,
        PrCssComputedTiming* out) {
    // The delays are as given, and the duration is the iteration duration, which a progress-based timeline converts to
    // a percentage of its range with the times (web-animations-2/#dom-animationeffect-getcomputedtiming).
    prCssKeyframeEffectTiming(effect, timing);
    PrLayoutEffectTiming used = cssEffectUsedTiming(effect);
    timing->duration = used.duration;
    timing->fill = PrCssFillMode(effect->timing.fill);
    double local = effect->animation != nullptr ? cssAnimationCurrentTime(effect->animation) : kPrF64Nan;
    double rate = effect->animation != nullptr ? effect->animation->playback.rate : 1;
    bool boundary = effect->animation != nullptr && cssAnimationAtTimelineBoundary(effect->animation);
    PrLayoutComputedTiming c = prLayoutEffectTimingCompute(&used, local, rate, boundary);
    *out = PrCssComputedTiming{c.endTime, c.activeDuration, c.localTime, c.progress, c.currentIteration};
}

PrStatus prCssKeyframeEffectUpdateTiming(PrCssKeyframeEffect* effect, const PrCssEffectTiming* timing,
        PrCssTimingMembers members) {
    CssValueList easing{};
    if (!timingValid(*timing, members) || !parseTimingEasing(*timing, members, &easing))
        return PrStatus_InvalidData;
    applyTiming(effect, *timing, members, &easing);
    cssValueListReset(&easing);
    if (PrCssAnimation* animation = effect->animation) {
        // What a script sets of a CSS animation's timing, its style no longer changes (css-animations-2/#animations).
        animation->timingOverridden |= members;
        cssAnimationUpdateFinishedState(animation, false, false);
    }
    cssAnimationEffectChanged(effect);
    return PrStatus_Ok;
}

PrStatus prCssKeyframeEffectSetKeyframes(PrCssKeyframeEffect* effect, const PrCssKeyframe* PR_NULLABLE keyframes,
        uint32_t count) {
    CssKeyframes* frames = nullptr;
    PrStatus status = makeKeyframes(keyframes, count, &frames);
    if (status != PrStatus_Ok)
        return status;
    cssKeyframesRelease(effect->keyframes);
    effect->keyframes = frames;
    cssValueListReset(&effect->defaultEasing);
    // A CSS animation's keyframes are the script's from now on (css-animations-2/#animations).
    if (effect->animation != nullptr)
        effect->animation->keyframesOverridden = true;
    cssAnimationEffectChanged(effect);
    return PrStatus_Ok;
}

PrCssKeyframeList* prCssKeyframeListCreate(void) {
    return allocZeroed<PrCssKeyframeList>();
}

void prCssKeyframeListDestroy(PrCssKeyframeList* PR_NULLABLE list) {
    if (list == nullptr)
        return;
    list->frames.reset();
    list->properties.reset();
    prTextBufferReset(&list->text);
    prMemoryFree(list);
}

void prCssKeyframeEffectKeyframes(const PrCssKeyframeEffect* effect, PrCssKeyframeList* list) {
    // The styles of an effect that a style made come up to date first, which can give it other keyframes
    // (css-animations-2/#requirements-on-pending-style-changes). A script's effect makes no style change.
    const PrCssAnimation* animation = effect->animation;
    PrCssPresentation* presentation = cssPresentationOf(effect->document);
    if (presentation != nullptr && animation != nullptr && animation->kind != PrCssAnimationKind_Script)
        cssPresentationUpdateStyle(presentation);
    list->frames.clear();
    list->properties.clear();
    prTextBufferClear(&list->text);
    KeyframeReport report{list};
    if (animation != nullptr && animation->kind == PrCssAnimationKind_Transition && effect->keyframes == nullptr) {
        // A transition's keyframes are its endpoints, with its property (css-transitions-2/#csstransition).
        for (uint32_t i = 0; i < 2; ++i) {
            report.frame(double(i), double(i), "linear", PrCssComposite_Auto);
            PrTextBuffer value{};
            for (uint32_t k = 0; k < effect->frames.count; ++k) {
                if (effect->frames.data[k].offset == double(i))
                    cssSerializeValues(&value, cssValuePoolRun(&effect->values, effect->frames.data[k].value));
            }
            for (uint32_t k = 0; k < effect->customFrames.count; ++k) {
                if (effect->customFrames.data[k].offset == double(i))
                    prTextBufferAppend(&value, effect->customFrames.data[k].value);
            }
            report.property(prRawStringView(&animation->name), prTextBufferView(&value));
            prTextBufferReset(&value);
        }
        return;
    }
    if (effect->keyframes == nullptr)
        return;
    const RawArray<CssKeyframeRecord>& records = effect->keyframes->frames;
    // A CSS animation's keyframes come in the order of css-animations-2/#keyframes. A script's come as given.
    bool rules = records.count != 0 && records.data[0].rule != nullptr;
    RawArray<uint32_t> order;
    for (uint32_t i = 0; i < records.count; ++i)
        order.push(i);
    RawArray<double> computed;
    for (uint32_t i = 0; i < records.count; ++i)
        computed.push(cssKeyframeComputedOffset(effect, records.data[i], nullptr));
    if (rules) {
        stableSortItems(order.span(), [&](uint32_t x, uint32_t y) {
            const CssKeyframeRecord& a = records.data[x];
            const CssKeyframeRecord& b = records.data[y];
            bool ta = a.range != PrCssKeyword_Normal;
            bool tb = b.range != PrCssKeyword_Normal;
            if (ta != tb)
                return tb;
            // Unresolved timeline offsets keep their order after the others.
            double ox = ta ? computed.data[x] : a.offset;
            double oy = tb ? computed.data[y] : b.offset;
            if (prF64IsNan(ox) || prF64IsNan(oy))
                return !prF64IsNan(ox) && prF64IsNan(oy);
            return ox < oy;
        });
    }
    // The implicit keyframes at 0 and 1 hold the target's values of the properties that no keyframe sets at or before
    // 0, or at or after 1, among those that the keyframes animate.
    RawArray<PrCssProperty> animated;
    RawArray<PrCssProperty> early;
    RawArray<PrCssProperty> late;
    if (rules) {
        for (uint32_t i = 0; i < records.count; ++i) {
            if (prF64IsNan(computed.data[i]))
                continue;
            // A shorthand that a declaration keeps, as it holds a CSS-wide keyword or a substitution, sets its
            // longhands. A property that no style animates sets nothing.
            auto add = [&](PrCssProperty property) {
                CssStyleSlot slot = cssStyleSlot(property);
                if (slot.group == CssStyleGroup_Count || slot.group == CssStyleGroup_Animation)
                    return;
                if (!animated.contains(property))
                    animated.push(property);
                if (computed.data[i] <= 0 && !early.contains(property))
                    early.push(property);
                if (computed.data[i] >= 1 && !late.contains(property))
                    late.push(property);
            };
            forEachKeyframeProperty(records.data[i], [&](PrCssProperty property, uint32_t, const CssDeclaration*) {
                if (property >= PrCssProperty_Count)
                    return;
                CssPropertyList longhands = cssPropertyLonghands(property);
                if (longhands.count == 0)
                    add(property);
                for (uint32_t l = 0; l < longhands.count; ++l)
                    add(longhands.data[l]);
            });
        }
    }
    const CssComputedStyle* base = rules && animated.count != 0 ? targetBaseStyle(effect) : nullptr;
    PrTextBuffer defaultEasing{};
    if (effect->defaultEasing.count != 0)
        cssSerializeValues(&defaultEasing, cssValueListRun(&effect->defaultEasing));
    else
        prTextBufferAppend(&defaultEasing, "linear");
    auto implicit = [&](double offset, const RawArray<PrCssProperty>& set) {
        bool any = false;
        for (uint32_t p = 0; p < animated.count && !any; ++p)
            any = !set.contains(animated.data[p]);
        if (!any)
            return;
        PrCssComposite composite =
            effect->composite == PrCssComposite_Auto ? PrCssComposite_Replace : effect->composite;
        report.frame(offset, offset, prTextBufferView(&defaultEasing), composite);
        for (uint32_t p = 0; p < animated.count; ++p) {
            PrCssProperty property = animated.data[p];
            if (set.contains(property))
                continue;
            PrTextBuffer value{};
            if (base != nullptr)
                cssSerializeValues(&value, cssComputedValue(base, property));
            report.property(prCssPropertyName(property), prTextBufferView(&value));
            prTextBufferReset(&value);
        }
    };
    bool startDone = !rules;
    for (uint32_t n = 0; n <= order.count; ++n) {
        // The implicit keyframe at 0 goes before the others, and the one at 1 after those at an offset.
        bool timelineNext = n == order.count || records.data[order.data[n]].range != PrCssKeyword_Normal;
        if (!startDone) {
            implicit(0, early);
            startDone = true;
        }
        if (rules && timelineNext && (n == 0 || records.data[order.data[n - 1]].range == PrCssKeyword_Normal)) {
            implicit(1, late);
            rules = false;
        }
        if (n == order.count)
            break;
        uint32_t i = order.data[n];
        const CssKeyframeRecord& frame = records.data[i];
        PrTextBuffer easing{};
        if (frame.easing.count != 0)
            cssSerializeValues(&easing, cssValueListRun(&frame.easing));
        else
            prTextBufferAppend(&easing, prTextBufferView(&defaultEasing));
        bool unresolved = false;
        double offset = cssKeyframeComputedOffset(effect, frame, &unresolved);
        PrCssComputedKeyframe& made = report.frame(frame.offset, offset, prTextBufferView(&easing), frame.composite);
        made.unresolved = unresolved;
        made.range = frame.range;
        made.rangeOffset = frame.rangeOffset;
        prTextBufferReset(&easing);
        if (frame.rule == nullptr) {
            for (uint32_t k = 0; k < frame.given.count; ++k)
                report.property(prRawStringView(&frame.given.data[k].name),
                    prRawStringView(&frame.given.data[k].value));
            continue;
        }
        forEachKeyframeProperty(frame, [&](PrCssProperty, uint32_t b, const CssDeclaration* declaration) {
            const CssDeclarationBlock* block = cssKeyframeBlock(frame, b);
            PrTextBuffer value{};
            cssSerializeValues(&value, cssDeclarationValue(block, declaration));
            report.property(cssDeclarationName(block, declaration), prTextBufferView(&value));
            prTextBufferReset(&value);
        });
    }
    prTextBufferReset(&defaultEasing);
    order.reset();
    computed.reset();
    animated.reset();
    early.reset();
    late.reset();
}

uint32_t prCssKeyframeListCount(const PrCssKeyframeList* list) {
    return list->frames.count;
}

PrCssComputedKeyframe prCssKeyframeListFrame(const PrCssKeyframeList* list, uint32_t index) {
    const CssListedKeyframe& listed = list->frames.data[index];
    PrCssComputedKeyframe frame = listed.frame;
    frame.easing = PrStringView{list->text.data + listed.easing, listed.easingSize};
    return frame;
}

void prCssKeyframeListProperty(const PrCssKeyframeList* list, uint32_t frame, uint32_t index, PrStringView* name,
        PrStringView* value) {
    const CssListedProperty& property = list->properties.data[list->frames.data[frame].first + index];
    *name = PrStringView{list->text.data + property.name, property.nameSize};
    *value = PrStringView{list->text.data + property.value, property.valueSize};
}

// ---------------------------------------------------------------------------------------------------------------------
// Animations

PrDomEventTarget* prCssAnimationAsEventTarget(PrCssAnimation* animation) {
    return animation;
}

PrCssAnimation* PR_NULLABLE prCssAnimationFromEventTarget(PrDomEventTarget* target) {
    return target->type == DomTargetType_Animation ? static_cast<PrCssAnimation*>(target) : nullptr;
}

PrCssAnimation* prCssAnimationCreate(PrDomDocument* document, PrCssKeyframeEffect* PR_NULLABLE effect,
        PrCssTimeline* PR_NULLABLE timeline) {
    PrCssAnimation* a = cssAnimationMake(document, PrCssAnimationKind_Script);
    cssAnimationSetTimeline(a, timeline);
    prCssAnimationSetEffect(a, effect);
    return a;
}

void prCssAnimationRetain(PrCssAnimation* animation) {
    ++animation->references;
}

void prCssAnimationRelease(PrCssAnimation* PR_NULLABLE animation) {
    domEventTargetRelease(animation);
}

PrCssAnimationKind prCssAnimationKind(const PrCssAnimation* animation) {
    return animation->kind;
}

PrStringView prCssAnimationName(const PrCssAnimation* animation) {
    return prRawStringView(&animation->name);
}

PrStringView prCssAnimationId(const PrCssAnimation* animation) {
    return prRawStringView(&animation->id);
}

void prCssAnimationSetId(PrCssAnimation* animation, PrStringView id) {
    prRawStringReplace(&animation->id, id);
}

PrCssKeyframeEffect* PR_NULLABLE prCssAnimationEffect(const PrCssAnimation* animation) {
    return animation->effect;
}

void prCssAnimationSetEffect(PrCssAnimation* animation, PrCssKeyframeEffect* PR_NULLABLE effect) {
    // web-animations-1/#setting-the-associated-effect
    if (animation->effect == effect)
        return;
    // A CSS animation's effect is the script's from now on (css-animations-2/#animations).
    if (effect != nullptr && effect->animation != nullptr)
        prCssAnimationSetEffect(effect->animation, nullptr);
    PrCssKeyframeEffect* old = animation->effect;
    if (old != nullptr) {
        cssAnimationEffectChanged(old);
        old->animation = nullptr;
        cssAnimationIndexEffect(old);
    }
    if (effect != nullptr) {
        prCssKeyframeEffectRetain(effect);
        effect->animation = animation;
        cssAnimationIndexEffect(effect);
        cssAnimationEffectChanged(effect);
    }
    animation->effect = effect;
    // Only a script sets the effect of a CSS animation, whose style made it with its own.
    if (animation->kind == PrCssAnimationKind_Css)
        animation->effectOverridden = true;
    prCssKeyframeEffectRelease(old);
    cssAnimationUpdateFinishedState(animation, false, false);
}

PrCssTimeline* PR_NULLABLE prCssAnimationTimeline(const PrCssAnimation* animation) {
    // An unresolved timeline is null in the OM (https://github.com/w3c/csswg-drafts/issues/13807).
    PrCssTimeline* timeline = animation->timeline;
    bool unresolved = timeline != nullptr && timeline->document != nullptr &&
        timeline == cssAnimations(timeline->document).unresolved;
    return unresolved ? nullptr : timeline;
}

void prCssAnimationSetTimeline(PrCssAnimation* animation, PrCssTimeline* PR_NULLABLE timeline) {
    // The animation no longer looks up the timeline that animation-timeline names.
    animation->timelineOverridden = true;
    prRawStringReset(&animation->timelineName);
    animation->timelineTree = nullptr;
    cssAnimationSetTimeline(animation, timeline);
}

double prCssAnimationStartTime(const PrCssAnimation* animation) {
    return animation->playback.startTime;
}

PrStatus prCssAnimationSetStartTime(PrCssAnimation* animation, double time) {
    // web-animations-1/#setting-the-start-time-of-an-animation, and
    // web-animations-2/#setting-the-start-time-of-an-animation, which ends any alignment to the attachment range.
    animation->autoAlign = false;
    double timeline = timelineTime(animation);
    if (prF64IsNan(timeline) && !prF64IsNan(time))
        animation->playback.holdTime = kPrF64Nan;
    double previous = cssAnimationCurrentTime(animation);
    applyPendingRate(animation);
    animation->playback.startTime = time;
    if (!prF64IsNan(time)) {
        if (animation->playback.rate != 0)
            animation->playback.holdTime = kPrF64Nan;
    } else {
        animation->playback.holdTime = previous;
    }
    if (animation->pending != CssPendingTask_None) {
        animation->pending = CssPendingTask_None;
        settle(animation, PrCssAnimationPromise_Ready, PrCssPromiseState_Fulfilled);
    }
    animation->playStateOverridden = true;
    cssAnimationUpdateFinishedState(animation, true, false);
    if (animation->effect != nullptr)
        cssAnimationEffectChanged(animation->effect);
    return PrStatus_Ok;
}

double prCssAnimationCurrentTime(const PrCssAnimation* animation) {
    return cssAnimationCurrentTime(animation);
}

PrStatus prCssAnimationSetCurrentTime(PrCssAnimation* animation, double time) {
    // web-animations-1/#setting-the-current-time-of-an-animation
    PrStatus status = cssAnimationSilentlySetCurrentTime(animation, time);
    if (status != PrStatus_Ok || prF64IsNan(time))
        return status;
    if (animation->pending == CssPendingTask_Pause) {
        animation->playback.holdTime = time;
        applyPendingRate(animation);
        animation->playback.startTime = kPrF64Nan;
        animation->pending = CssPendingTask_None;
        settle(animation, PrCssAnimationPromise_Ready, PrCssPromiseState_Fulfilled);
    }
    cssAnimationUpdateFinishedState(animation, true, false);
    if (animation->effect != nullptr)
        cssAnimationEffectChanged(animation->effect);
    return PrStatus_Ok;
}

bool prCssAnimationRange(const PrCssAnimation* animation, bool end, PrTextBuffer* name, PrTextBuffer* offset) {
    CssValueRun run = cssValueListRun(end ? &animation->rangeEnd : &animation->rangeStart);
    uint32_t length = run.count;
    PrCssKeyword range = PrCssKeyword_Normal;
    for (uint32_t i = 0; i < run.count; i += run.values[i].next) {
        if (run.values[i].kind == PrCssValueKind_Keyword)
            range = cssValueKeyword(&run.values[i]);
        else
            length = i;
    }
    if (range == PrCssKeyword_Normal && length == run.count)
        return false;
    if (range != PrCssKeyword_Normal)
        prTextBufferAppend(name, prCssKeywordName(range));
    if (length == run.count) {
        prTextBufferAppend(offset, end ? "100%" : "0%");
        return true;
    }
    // The offset as it computes: a percentage, or an absolute length in px, alone, or a calculation of both.
    double value = 0;
    if (cssMathTo(run, length, PrCssUnit_Percent, &value)) {
        cssSerializeNumber(offset, value);
        prTextBufferAppendChar(offset, '%');
    } else if (cssMathTo(run, length, PrCssUnit_Px, &value)) {
        cssSerializeNumber(offset, value);
        prTextBufferAppend(offset, "px");
    } else {
        cssSerializeValues(offset, cssValueSubtree(run, length));
    }
    return true;
}

bool prCssAnimationRangeValid(bool end, PrStringView text) {
    CssValueList range{};
    bool valid = parseItem(end ? PrCssProperty_AnimationRangeEnd : PrCssProperty_AnimationRangeStart, text, &range);
    cssValueListReset(&range);
    return valid;
}

PrStatus prCssAnimationSetRange(PrCssAnimation* animation, bool end, PrStringView text) {
    CssValueList range{};
    if (!parseItem(end ? PrCssProperty_AnimationRangeEnd : PrCssProperty_AnimationRangeStart, text, &range))
        return PrStatus_InvalidData;
    CssValueList& set = end ? animation->rangeEnd : animation->rangeStart;
    cssValueListReset(&set);
    set = range;
    if (end)
        animation->rangeEndOverridden = true;
    else
        animation->rangeStartOverridden = true;
    // The effect's timing follows the new range at once. An auto-aligned start time aligns to it as the timeline next
    // updates, after the layout that places the range (web-animations-2/#auto-aligning-start-time), and the finished
    // state follows then, so that the boundaries of a range set one after the other make one change.
    if (animation->effect != nullptr)
        cssAnimationEffectChanged(animation->effect);
    return PrStatus_Ok;
}

double prCssAnimationPlaybackRate(const PrCssAnimation* animation) {
    return animation->playback.rate;
}

void prCssAnimationSetPlaybackRate(PrCssAnimation* animation, double rate) {
    // web-animations-1/#setting-the-playback-rate-of-an-animation
    animation->hasPendingRate = false;
    double previous = cssAnimationCurrentTime(animation);
    bool wasForward = animation->playback.rate >= 0;
    animation->playback.rate = rate;
    // An animation whose start time a progress-based timeline runs keeps it relative to the attachment range, and its
    // current time scales with the rate: an auto-aligned start time aligns again, to the range's end if the rate makes
    // the animation run backward, and a rate that turns the animation around mirrors any other across the range. A hold
    // time that is not auto-aligned away holds the current time as it is.
    bool progress = cssTimelineIsProgress(animation->timeline) && !prF64IsNan(animation->playback.startTime);
    if (progress && animation->autoAlign) {
        cssAnimationAutoAlign(animation);
        cssAnimationUpdateFinishedState(animation, false, false);
    } else if (progress && prF64IsNan(animation->playback.holdTime)) {
        if (wasForward != (rate >= 0)) {
            double start = 0;
            double end = 0;
            attachmentRange(animation, &start, &end);
            animation->playback.startTime = start + end - animation->playback.startTime;
        }
        cssAnimationUpdateFinishedState(animation, false, false);
    } else if (!prF64IsNan(previous)) {
        prCssAnimationSetCurrentTime(animation, previous);
    }
    if (animation->effect != nullptr)
        cssAnimationEffectChanged(animation->effect);
}

PrCssPlayState prCssAnimationPlayState(const PrCssAnimation* animation) {
    // web-animations-1/#play-states
    double current = cssAnimationCurrentTime(animation);
    if (prF64IsNan(current) && prF64IsNan(animation->playback.startTime) && animation->pending == CssPendingTask_None)
        return PrCssPlayState_Idle;
    if (animation->pending == CssPendingTask_Pause ||
            (prF64IsNan(animation->playback.startTime) && animation->pending != CssPendingTask_Play))
        return PrCssPlayState_Paused;
    double rate = effectiveRate(animation);
    if (!prF64IsNan(current) && ((rate > 0 && current >= effectEnd(animation)) || (rate < 0 && current <= 0)))
        return PrCssPlayState_Finished;
    return PrCssPlayState_Running;
}

PrCssReplaceState prCssAnimationReplaceState(const PrCssAnimation* animation) {
    return animation->replaceState;
}

bool prCssAnimationPending(const PrCssAnimation* animation) {
    return animation->pending != CssPendingTask_None;
}

void prCssAnimationUpdateOwnerStyle(PrCssAnimation* animation) {
    const PrCssKeyframeEffect* effect = animation->effect;
    if (animation->owner == nullptr || effect == nullptr || effect->target == nullptr)
        return;
    CssRoot* root = cssDocumentRoot(effect->target->document);
    if (root->presentationHooks != nullptr)
        root->presentationHooks->styleCurrent(root->presentation, effect->target);
}

PrStatus prCssAnimationPlay(PrCssAnimation* animation) {
    PrStatus status = cssAnimationPlay(animation, true);
    if (status == PrStatus_Ok) {
        animation->playStateOverridden = true;
        if (animation->effect != nullptr)
            cssAnimationEffectChanged(animation->effect);
    }
    return status;
}

PrStatus prCssAnimationPause(PrCssAnimation* animation) {
    PrStatus status = cssAnimationPause(animation);
    if (status == PrStatus_Ok) {
        animation->playStateOverridden = true;
        if (animation->effect != nullptr)
            cssAnimationEffectChanged(animation->effect);
    }
    return status;
}

PrStatus prCssAnimationFinish(PrCssAnimation* animation) {
    // web-animations-1/#finishing-an-animation-section
    double rate = effectiveRate(animation);
    double end = effectEnd(animation);
    if (rate == 0 || (rate > 0 && !prF64IsFinite(end)))
        return PrStatus_InvalidState;
    applyPendingRate(animation);
    double limit = animation->playback.rate > 0 ? end : 0;
    cssAnimationSilentlySetCurrentTime(animation, limit);
    if (prF64IsNan(animation->playback.startTime) && timelineActive(animation))
        animation->playback.startTime = timelineTime(animation) - limit / animation->playback.rate;
    if (animation->pending == CssPendingTask_Pause && !prF64IsNan(animation->playback.startTime)) {
        animation->playback.holdTime = kPrF64Nan;
        animation->pending = CssPendingTask_None;
        settle(animation, PrCssAnimationPromise_Ready, PrCssPromiseState_Fulfilled);
    }
    if (animation->pending == CssPendingTask_Play && !prF64IsNan(animation->playback.startTime)) {
        animation->pending = CssPendingTask_None;
        settle(animation, PrCssAnimationPromise_Ready, PrCssPromiseState_Fulfilled);
    }
    cssAnimationUpdateFinishedState(animation, true, true);
    if (animation->effect != nullptr)
        cssAnimationEffectChanged(animation->effect);
    return PrStatus_Ok;
}

void prCssAnimationCancel(PrCssAnimation* animation) {
    // A CSS animation that a script canceled stays idle as its animation-play-state changes, as one that a script
    // played or paused keeps its state.
    animation->playStateOverridden = true;
    cssAnimationCancel(animation);
    cssAnimationRelist(animation);
    if (animation->effect != nullptr)
        cssAnimationEffectChanged(animation->effect);
}

PrStatus prCssAnimationReverse(PrCssAnimation* animation) {
    // web-animations-1/#reversing-an-animation-section
    if (!timelineActive(animation))
        return PrStatus_InvalidState;
    bool hadPending = animation->hasPendingRate;
    double original = animation->pendingRate;
    // A zero rate stays zero, of which no sign shows.
    double rate = effectiveRate(animation);
    animation->pendingRate = rate == 0 ? 0 : -rate;
    animation->hasPendingRate = true;
    PrStatus status = cssAnimationPlay(animation, true);
    if (status != PrStatus_Ok) {
        animation->hasPendingRate = hadPending;
        animation->pendingRate = original;
        return status;
    }
    animation->playStateOverridden = true;
    if (animation->effect != nullptr)
        cssAnimationEffectChanged(animation->effect);
    return PrStatus_Ok;
}

void prCssAnimationUpdatePlaybackRate(PrCssAnimation* animation, double rate) {
    // web-animations-1/#seamlessly-updating-the-playback-rate-of-an-animation
    PrCssPlayState previous = prCssAnimationPlayState(animation);
    animation->pendingRate = rate;
    animation->hasPendingRate = true;
    if (animation->pending != CssPendingTask_None) {
        // The task applies the rate.
    } else if (previous == PrCssPlayState_Idle || previous == PrCssPlayState_Paused ||
            prF64IsNan(cssAnimationCurrentTime(animation))) {
        applyPendingRate(animation);
    } else if (previous == PrCssPlayState_Finished) {
        double unconstrained = unheldTime(animation);
        double time = timelineTime(animation);
        animation->playback.startTime = rate != 0 ? time - unconstrained / rate : time;
        applyPendingRate(animation);
        cssAnimationUpdateFinishedState(animation, false, false);
    } else {
        cssAnimationPlay(animation, false);
    }
    if (animation->effect != nullptr)
        cssAnimationEffectChanged(animation->effect);
}

void prCssAnimationPersist(PrCssAnimation* animation) {
    animation->replaceState = PrCssReplaceState_Persisted;
}

PrStatus prCssAnimationCommitStyles(PrCssAnimation* animation) {
    PrCssKeyframeEffect* effect = animation->effect;
    if (effect == nullptr)
        return PrStatus_Ok;
    PrDomElement* target = effect->target;
    if (target == nullptr || effect->pseudo != CssPseudo_None || !domIsConnected(target))
        return PrStatus_InvalidState;
    // The computed values, with the effects at the animation's current time.
    PrCssStyleDeclaration* computed =
        prCssStylePropertiesAsCssStyleDeclaration(prCssElementComputedStyle(target, PrStringView{}));
    PrCssStyleDeclaration* inlineStyle = prCssStylePropertiesAsCssStyleDeclaration(prCssElementStyle(target));
    RawArray<PrCssProperty> done;
    for (uint32_t i = 0; i < effect->frames.count; ++i) {
        PrCssProperty property = effect->frames.data[i].property;
        if (done.contains(property))
            continue;
        done.push(property);
        PrCssDeclarationName name = prCssDeclarationNameFromProperty(property);
        PrRawString value = prCssStyleDeclarationGetPropertyValue(computed, &name);
        prCssStyleDeclarationSetProperty(inlineStyle, &name, prRawStringView(&value), false);
        prRawStringReset(&value);
    }
    done.reset();
    // The custom properties alike, each once: an effect's custom properties are distinct.
    for (uint32_t i = 0; i < effect->customProperties.count; ++i) {
        PrCssDeclarationName name{};
        if (!prCssStyleDeclarationNameFromText(computed, effect->customProperties.data[i].name, &name))
            continue;
        PrRawString value = prCssStyleDeclarationGetPropertyValue(computed, &name);
        prCssStyleDeclarationSetProperty(inlineStyle, &name, prRawStringView(&value), false);
        prRawStringReset(&value);
        prCssDeclarationNameReset(&name);
    }
    return PrStatus_Ok;
}

PrCssPromiseState prCssAnimationPromiseState(const PrCssAnimation* animation, PrCssAnimationPromise promise,
        uint32_t* generation) {
    if (promise == PrCssAnimationPromise_Ready) {
        *generation = animation->readyGeneration;
        return animation->ready;
    }
    *generation = animation->finishedGeneration;
    return animation->finished;
}

bool prCssAnimationRunning(const PrCssAnimation* animation) {
    return animation->listed;
}

void prCssDocumentSetAnimationCallback(PrDomDocument* document, const PrCssAnimationCallback* PR_NULLABLE callback) {
    CssAnimations& animations = cssAnimations(document);
    const PrCssAnimationCallback replaced = animations.callback;
    animations.callback = callback != nullptr ? *callback : PrCssAnimationCallback{};
    if (replaced.releaseFn != nullptr)
        replaced.releaseFn(replaced.context);
}

void prCssAnimationNotifyFinished(PrCssAnimation* animation) {
    if (!animation->finishScheduled)
        return;
    setFinishScheduled(animation, false);
    cssAnimationFinishNotification(animation);
    cssAnimationRelist(animation);
}

bool prCssPropertyAnimatable(PrStringView name) {
    if (name.size >= 2 && name.data[0] == '-' && name.data[1] == '-')
        return true;
    PrCssProperty property = cssPropertyFromText(name);
    if (property >= PrCssProperty_Count)
        return false;
    CssPropertySpan longhands = kCssPropertyLonghands[property];
    if (longhands.count == 0)
        return bitsetTest(kCssPropertyAnimatable, property);
    for (uint32_t i = 0; i < longhands.count; ++i) {
        if (bitsetTest(kCssPropertyAnimatable, kCssPropertyRuns[longhands.start + i]))
            return true;
    }
    return false;
}

bool prCssEasingValid(PrStringView text) {
    CssValueList easing{};
    bool valid = cssParseEasing(text, &easing);
    cssValueListReset(&easing);
    return valid;
}

uint32_t prCssDocumentAnimations(PrDomDocument* document, PrDomElement* PR_NULLABLE root, bool subtree,
        PrCssAnimation* PR_NONNULL* PR_NULLABLE out, uint32_t capacity) {
    // The styles are brought up to date first, which starts and cancels CSS animations and transitions
    // (web-animations-1/#dom-animatable-getanimations).
    CssRoot* style = cssDocumentRoot(document);
    const PrDomElement* flushed = root != nullptr ? root : domDocumentElement(document);
    if (style->presentationHooks != nullptr && flushed != nullptr)
        style->presentationHooks->styleCurrent(style->presentation, flushed);
    CssAnimations& animations = cssAnimations(document);
    RawArray<PrCssAnimation*> found;
    for (uint32_t i = 0; i < animations.list.count; ++i) {
        PrCssAnimation* a = animations.list.data[i];
        if (!relevant(a))
            continue;
        const PrDomElement* target = a->effect->target;
        if (target == nullptr || target->document != document || !domIsConnected(target))
            continue;
        bool own = target == root && a->effect->pseudo == CssPseudo_None;
        bool within = root == nullptr || (subtree ? domShadowIncludingContains(root, target) : own);
        if (within)
            found.push(a);
    }
    sortItems(found.span(), [](PrCssAnimation* x, PrCssAnimation* y) {
        if (x->effect->target == y->effect->target && x->effect->pseudo != y->effect->pseudo &&
                x->owner != nullptr && y->owner != nullptr && x->kind == y->kind)
            return pseudoRank(x->effect->pseudo) < pseudoRank(y->effect->pseudo);
        return cssAnimationBefore(x, y);
    });
    for (uint32_t i = 0; i < found.count && i < capacity; ++i) {
        prCssAnimationRetain(found.data[i]);
        out[i] = found.data[i];
    }
    uint32_t count = found.count;
    found.reset();
    return count;
}

PrCssAnimationPlaybackEvent* prCssAnimationPlaybackEventCreate(PrStringView type, const PrCssAnimationPlaybackEventInit* init) {
    PrCssAnimationPlaybackEvent* event =
        domEventCreate<PrCssAnimationPlaybackEvent>(type, init->event, PrDomEventKind_AnimationPlayback);
    PlaybackEventData* data = allocZeroed<PlaybackEventData>();
    data->destroy = [](DomEventExtra* extra) { prMemoryFree(extra); };
    data->currentTime = init->currentTime;
    data->timelineTime = init->timelineTime;
    data->currentPercent = init->currentPercent;
    data->timelinePercent = init->timelinePercent;
    event->extra = data;
    return event;
}

PrDomEvent* prCssAnimationPlaybackEventAsEvent(PrCssAnimationPlaybackEvent* event) {
    return event;
}

PrCssAnimationPlaybackEvent* PR_NULLABLE prCssAnimationPlaybackEventFromEvent(PrDomEvent* event) {
    return event->kind == PrDomEventKind_AnimationPlayback ? static_cast<PrCssAnimationPlaybackEvent*>(event) : nullptr;
}

double prCssAnimationPlaybackEventCurrentTime(const PrCssAnimationPlaybackEvent* event, bool* PR_NULLABLE percent) {
    const PlaybackEventData* data = static_cast<const PlaybackEventData*>(event->extra);
    if (percent != nullptr)
        *percent = data != nullptr && data->currentPercent;
    return data != nullptr ? data->currentTime : kPrF64Nan;
}

double prCssAnimationPlaybackEventTimelineTime(const PrCssAnimationPlaybackEvent* event, bool* PR_NULLABLE percent) {
    const PlaybackEventData* data = static_cast<const PlaybackEventData*>(event->extra);
    if (percent != nullptr)
        *percent = data != nullptr && data->timelinePercent;
    return data != nullptr ? data->timelineTime : kPrF64Nan;
}
