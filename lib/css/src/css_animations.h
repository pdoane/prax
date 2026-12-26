// The animation model of a document: its timelines, the keyframe effects that its animations play, and the animations
// themselves, whether a script makes them or the styles of a presentation run them as CSS animations and transitions
// (pr/css_animations.h).
//
// web-animations-1 - https://drafts.csswg.org/web-animations-1/
// css-animations-2 - https://drafts.csswg.org/css-animations-2/
// css-transitions-2 - https://drafts.csswg.org/css-transitions-2/
//
// An animation, an effect, and a timeline that a script makes each hold a reference to their document. The document's
// own timelines, its document timeline and its unresolved timeline, are the document's, and forget the document as the
// document is destroyed.
//
// The document lists the animations that may still apply an effect, run a task or notify something, in the order that
// they were made, and holds a reference to each. Only the animations whose timeline is active are listed: those of a
// document that a presentation shows. An animation leaves the list when it is idle, or finished with nothing left to
// do, and returns when it plays again. A CSS animation or transition is owned by the presentation whose styles run it,
// and stays listed while those styles do. As the presentation detaches, its animations are canceled and the list is
// emptied, which breaks the cycle between the document and the animations of its elements.

#pragma once

#include "pr/css_animations.h"
#include "pr/hash_index.h"
#include "pr/layout_animation.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

#include "css/src/css_animation.h"
#include "css/src/css_cascade.h"
#include "css/src/css_keyframes.h"
#include "css/src/css_selector.h"
#include "css/src/css_value.h"
#include "dom/src/dom_event.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct CssPresentation;

// The phase of an animation as its CSS events last saw it (css-animations-2/#events,
// css-transitions-2/#transition-events). Idle is the phase of an animation whose events have not run, or that has no
// current time.
enum {
    AnimationPhase_Idle,
    AnimationPhase_Before,
    AnimationPhase_Active,
    AnimationPhase_After,
};
typedef uint8_t AnimationPhase;

// The task that an animation waits to run once it is ready (web-animations-1/#pending-play-task).
enum {
    CssPendingTask_None,
    CssPendingTask_Play,
    CssPendingTask_Pause,
};
typedef uint8_t CssPendingTask;

// A keyframe of an effect, computed for its target: one longhand's value at an offset.
struct CssAnimateKeyframe {
    double offset;                  // in [0, 1]
    PrCssProperty property;
    CssValueSpan value;
    CssValueSpan easing;            // the keyframe's own easing, or empty for the effect's default
    PrCssComposite composite;

    // True if the keyframe takes the element's base value in place of `value`, as revert-layer and revert-rule roll the
    // animation origin back to the author origin (css-cascade-5/#revert-layer).
    bool base;

    // What computing `value` read: the target's font group or line height (PrCssKeyframeEffect::readsFont), the
    // parent's value of a property that does not inherit (PrCssKeyframeEffect::inheritsReset), and the target's custom
    // properties, which its declaration substituted (PrCssKeyframeEffect::substitutes).
    bool readsFont;
    bool inheritsReset;
    bool substitutes;
};

// A custom property that an effect's keyframes animate, and the run of its keyframes in the effect's `customFrames`.
struct CssAnimateCustomProperty {
    PrStringView name;              // in the effect's `customText`
    uint32_t hash;                  // cssCustomHash of the name
    uint32_t first;
    uint32_t count;
};

// The scroll container that a scroll progress timeline follows, relative to its element
// (scroll-animations-1/#scroll-notation): the nearest that scrolls along its axis around the element's box, the
// viewport, or the element's own box, whose scroll is the viewport's if the element is the document's scrolling
// element. A ScrollTimeline and a named scroll progress timeline follow their element's own.
enum {
    CssTimelineScroller_Nearest,
    CssTimelineScroller_Root,
    CssTimelineScroller_Self,
};
typedef uint8_t CssTimelineScroller;

// What a progress-based timeline follows from its element, or from the element's pseudo-element `pseudo`: the scroll
// container that `scroller` names, for a scroll progress timeline, or the box itself as the subject of a view progress
// timeline, which crosses its nearest scroll container (scroll-animations-1/#view-timelines).
struct CssTimelineSource {
    CssTimelineScroller scroller;
    PrCssScrollAxis axis;
    CssPseudo pseudo;                               // CssPseudo_None for the element itself

    // Of a view progress timeline: one item of view-timeline-inset, computed, or empty for auto.
    CssValueList inset;
};

// Where the last layout put what a progress-based timeline follows, as distances in px along its axis from the scroll
// origin (css-overflow-3/#scroll-origin), so that scrolling away from the origin increases them. A scroll progress
// timeline reads only `position` and `range`.
struct CssTimelineGeometry {
    double position;                // the scroll offset
    double range;                   // the greatest scroll offset
    double subjectStart;            // the subject's border box, at a scroll offset of zero, from the scrollport's start
    double subjectEnd;
    double visibleStart;            // the visibility range: the scrollport, less its insets
    double visibleEnd;
};

// A name of a timeline that an element declares, with a reference to the timeline, or a name that its timeline-scope
// declares, without one. The name is tree-scoped: `tree` is the root of the shadow tree whose style declares it, or
// null for the document's tree, and a reference sees the names of its own tree and of the trees out from it
// (css-shadow-1/#shadow-names).
struct CssNamedTimeline {
    PrRawString name;
    const PrDomNode* PR_NULLABLE tree;
    PrCssTimeline* PR_NULLABLE timeline;
};

// The named timelines that an element declares (scroll-animations-1/#scroll-timelines-named,
// scroll-animations-1/#view-timelines-named), one for each name, and the names whose lookup its timeline-scope stops at
// it, which find the timelines of those names that its descendants declare (scroll-animations-1/#timeline-scope).
struct CssTimelineDeclarations {
    const PrDomElement* element;
    RawArray<CssNamedTimeline> timelines;
    RawArray<CssNamedTimeline> scope;
    bool scopesAll;
};

// A timeline of a document: a document timeline (web-animations-1/#the-documenttimeline-interface), or a progress-based
// timeline (web-animations-2/#progress-based-timeline).
struct CssTimeline {
    uint32_t references;
    PrDomDocument* PR_NULLABLE document;            // null once the document of its own timeline is destroyed
    PrCssTimelineKind kind;
    bool own;                                       // the document's own, which holds no reference to the document
    double originTime;                              // of a document timeline, on the document's timeline

    // A progress-based timeline: what it follows from `element`, which holds a reference and is null for a timeline
    // that a script made without one, and what the last layout found: the scroll container's element, with a reference
    // (`scroller`), and the geometry while it is active (scroll-animations-1/#scroll-timeline-progress). `sampled` says
    // that a layout has sampled it, and `moved` that a sample changed whether it is active or its geometry since the
    // document's animations last updated. `stale` says that it was made, or what it follows changed, since a rendering
    // update last sampled it (scroll-animations-1/#stale-timelines): a sample that a script forces leaves it stale.
    // `ranges` counts the samples that changed whether it is active or where its named ranges are, which places its
    // effects' timeline offsets.
    CssTimelineSource source;
    PrDomElement* PR_NULLABLE element;
    PrDomElement* PR_NULLABLE scroller;
    CssTimelineGeometry geometry;
    bool active;
    bool sampled;
    bool moved;
    bool stale;
    uint32_t ranges;
};

// What placed an effect's timeline offsets on its animation's timeline: the timeline, its count of range changes, and
// the attachment range on it. The offsets move when any of them changes.
struct CssKeyframePlacement {
    const PrCssTimeline* PR_NULLABLE timeline;
    uint32_t ranges;
    double start;
    double end;
};

// Whether an effect's sizing keywords interpolate with lengths (CssInterpolationContext::sizeKeywords).
enum {
    CssEffectSizeKeywords_Unset,    // not yet decided: the effect has not met its target's style
    CssEffectSizeKeywords_Numeric,  // interpolate-size: numeric-only
    CssEffectSizeKeywords_Allowed,  // interpolate-size: allow-keywords
};
typedef uint8_t CssEffectSizeKeywords;

// A keyframe effect (web-animations-1/#keyframe-effects).
struct CssKeyframeEffect {
    uint32_t references;
    PrDomDocument* document;                        // with a reference
    PrCssAnimation* PR_NULLABLE animation;          // the animation that plays it, which holds a reference to it
    PrDomElement* PR_NULLABLE target;               // with a reference
    PrRawString pseudoText;                         // the pseudo-element selector, or the null string for the element

    // The pseudo-element that `pseudoText` names, CssPseudo_None for the element, or CssPseudo_Count for one that no
    // presentation generates or animates.
    CssPseudo pseudo;

    // The timing as it applies: a duration of auto is zero, and a fill of auto is none. `duration` and `fill` are as
    // given, and `easing` is the given easing, serialized.
    PrLayoutEffectTiming timing;
    double duration;                                // NaN for auto
    PrCssFillMode fill;
    PrRawString easing;

    PrCssComposite composite;
    PrCssComposite iterationComposite;

    // The keyframes as given, or for a CSS animation those of its @keyframes rule. Null for a transition, whose
    // keyframes are its endpoints, or for an effect without keyframes.
    CssKeyframes* PR_NULLABLE keyframes;
    CssValueList defaultEasing;            // a CSS animation's animation-timing-function, for each keyframe

    // The keyframes computed for the target's style, in order of offset, and of appearance among equal offsets, with
    // the values they refer to. A transition's are its endpoints, which it sets itself (cssEffectHasEndpoints).
    // `computed` is false until they are computed, and after the effect or the target's style changes, but for
    // endpoints, which stay computed.
    CssValuePool values;
    RawArray<CssAnimateKeyframe> frames;

    // The keyframes of custom properties, in order of name and then as `frames`, the properties whose runs of them they
    // are, and the text that they view, their names, values and base URL. The cascade computes their values as it
    // computes the target's custom properties (CssCustomAnimation). A transition's are its endpoints. `substitutes`
    // says that a keyframe of `frames` substituted the target's custom properties `custom`, which the effect holds a
    // reference to, so that the keyframes compute again for other custom properties.
    RawArray<CssCustomKeyframe> customFrames;
    RawArray<CssAnimateCustomProperty> customProperties;
    PrTextBuffer customText;
    const CssCustomProperties* PR_NULLABLE custom;
    bool substitutes;

    // True if a keyframe's value depends on the target's font group or line height: it is relative to its font or line
    // height (CssStyleContext::readsFont), or is of a flow-relative property, which maps to a physical one by the
    // writing mode and direction of the font group. `font` is the style that gave them, which the effect holds a
    // reference to, so that the keyframes compute again for another font group or line height, or null if no value
    // depends on them.
    bool readsFont;
    const CssComputedStyle* PR_NULLABLE font;

    bool computed;
    CssKeyframePlacement placement; // of the computed keyframes' timeline offsets

    // The target's interpolate-size as the effect might start: for a transition, that of the after-change style, and
    // otherwise that of the style that its keyframes first compute for. A later change leaves it, and the effect
    // (css-values-5/#interpolate-size).
    CssEffectSizeKeywords sizeKeywords;
    bool inheritsReset;             // true if a keyframe takes the parent's value of a property that does not inherit
    bool indexed;                   // counted in the document's index of animated targets
};

// A list of keyframes as getKeyframes reports them. Each keyframe's easing and each property's name and value are runs
// of `text`, and a keyframe's properties are a run of `properties` from its `first`.
struct CssListedKeyframe {
    PrCssComputedKeyframe frame;
    uint32_t easing;
    uint32_t easingSize;
    uint32_t first;
};

// A property of a listed keyframe, by the runs of its name and value.
struct CssListedProperty {
    uint32_t name;
    uint32_t nameSize;
    uint32_t value;
    uint32_t valueSize;
};

// The keyframes of the list, their properties, and the text of both.
struct CssKeyframeList {
    RawArray<CssListedKeyframe> frames;
    RawArray<CssListedProperty> properties;
    PrTextBuffer text;
};

// An animation (web-animations-1/#animations).
struct CssAnimation : DomCountedTarget {
    PrDomDocument* document;                        // with a reference
    PrCssAnimationKind kind;
    uint64_t sequence;                              // the order in which the document's animations were made
    PrCssKeyframeEffect* PR_NULLABLE effect;        // with a reference
    PrCssTimeline* PR_NULLABLE timeline;            // with a reference
    PrRawString id;

    // web-animations-1/#the-current-time-of-an-animation: the start time and hold time are on the timeline, unresolved
    // as NaN, and run at the playback rate. The pending playback rate applies when the pending task runs, or when the
    // animation next is not running (web-animations-1/#pending-playback-rate).
    PrLayoutPlayback playback;
    CssPendingTask pending;
    bool hasPendingRate;
    double pendingRate;
    double previousCurrentTime;                     // web-animations-1/#previous-current-time

    // A finish notification that waits for a microtask, and membership in the document's list, each hold the animation
    // (domEventTargetHold).
    bool finishScheduled;
    bool listed;

    // The current ready and finished promises (web-animations-1/#current-ready-promise).
    uint32_t readyGeneration;
    uint32_t finishedGeneration;
    PrCssPromiseState ready;
    PrCssPromiseState finished;

    PrCssReplaceState replaceState;

    // A CSS animation or transition: the presentation whose styles run it, or null once they no longer do
    // (css-animations-2/#owning-element-section), its name and position in its animation-name list, or a transition's
    // property, by name, and the values of reversing (css-transitions-1/#reversing). The property of a transition of a
    // custom property is PrCssProperty_Count, and its values are computed custom property values.
    CssPresentation* PR_NULLABLE owner;
    PrRawString name;
    uint32_t nameIndex;
    PrCssProperty property;
    CssValueList transitionTo;             // the transition's end value
    CssValueList reversingStart;           // css-transitions-1/#transition-reversing-adjusted-start-value
    PrRawString customTo;
    PrRawString customReversingStart;
    double reversingFactor;                // css-transitions-1/#transition-reversing-shortening-factor
    bool matched;                          // scratch: an item of the owner's animation-name matched it

    // What a script changed of a CSS animation, which its style no longer changes (css-animations-2/#animations). A
    // script's effect takes no timing or keyframes from the style.
    PrCssTimingMembers timingOverridden;
    bool playStateOverridden;
    bool keyframesOverridden;
    bool effectOverridden;
    bool cssPaused;                                 // as animation-play-state last gave it

    bool composited;                                // a compositor runs the effect on the target's box

    // On a progress-based timeline: the attachment range (scroll-animations-1/#named-range-animation-declaration), as
    // one item of animation-range-start and one of animation-range-end, computed, each empty for normal; and whether
    // the start time aligns to it while the timeline is active (web-animations-2/#auto-aligning-start-time).
    CssValueList rangeStart;
    CssValueList rangeEnd;
    bool autoAlign;

    // A CSS animation whose animation-timeline names a timeline: the name and its tree, which find the timeline anew as
    // the declarations change, or the null string. What a script set of the timeline and the attachment range, which
    // its style no longer changes.
    PrRawString timelineName;
    const PrDomNode* PR_NULLABLE timelineTree;
    bool timelineOverridden;
    bool rangeStartOverridden;
    bool rangeEndOverridden;

    // As the CSS events last saw it.
    AnimationPhase eventPhase;
    double eventIteration;
};

// A TransitionEvent, an AnimationEvent or an AnimationPlaybackEvent that waits for the next rendering update
// (web-animations-1/#pending-animation-event-queue). It holds its target, the element that originates the animated
// pseudo-element or the animation, and the animation that queued it, which orders the events.
struct CssAnimateEvent {
    PrDomEventTarget* target;
    PrCssAnimation* animation;
    PrStringView type;              // a literal
    PrDomEventKind kind;
    CssPseudo pseudo;               // the animated pseudo-element, or CssPseudo_None for the element
    PrRawString name;               // the property, or the animation's name
    double elapsedTime;             // in seconds
    double currentTime;             // of a playback event, or NaN
    double timelineTime;            // of a playback event, or NaN
    bool percent;                   // the times of a playback event are percentages of a progress-based timeline
    double scheduled;               // the time on the document's timeline that orders the events, or NaN
};

// A value that the effects of a target give a property that the cascade reads (cssCascadeReads), which the cascade
// takes as a declaration of the animation origin, or of the transition origin if `transition` is true.
struct CssAnimatedCascadeValue {
    PrCssProperty property;
    bool transition;
    CssValueSpan value; // in the pool that the list of values keeps beside it
};

// A target that effects animate, and the effects of animations that target it, in the order that they came to.
struct CssAnimatedTarget {
    const PrDomElement* element;
    CssPseudo pseudo;
    RawArray<PrCssKeyframeEffect* PR_NONNULL> effects;

    // The target's base style as the cascade computed it with what the effects gave the values that it reads when the
    // presentation last sampled them, with a reference, or null if they changed none (cssAnimateCascade).
    const CssComputedStyle* PR_NULLABLE cascaded;

    // What `cascaded` computed from, if no animation of a custom property decided it, so that a sampling that gives the
    // same keeps it: the base style, with a reference, whether the target was rendered in the top layer, and the values
    // of the properties that the cascade reads, whose runs `cascadePool` holds. Null `cascadedFrom` keeps nothing.
    const CssComputedStyle* PR_NULLABLE cascadedFrom;
    bool cascadedTopLayer;
    RawArray<CssAnimatedCascadeValue> cascadeValues;
    CssValuePool cascadePool;
};

// Releases what the target keeps of the style that cssAnimateCascade last returned for it.
void cssAnimatedTargetForget(CssAnimatedTarget* target);

// A driver of a document's animations other than its CSS animations and Web Animations, such as SVG's animation
// elements. The document's timeline drives it. Each update of the timeline updates the driver after the timeline's own
// animations, and the presentation sends the driver's events after theirs. Each function takes `context`.
struct CssAnimationDriver {
    void* PR_NULLABLE context;
    void (*update)(void* PR_NULLABLE context, double time);    // to the timeline's time, in milliseconds

    // Returns the time on the timeline, in milliseconds, at which its next event or change of interval is due, the
    // current time if one is due now, or -1 if none is ahead (cssAnimateNextEventTime).
    double (*nextEventTime)(void* PR_NULLABLE context, double time);

    // Returns true if what it animates changes as the timeline advances.
    bool (*animating)(void* PR_NULLABLE context);

    // Returns true if events wait for sendEvents, which dispatches them.
    bool (*hasEvents)(void* PR_NULLABLE context);
    void (*sendEvents)(void* PR_NULLABLE context);
};

// A document's animations.
struct CssAnimations {
    double time;                         // the document timeline's current time, in milliseconds
    bool active;                         // a presentation shows the document, and its window advances the timeline
    PrCssTimeline* PR_NULLABLE timeline; // the document's own, made on first use

    // The inactive timeline that a CSS animation plays on when the timeline name that it references finds none
    // (scroll-animations-1/#timeline-scoping), made on first use. The OM shows it as null.
    PrCssTimeline* PR_NULLABLE unresolved;
    uint64_t sequence;                   // the sequence of the next animation made

    // A pending animation is ready in the frame that renders it, at the time of that frame (web-animations-1/#ready).
    // `awaitsRender` says that a task became pending since a frame last made animations ready, which asks for a frame.
    bool awaitsRender;

    // The document's progress-based timelines, which hold no reference from here. The timelines that a frame's layout
    // made stale take their times from it once per frame, so that an animation whose effect changes its own timeline's
    // range lays out once more rather than without end (scroll-animations-1/#event-loop). `staleSampled` says that the
    // frame whose time the animations last moved to has done so.
    RawArray<PrCssTimeline* PR_NONNULL> progress;
    bool staleSampled;

    // The named timelines that the presentation's elements declare, by element, and whether a declaration changed since
    // the CSS animations that name timelines last found theirs (cssAnimateResolveTimelines).
    RawArray<CssTimelineDeclarations> declarations;
    HashIndex declarationIndex;
    bool namesStale;

    RawArray<PrCssAnimation* PR_NONNULL> list;
    RawArray<CssAnimateEvent> events;
    RawArray<CssAnimationDriver> drivers;
    bool recordsEvents;             // a window updates the rendering and dispatches the events
    PrCssAnimationCallback callback;

    // The targets of the effects that animations play, so that styling a target finds them at once.
    RawArray<CssAnimatedTarget> targets;
    HashIndex targetIndex;

    // Scratch of sampling.
    CssValuePool scratch;               // values that a target's effects override
    RawArray<PrCssProperty> overridden; // property of each override; its value is the span at the same index
    RawArray<CssValueSpan> overrides;
    RawArray<CssCustomAnimation> custom;             // the animations of a target's custom properties
    RawArray<CssAnimatedCascadeValue> cascadeValues; // the values that a target's effects give the properties that
    CssValuePool cascadePool;                        // the cascade reads, and their runs
    CssDeclarationBlock animationDeclarations;       // those of the animation origin, as declarations
    CssDeclarationBlock transitionDeclarations;      // those of the transition origin, as declarations
    RawArray<PrLayoutTrack> tracks;                  // tracks that cssAnimateTracks made last
    RawArray<PrLayoutKeyframe> keyframes;
};

// Returns the document's animations.
CssAnimations& cssAnimations(PrDomDocument* document);

// Adds a driver of the document's animations, or removes the driver whose context is `context`.
void cssAnimationDriverAdd(PrDomDocument* document, const CssAnimationDriver& driver);
void cssAnimationDriverRemove(PrDomDocument* document, void* PR_NULLABLE context);

// Frees the document's animations as the document is destroyed. The list is empty by then.
void cssAnimationsReset(CssAnimations* animations);

// Makes a progress-based timeline of `kind` of the document that follows `source` from `element`, inactive until a
// layout samples it, with one reference that the caller holds. The timeline takes `source.inset`.
PrCssTimeline* cssTimelineMakeProgress(PrDomDocument* document, PrCssTimelineKind kind,
    PrDomElement* PR_NULLABLE element, const CssTimelineSource& source);

// Sets what a progress-based timeline follows from its element to `source`, and its kind to `kind`, which it takes
// `source.inset` of. The next layout samples it again.
void cssTimelineSetSource(PrCssTimeline* timeline, PrCssTimelineKind kind, const CssTimelineSource& source);

// Returns true if the timeline is progress-based.
bool cssTimelineIsProgress(const PrCssTimeline* PR_NULLABLE timeline);

// Returns the document's unresolved timeline (CssAnimations::unresolved), which is never active.
PrCssTimeline* cssUnresolvedTimeline(PrDomDocument* document);

// Writes the distances along the axis of a progress-based timeline of `kind`, over `geometry`, at which its cover range
// starts and ends: where its time is 0% and 100% (scroll-animations-1/#scroll-timeline-progress,
// scroll-animations-1/#view-timeline-progress).
void cssTimelineCoverRange(PrCssTimelineKind kind, const CssTimelineGeometry& geometry, double* start, double* end);

// Sets what the last layout found under a progress-based timeline: the scroll container's element and the geometry, or
// null for neither, which makes it inactive. Marks it moved if that changes whether it is active or its geometry.
void cssTimelineSample(PrCssTimeline* timeline, PrDomElement* PR_NULLABLE scroller,
    const CssTimelineGeometry* PR_NULLABLE geometry);

// Returns the time on a progress-based timeline, which is active, of `offset`, one item of animation-range-start, or of
// animation-range-end if `end`, computed (scroll-animations-1/#named-ranges). Empty is normal, the start or the end of
// the timeline.
double cssTimelineOffsetTime(const PrCssTimeline* timeline, CssValueRun offset, bool end);

// Returns `time` on the animation's timeline as a time on its document's timeline, which orders the events that the
// animation queues, or NaN on a progress-based timeline, whose times are not times of the document.
double cssAnimationDocumentTime(const PrCssAnimation* animation, double time);

// Returns the timing of the effect as it applies (web-animations-2/#time-based-animation-to-a-proportional-animation):
// its own on a document timeline, and on a progress-based timeline converted to proportions of the attachment range of
// its animation, with an auto duration filling what the delays leave (web-animations-2/#intrinsic-iteration-duration).
PrLayoutEffectTiming cssEffectUsedTiming(const PrCssKeyframeEffect* effect);

// Returns true if the animation's progress-based timeline is at its source's scroll limit, while the animation follows
// the timeline's time there (web-animations-2/#at-timeline-boundary).
bool cssAnimationAtTimelineBoundary(const PrCssAnimation* animation);

// Sets the animation's timeline (web-animations-2/#setting-the-timeline), as its style does: unlike
// prCssAnimationSetTimeline, which a script calls, this does not override animation-timeline.
void cssAnimationSetTimeline(PrCssAnimation* animation, PrCssTimeline* PR_NULLABLE timeline);

// Returns the end time of the effect (web-animations-1/#animation-effect-end-time).
double cssEffectEndTime(const PrCssKeyframeEffect* effect);

// Returns the computed offset of a keyframe of the effect: the one that it holds, or for a timeline offset the fraction
// of the attachment range of the effect's animation at which the animation's timeline places it
// (scroll-animations-1/#named-range-keyframes). That is NaN for an attachment range with no length, and NaN with
// `unresolved` set where the effect has no animation on an active progress-based timeline.
double cssKeyframeComputedOffset(const PrCssKeyframeEffect* effect, const CssKeyframeRecord& frame,
    bool* PR_NULLABLE unresolved);

// Returns what places the effect's timeline offsets now.
CssKeyframePlacement cssKeyframePlacement(const PrCssKeyframeEffect* effect);

// Computes the effect's keyframes again if it has timeline offsets that moved since they were computed.
void cssKeyframesPlace(PrCssKeyframeEffect* effect);

// Returns the animation's current time, or NaN.
double cssAnimationCurrentTime(const PrCssAnimation* animation);

// Returns the timing of the animation's effect at its current time. The animation has an effect.
PrLayoutComputedTiming cssAnimationComputedTiming(const PrCssAnimation* animation);

// Forgets the effect's computed keyframes, unless they are a transition's endpoints (cssEffectHasEndpoints), and
// restyles its target in the document's presentation.
void cssAnimationEffectChanged(PrCssKeyframeEffect* effect);

// Returns true if the effect's keyframes are a transition's endpoints, which the transition sets as it starts. They
// stay computed: no change to the effect or to its target's style computes them again (PrCssKeyframeEffect::computed).
bool cssEffectHasEndpoints(const PrCssKeyframeEffect* effect);

// Lists the effect with its target in the document's index while the effect has an animation and a target, or takes it
// out.
void cssAnimationIndexEffect(PrCssKeyframeEffect* effect);

// Returns the index of the target in the document's index of animated targets, or kHashMissing.
uint32_t cssAnimatedTarget(const CssAnimations& animations, const PrDomElement* element, CssPseudo pseudo);

// Lists the animation if it runs, and keeps it listed. cssAnimationUnlistIdle drops those that no longer run.
void cssAnimationRelist(PrCssAnimation* animation);
void cssAnimationUnlistIdle(CssAnimations& animations);

// Makes an animation of the document, idle, with no effect and no timeline, with one reference that the caller holds.
PrCssAnimation* cssAnimationMake(PrDomDocument* document, PrCssAnimationKind kind);

// The procedures of web-animations-1/#playing-an-animation-section and the sections that follow it, which the methods
// and the styles of CSS animations run.
void cssAnimationResetPendingTasks(PrCssAnimation* animation);
void cssAnimationUpdateFinishedState(PrCssAnimation* animation, bool didSeek, bool sync);
void cssAnimationFinishNotification(PrCssAnimation* animation);
PrStatus cssAnimationPlay(PrCssAnimation* animation, bool autoRewind);
PrStatus cssAnimationPause(PrCssAnimation* animation);
void cssAnimationCancel(PrCssAnimation* animation);
PrStatus cssAnimationSilentlySetCurrentTime(PrCssAnimation* animation, double time);

// Aligns the start time of the animation to its attachment range, if it is to, while its timeline is active
// (web-animations-2/#auto-aligning-start-time).
void cssAnimationAutoAlign(PrCssAnimation* animation);

// Runs the animation's pending task at `readyTime` on its timeline (web-animations-1/#pending-play-task).
void cssAnimationRunPendingTask(PrCssAnimation* animation, double readyTime);

// Returns the time on the animation's timeline at which its pending task is ready to run in a frame at `time` on the
// document's timeline: the time of its progress-based timeline, or else `time` on its own.
double cssAnimationReadyTime(const PrCssAnimation* animation, double time);

// Queues an AnimationPlaybackEvent of the animation, if a window dispatches the document's events.
void cssAnimationQueuePlaybackEvent(PrCssAnimation* animation, PrStringView type, double currentTime, double scheduled);

// Returns true if `a` comes before `b` in composite order (web-animations-1/#animation-composite-order): transitions,
// then CSS animations, then the rest, each in the order that their classes define.
bool cssAnimationBefore(const PrCssAnimation* animation, const PrCssAnimation* other);

} // namespace pr_impl

// C opaque types
struct PrCssTimeline : pr_impl::CssTimeline {};
struct PrCssKeyframeList : pr_impl::CssKeyframeList {};
struct PrCssKeyframeEffect : pr_impl::CssKeyframeEffect {};
struct PrCssAnimation : pr_impl::CssAnimation {};

PR_ASSUME_NONNULL_END
