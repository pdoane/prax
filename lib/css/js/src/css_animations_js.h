// Web Animations and the events of CSS animations and transitions in lib/js: AnimationTimeline, DocumentTimeline,
// AnimationEffect, KeyframeEffect, Animation, CSSAnimation, CSSTransition, AnimationPlaybackEvent, TransitionEvent and
// AnimationEvent, and the Animatable and DocumentOrShadowRoot members.
//
// web-animations-1 - https://drafts.csswg.org/web-animations-1/
// web-animations-2 - https://drafts.csswg.org/web-animations-2/
// css-animations-1 - https://drafts.csswg.org/css-animations-1/
// css-transitions-1 - https://drafts.csswg.org/css-transitions-1/

#pragma once

#include "css/js/src/css_js_internal.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines the interfaces of animations in the binding's realm, and the members that elements, documents and shadow
// roots gain.
void cssJsDefineAnimations(PrCssJs* binding);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
