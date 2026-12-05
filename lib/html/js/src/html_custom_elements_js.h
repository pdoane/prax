// Custom elements in lib/js: CustomElementRegistry, the HTML element constructor, ElementInternals and CustomStateSet,
// over the window's registry (pr/html_custom_elements.h), whose host the realm is.

#pragma once

#include "pr/html.h"
#include "pr/js.h"

#include "html/js/src/html_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// HTMLElement's constructor (html/#html-element-constructors), whose context is the realm.
bool htmlJsElementConstruct(void* PR_NULLABLE context, PrJsCall* call);

// Defines CustomElementRegistry, ElementInternals and CustomStateSet, Window's customElements and HTMLElement's
// attachInternals() in the realm, which defines HTMLElement first, and makes the realm the host of its window's
// registry.
void htmlJsDefineCustomElements(HtmlJsRealm* realm, PrHtmlWindow* window);

// Gives the realm the [CEReactions] of every member (html/#cereactions): around each call of its host functions, a
// queue on its agent's custom element reactions stack, whose reactions run when the call returns.
void htmlJsRealmRunReactions(HtmlJsRealm* realm, PrDomAgent* agent);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
