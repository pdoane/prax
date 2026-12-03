// Browsing contexts and their groups, and opener policies (html_browsing_context.h).

#include "html/src/html_browsing_context.h"

#include "pr/alloc.h"
#include "pr/memory.h"
#include "pr/structured_field.h"

#include "html/src/html_page.h"

namespace pr_impl {

namespace {

void groupRelease(HtmlBrowsingContextGroup* PR_NULLABLE group) {
    if (group == nullptr || --group->references != 0)
        return;
    group->contexts.reset();
    prMemoryFree(group);
}

// Takes the context out of its group, which it then no longer holds.
void leaveGroup(HtmlBrowsingContext* context) {
    HtmlBrowsingContextGroup* group = context->group;
    if (group == nullptr)
        return;
    for (uint32_t i = 0; i < group->contexts.count; ++i) {
        if (group->contexts.data[i] == context) {
            group->contexts.erase(i);
            break;
        }
    }
    context->group = nullptr;
    groupRelease(group);
}

// html/#matching-coop
bool policiesMatch(HtmlOpenerPolicy documentPolicy, PrStringView documentOrigin, HtmlOpenerPolicy responsePolicy,
        PrStringView responseOrigin) {
    if (documentPolicy == HtmlOpenerPolicy_UnsafeNone && responsePolicy == HtmlOpenerPolicy_UnsafeNone)
        return true;
    if (documentPolicy == HtmlOpenerPolicy_UnsafeNone || responsePolicy == HtmlOpenerPolicy_UnsafeNone)
        return false;
    return documentPolicy == responsePolicy && htmlOriginIsSame(documentOrigin, responseOrigin);
}

} // namespace

HtmlBrowsingContext* htmlBrowsingContextCreate(PrHtmlPage* page, HtmlBrowsingContextKind kind,
        HtmlBrowsingContextGroup* PR_NULLABLE group) {
    HtmlBrowsingContext* context = allocZeroed<HtmlBrowsingContext>();
    context->references = 1;
    context->page = page;
    context->topLevel = kind == HtmlBrowsingContextKind_TopLevel;
    if (context->topLevel) {
        if (group == nullptr)
            group = allocZeroed<HtmlBrowsingContextGroup>();
        ++group->references;
        group->contexts.push(context);
        context->group = group;
    }
    return context;
}

void htmlBrowsingContextRetain(HtmlBrowsingContext* context) {
    ++context->references;
}

void htmlBrowsingContextRelease(HtmlBrowsingContext* PR_NULLABLE context) {
    if (context == nullptr || --context->references != 0)
        return;
    leaveGroup(context);
    htmlBrowsingContextRelease(context->opener);
    htmlBrowsingContextRelease(context->permittedNavigator);
    prMemoryFree(context);
}

void htmlBrowsingContextDiscard(HtmlBrowsingContext* context) {
    context->page = nullptr;
    leaveGroup(context);
    // Two contexts can be each other's openers, as when each reaches the other by name (htmlPageOpen). Releasing the
    // references here breaks such a cycle once either page goes.
    htmlBrowsingContextRelease(context->opener);
    context->opener = nullptr;
    htmlBrowsingContextRelease(context->permittedNavigator);
    context->permittedNavigator = nullptr;
}

bool htmlBrowsingContextIsFamiliar(const PrHtmlWindow* from, const PrHtmlWindow* to) {
    if (htmlWindowIsSameOrigin(from, to))
        return true;
    if (htmlTopWindow(from)->context == to->context)
        return true;
    // An ancestor of `to` whose document has the origin of `from`'s, which includes `from` being an ancestor of `to`.
    for (const PrHtmlWindow* at = to->parent; at != nullptr; at = at->parent) {
        if (htmlWindowIsSameOrigin(from, at))
            return true;
    }
    const HtmlBrowsingContext* target = to->context;
    if (target->auxiliary && target->opener != nullptr && target->opener->window != nullptr)
        return htmlBrowsingContextIsFamiliar(from, target->opener->window);
    return false;
}

HtmlOpenerPolicy htmlOpenerPolicyParse(PrStringView header, PrFetchEmbedderPolicy embedderPolicy, bool secure) {
    if (header.data == nullptr || !secure)
        return HtmlOpenerPolicy_UnsafeNone;
    PrStructuredField* field = nullptr;
    if (prStructuredFieldCreate(header, PrStructuredFieldKind_Item, &field) != PrStatus_Ok)
        return HtmlOpenerPolicy_UnsafeNone;
    const PrStructuredFieldBareItem& value = prStructuredFieldItem(field)->value;
    HtmlOpenerPolicy policy = HtmlOpenerPolicy_UnsafeNone;
    if (value.type == PrStructuredFieldBareItemType_Token) {
        bool isolated = prFetchEmbedderPolicyIsolates(embedderPolicy);
        if (value.text == "same-origin")
            policy = isolated ? HtmlOpenerPolicy_SameOriginPlusCoep : HtmlOpenerPolicy_SameOrigin;
        else if (value.text == "same-origin-allow-popups")
            policy = HtmlOpenerPolicy_SameOriginAllowPopups;
        else if (value.text == "noopener-allow-popups")
            policy = HtmlOpenerPolicy_NoopenerAllowPopups;
    }
    prStructuredFieldDestroy(field);
    return policy;
}

PrFetchEmbedderPolicy htmlEmbedderPolicyParse(PrStringView header, bool secure) {
    if (header.data == nullptr || !secure)
        return PrFetchEmbedderPolicy_UnsafeNone;
    PrStructuredField* field = nullptr;
    if (prStructuredFieldCreate(header, PrStructuredFieldKind_Item, &field) != PrStatus_Ok)
        return PrFetchEmbedderPolicy_UnsafeNone;
    const PrStructuredFieldBareItem& value = prStructuredFieldItem(field)->value;
    PrFetchEmbedderPolicy policy = PrFetchEmbedderPolicy_UnsafeNone;
    if (value.type == PrStructuredFieldBareItemType_Token) {
        if (value.text == "require-corp")
            policy = PrFetchEmbedderPolicy_RequireCorp;
        else if (value.text == "credentialless")
            policy = PrFetchEmbedderPolicy_Credentialless;
    }
    prStructuredFieldDestroy(field);
    return policy;
}

PrFetchEmbedderPolicy htmlDocumentEmbedderPolicy(const PrUrl* url, PrStringView header,
        PrFetchEmbedderPolicy initiatorPolicy, PrFetchEmbedderPolicy parentPolicy, bool secure) {
    PrStringView scheme = prUrlScheme(url);
    if (scheme == "about" && prUrlPath(url) == "srcdoc" && prUrlQuery(url).data == nullptr)
        return parentPolicy;
    if (prFetchSchemeIsLocal(scheme))
        return initiatorPolicy;
    return htmlEmbedderPolicyParse(header, secure);
}

bool htmlOpenerPolicySwitches(bool initialBlank, PrStringView activeOrigin, HtmlOpenerPolicy activePolicy,
        PrStringView responseOrigin, HtmlOpenerPolicy responsePolicy) {
    if (initialBlank) {
        // html/#check-browsing-context-group-switch-coop-value-popup
        if (responsePolicy == HtmlOpenerPolicy_NoopenerAllowPopups)
            return true;
        bool allowsPopups = activePolicy == HtmlOpenerPolicy_SameOriginAllowPopups ||
            activePolicy == HtmlOpenerPolicy_NoopenerAllowPopups;
        if (allowsPopups && responsePolicy == HtmlOpenerPolicy_UnsafeNone)
            return false;
    }
    return !policiesMatch(activePolicy, activeOrigin, responsePolicy, responseOrigin);
}

} // namespace pr_impl
