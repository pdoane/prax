// Form submission: the submission of a form from one of its submit buttons or from script, and the navigation that it
// plans
//
// html - https://html.spec.whatwg.org/multipage/form-control-infrastructure.html#form-submission-2

#pragma once

#include "pr/dom.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Submits the form `form` from `submitter`, the form itself or one of its submit buttons (html/#concept-form-submit). A
// submission from the form's submit() method fires no submit event. The submission plans a navigation of the browsing
// context that the form's target chooses, which replaces the navigation that the form planned before, or closes the
// form's dialog for the dialog method.
void htmlFormSubmit(PrDomElement* form, PrDomElement* submitter, bool fromSubmitMethod);

// Return true if the element is a button element, which has activation behavior (html/#the-button-element), and run it:
// a submit button submits its form owner from itself. A disabled button does nothing.
bool htmlButtonActivates(const PrDomElement* element);
void htmlButtonActivate(PrDomElement* button);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
