// How a presentation runs a document's animations: it starts and cancels the CSS animations and transitions that its
// styles name, computes the keyframes of the effects that target what it styles, applies their values over each
// target's base style in the animation and transition origins (css-cascade-5/#cascade-origin-animation), hands the
// composited effects to its compositor, and moves the document's timeline as its window updates the rendering.
//
// css-transitions-1 - https://drafts.csswg.org/css-transitions-1/
// css-transitions-2 - https://drafts.csswg.org/css-transitions-2/
// css-animations-1 - https://drafts.csswg.org/css-animations-1/
// css-animations-2 - https://drafts.csswg.org/css-animations-2/
// web-animations-1 - https://drafts.csswg.org/web-animations-1/
//
// A target is an element or a pseudo-element that the presentation generates (CssPresentationPseudo), which animates as
// an element does. The CSS events of a pseudo-element's animations go to its originating element, and name the
// pseudo-element (css-transitions-1/#interface-transitionevent).

#pragma once

#include "pr/css_presentation.h"
#include "pr/dom.h"
#include "pr/layout_animation.h"
#include "pr/raw_array.h"

#include "css/src/css_animations.h"
#include "css/src/css_style.h"
#include "css/src/css_will_change.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The context that a target's keyframes compute relative to. A pseudo-element's parent style is the style of what
// originates it.
struct CssAnimateContext {
    const CssComputedStyle* PR_NULLABLE parent;
    CssFontBases rootFont;          // font bases of the root element, which root-relative lengths are relative to
    CssViewport viewport;
};

// Stops the target's CSS animations if it renders nothing: its base style displays nothing, and no transition of
// display carries it there any more (css-animations-1/#animations). A presentation calls this as it presents a target
// whose transitions it has decided, since the end of such a transition stops the target's rendering without a restyle.
void cssAnimateStopUnrendered(PrCssPresentation* presentation, const PrDomNode* target, const CssComputedStyle* base);

// Starts, changes and cancels the target's transitions and CSS animations as its base style changes from `oldBase` to
// `base` (css-transitions-1/#starting, css-animations-1/#animations), and computes the keyframes of every effect that
// targets it. `old` is how `oldBase` presented with its animations. The old styles are null for a target styled for the
// first time, which starts no transition. Colors resolve in `environment`, as they do where the target's box presents
// them.
void cssAnimateRestyled(PrCssPresentation* presentation, const PrDomNode* target,
    const CssComputedStyle* PR_NULLABLE oldBase, const CssComputedStyle* PR_NULLABLE old, const CssComputedStyle* base,
    const CssAnimateContext& context, const CssColorEnvironment& environment);

// Returns the target's base style `base` as the cascade computes it with what the target's effects at the document's
// time give the values that the cascade reads, with one reference that the caller holds: the values of its custom
// properties, which feed the values that refer to them (CssCascadeInput::customAnimations), those of the properties
// that it reads as it computes the others (CssCascadeInput::animations), and, if the top layer holds the target where
// it can render there (`layered`), its overlay, which only a transition overrides and which decides whether it is
// rendered there (CssCascadeInput::topLayer). The style computes again from `input`, the input that `base` cascaded
// from, which may name what the target matched last. Returns `base` itself if the effects change none of those. The
// keyframes that substitute custom properties compute again for those of the result, and those relative to the target's
// font for its font and line height. The target keeps the result, which cssAnimateCascadeStyle returns, until the next
// call.
const CssComputedStyle* cssAnimateCascade(PrCssPresentation* presentation, const PrDomNode* target,
    const CssComputedStyle* base, const CssCascadeInput& input, bool layered, const CssAnimateContext& context);

// Returns true if an effect of the target animates a value that the cascade reads, and so the target's style takes
// cssAnimateCascade: a custom property, or keyframes that refer to one, a property that the cascade reads
// (cssCascadeReads), or, if the top layer holds the target (`layered`), a transition of its overlay. So does a target
// whose keyframes are relative to a font or line height other than those of `base`, its base style. Otherwise the
// target's base style stands, and the target forgets the style that cssAnimateCascade last returned.
bool cssAnimateInvolvesCascade(PrCssPresentation* presentation, const PrDomNode* target, const CssComputedStyle* base,
    bool layered);

// Returns the style that cssAnimateCascade last returned for the target, if its effects changed what the cascade reads,
// or null.
const CssComputedStyle* PR_NULLABLE cssAnimateCascadeStyle(const PrCssPresentation* presentation, const PrDomNode* target);

// Restyles the targets of the composited effects, which the presentation's styles take in or leave out
// (PrCssPresentation::compositing) as it stops or starts compositing.
void cssAnimateCompositingChanged(PrCssPresentation* presentation);

// Returns the target's style with its effects at the document's time applied over `base`, with one reference that the
// caller holds, but for the values of the properties that the cascade reads (cssCascadeReads), which cssAnimateCascade
// gives `base`. Returns `base` itself if no effect applies. The composited effects apply only if `composited` is true
// or the presentation composites none, because otherwise a compositor runs them and the target's box keeps its base
// effects. Colors that interpolate resolve in `environment`, so that a color for a display's headroom keeps its range.
const CssComputedStyle* cssAnimateApply(PrCssPresentation* presentation, const PrDomNode* target,
    const CssComputedStyle* base, bool composited, const CssColorEnvironment& environment);

// What the effects of a target require of its box while they are current or in effect (web-animations-1/#current,
// web-animations-1/#in-effect), and while a scroll alone can bring a composited effect back into effect.
struct CssAnimateSideEffects {
    // True if the compositor runs one of the effects, which makes the box a layer. A composited effect on a
    // progress-based timeline keeps the layer while its animation plays or finished, current or not, so that the
    // compositor shows it from its track wherever it scrolls, and the box stacks the same at every offset.
    bool layer;

    // The effects that will-change would request for the properties that the effects animate
    // (web-animations-1/#side-effects-section).
    CssWillChangeFlags will;
};

// Returns what the target's effects require of its box (CssAnimateSideEffects).
CssAnimateSideEffects cssAnimateSideEffects(const PrCssPresentation* presentation, const PrDomNode* target);

// Return the layout node that presents a target, and the style of the target without its animations.
typedef PrLayoutNode (*AnimationNodeFn)(const PrCssPresentation* presentation, const PrDomNode* target);
typedef const CssComputedStyle* PR_NULLABLE (*AnimationBaseFn)(const PrCssPresentation* presentation, const PrDomNode* target);

// Writes to `out` the scroll containers whose offsets drive an effect that no track plays (cssAnimateTracks): the
// containers of the progress-based timelines of the animations that play or finished, whose effects the cascade
// computes, as `layoutNode` gives the targets that a compositor shows composited effects on. A container is the layout
// node of an element, or kPrLayoutNodeNone for the viewport, once each, in order.
void cssAnimateDependentScrolls(PrCssPresentation* presentation, AnimationNodeFn layoutNode, RawArray<PrLayoutNode>* out);

// Makes a track of each composited effect on the box of its target's layout node, which `layoutNode` gives. Each value
// is computed against the target's base style, which `baseOf` gives. Returns the tracks, which stay valid until the
// next call.
const RawArray<PrLayoutTrack>& cssAnimateTracks(PrCssPresentation* presentation, AnimationNodeFn layoutNode,
    AnimationBaseFn baseOf);

// Returns true if an effect that an animation plays targets the target.
bool cssAnimateHas(const PrCssPresentation* presentation, const PrDomNode* target);

// Returns true if the element declares named timelines or timeline scopes, which its restyle updates as its style stops
// declaring them.
bool cssAnimateDeclaresTimelines(const PrCssPresentation* presentation, const PrDomElement* element);

// Cancels the presentation's CSS animations and transitions of the target, whose styles no longer run them, as the
// target leaves the presentation.
void cssAnimateForget(PrCssPresentation* presentation, const PrDomNode* target);

// Finds again the timelines of the CSS animations that name one, if a declaration of a named timeline changed since
// they last did, once the presentation has styled every element that may declare it
// (scroll-animations-1/#timeline-scoping). Returns true if an animation took another timeline, whose target the
// presentation styles again.
bool cssAnimateResolveTimelines(PrCssPresentation* presentation);

// Makes the document's timeline active, as the presentation attaches, or cancels the CSS animations and transitions
// that the presentation runs and empties the document's list as it detaches.
void cssAnimateAttach(PrCssPresentation* presentation);
void cssAnimateDetach(PrCssPresentation* presentation);

// Moves the document's timeline to `time`, which is a frame's, and its progress-based timelines to what the last layout
// gives them, and marks the targets whose effects show something different. Aligns the start times of the animations on
// progress-based timelines, updates their finished state, removes the animations that others replace, and queues the
// events of the CSS animations and transitions (web-animations-1/#update-animations-and-send-events).
void cssAnimateUpdate(PrCssPresentation* presentation, double time);

// Brings the animations up to date with the frame's layout, which is current, before the frame records: samples the
// document's stale timelines (scroll-animations-1/#stale-timelines), those made, or whose source changed, since they
// were last sampled, and those whose named ranges the layout changed, the first time the frame settles; then makes
// ready the pending animations whose timelines are active, whose pending tasks run at the frame's time
// (web-animations-1/#ready), so that the frame shows them as they now play. Returns true if an animation marked its
// target, which is then styled and laid out again in the frame (scroll-animations-1/#event-loop).
bool cssAnimateSettle(PrCssPresentation* presentation);

// Has the next settle sample the stale timelines again, as a new frame does, for pages that come from that layout
// alone.
void cssAnimateSampleStaleAgain(PrCssPresentation* presentation);

// Queues the cancel event of a CSS animation or transition that is canceled before its effect ends
// (css-animations-2/#events, css-transitions-2/#transition-events).
void cssAnimateQueueCancelEvent(PrCssAnimation* animation);

// Returns the events that wait for dispatch, in the order to dispatch them, and leaves the queue empty.
RawArray<CssAnimateEvent> cssAnimateTakeEvents(PrDomDocument* document);

// Releases what an event holds.
void cssAnimateEventReset(CssAnimateEvent* event);

// Returns true if an animation has an event, or a change of its effect, still to come as time moves on.
bool cssAnimateHaveEventsAhead(PrDomDocument* document);

// Returns the time on the document's timeline, after its current time, at which the next event of an animation is due.
// Returns the current time if an event is due now, and -1 if no event is ahead. Until that time, the passage of time
// changes only the styles that the effects animate.
double cssAnimateNextEventTime(PrDomDocument* document);

// Returns true if an effect changes as the document's time advances.
bool cssAnimateIsAnimating(PrDomDocument* document);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
