// Browsing contexts and their groups (html/#browsing-context, html/#browsing-context-group). A browsing context is the
// state that a page's successive windows share, and scripts hold it as a WindowProxy.
//
// A page shows one browsing context at a time. If a response's opener policy requires a browsing context group switch,
// the navigation gives the page a new context in a new group and discards the old context. Objects that held the old
// context see it closed (html/#browsing-context-group-switches-due-to-cross-origin-opener-policy). Every top-level
// context belongs to a group, and a target name can reach any context in its group
// (html/#find-a-navigable-by-target-name). A context that a script or a hyperlink opens with an opener joins its
// opener's group (html/#creating-a-new-auxiliary-browsing-context).
//
// html - https://html.spec.whatwg.org/multipage/document-sequences.html
// html - https://html.spec.whatwg.org/multipage/browsers.html#cross-origin-opener-policies

#pragma once

#include "pr/html.h"
#include "pr/raw_array.h"
#include "pr/string_view.h"
#include "pr/url.h"

#include "html/src/html_window.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct HtmlBrowsingContextGroup;

// A browsing context. It points to the window of its active document without a reference, and the window clears that
// pointer when it is freed. Its page, its windows and the WindowProxy objects that present it each hold a reference. It
// holds references to its opener, its permitted navigator and its group until it is discarded, so that references
// between contexts never outlive the pages that show them. It is used only on its agent's thread.
struct HtmlBrowsingContext {
    uint32_t references;
    PrHtmlPage* PR_NULLABLE page;                // the page that shows it, or null once it is discarded
    PrHtmlWindow* PR_NULLABLE window;            // the window of its active document, or its last one, or null
    HtmlBrowsingContext* PR_NULLABLE opener;     // html/#opener-browsing-context, held, or null
    HtmlBrowsingContextGroup* PR_NULLABLE group; // the group of a top-level context, held until it is discarded

    // The context of the sandboxed document that opened this one, which may navigate it although its sandbox forbids
    // navigation (html/#one-permitted-sandboxed-navigator). Held, or null.
    HtmlBrowsingContext* PR_NULLABLE permittedNavigator;

    HtmlSandboxFlags popupSandbox;  // html/#popup-sandboxing-flag-set
    bool topLevel;
    bool popup;                     // html/#is-popup
    bool auxiliary;                 // html/#is-auxiliary
    bool createdByWebContent;       // html/#is-created-by-web-content
    bool closing;                   // html/#is-closing
};

// A browsing context group: its top-level contexts, in the order in which they joined, without references to them. Each
// context holds a reference to its group.
struct HtmlBrowsingContextGroup {
    uint32_t references;
    RawArray<HtmlBrowsingContext*> contexts;
    bool crossOriginIsolated;   // its cross-origin isolation mode (html/#bcg-cross-origin-isolation) is concrete
};

// Where a browsing context stands in its tree.
enum {
    HtmlBrowsingContextKind_TopLevel,   // the context of a top-level traversable, which belongs to a group
    HtmlBrowsingContextKind_Nested,     // the context of a child navigable
};
typedef uint8_t HtmlBrowsingContextKind;

// Creates a context that `page` shows, with one reference. A top-level context joins `group`, or a new group if `group`
// is null.
HtmlBrowsingContext* htmlBrowsingContextCreate(PrHtmlPage* page, HtmlBrowsingContextKind kind,
    HtmlBrowsingContextGroup* PR_NULLABLE group);
void htmlBrowsingContextRetain(HtmlBrowsingContext* context);
void htmlBrowsingContextRelease(HtmlBrowsingContext* PR_NULLABLE context);

// Discards the context (html/#a-browsing-context-is-discarded): its page no longer shows it, it leaves its group, so
// target names no longer reach it, and it releases its opener and its permitted navigator.
void htmlBrowsingContextDiscard(HtmlBrowsingContext* context);

// Returns true if the browsing context of `from` is familiar with that of `to` (html/#familiar-with), judged by their
// active windows.
bool htmlBrowsingContextIsFamiliar(const PrHtmlWindow* from, const PrHtmlWindow* to);

// Returns the opener policy that a response's Cross-Origin-Opener-Policy header gives a document with the embedder
// policy `embedderPolicy` (html/#obtain-coop). The result is unsafe-none unless `secure`, which is true if the
// document's environment is a secure context, and the header is a valid token. A same-origin header with an embedder
// policy that is compatible with cross-origin isolation gives same-origin-plus-COEP.
HtmlOpenerPolicy htmlOpenerPolicyParse(PrStringView header, PrFetchEmbedderPolicy embedderPolicy, bool secure);

// Returns the embedder policy that a response's Cross-Origin-Embedder-Policy header gives a document or worker
// (html/#obtain-an-embedder-policy). The result is unsafe-none unless `secure`, which is true if the environment is a
// secure context, and the header is a token that names a policy.
PrFetchEmbedderPolicy htmlEmbedderPolicyParse(PrStringView header, bool secure);

// Returns the embedder policy of a document at `url` whose response's Cross-Origin-Embedder-Policy is `header`
// (html/#determining-navigation-params-policy-container). A document at about:srcdoc takes `parentPolicy`, the policy
// of its container's document. A document at any other URL of a local scheme (fetch/#local-scheme) takes
// `initiatorPolicy`, the policy of the document that started its navigation. Any other document takes the header's
// policy (htmlEmbedderPolicyParse), if `secure`.
PrFetchEmbedderPolicy htmlDocumentEmbedderPolicy(const PrUrl* url, PrStringView header,
    PrFetchEmbedderPolicy initiatorPolicy, PrFetchEmbedderPolicy parentPolicy, bool secure);

// Returns true if a navigation from a document of `activeOrigin` with the policy `activePolicy` to a response of
// `responseOrigin` with `responsePolicy` needs a browsing context group switch
// (html/#check-browsing-context-group-switch-coop-value). `initialBlank` is true if the active document is its
// context's initial about:blank. Opaque origins are compared by their serialization, so two of them never match.
bool htmlOpenerPolicySwitches(bool initialBlank, PrStringView activeOrigin, HtmlOpenerPolicy activePolicy,
    PrStringView responseOrigin, HtmlOpenerPolicy responsePolicy);

} // namespace pr_impl

// C opaque types
struct PrHtmlBrowsingContext : pr_impl::HtmlBrowsingContext {};

PR_ASSUME_NONNULL_END
