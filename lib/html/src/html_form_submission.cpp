// Form submission: the submission of a form from one of its submit buttons or from script, and the navigation that it
// plans
//
// html - https://html.spec.whatwg.org/multipage/form-control-infrastructure.html#form-submission-2

#include "html/src/html_form_submission.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/charset.h"
#include "pr/html.h"
#include "pr/html_forms.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/url.h"
#include "pr/url_percent.h"

#include "dom/src/dom_attribute.h"
#include "dom/src/dom_control.h"
#include "dom/src/dom_element_state.h"
#include "dom/src/dom_event.h"
#include "dom/src/dom_node.h"
#include "html/src/html_forms.h"
#include "html/src/html_interface.h"
#include "html/src/html_link.h"
#include "html/src/html_page.h"
#include "html/src/html_window.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {
namespace {

// The states of a form's method attribute and of a submit button's formmethod attribute (html/#attr-fs-method).
enum {
    FormMethod_Get,
    FormMethod_Post,
    FormMethod_Dialog,
};
typedef uint8_t FormMethod;

// The states of a form's enctype attribute and of a submit button's formenctype attribute (html/#attr-fs-enctype).
enum {
    FormEnctype_Urlencoded,
    FormEnctype_Multipart,
    FormEnctype_TextPlain,
};
typedef uint8_t FormEnctype;

// Returns the state of a method attribute's value, which is GET for a missing or invalid value.
FormMethod methodOf(PrStringView value) {
    if (prAsciiEqualsFold(value, "post"))
        return FormMethod_Post;
    if (prAsciiEqualsFold(value, "dialog"))
        return FormMethod_Dialog;
    return FormMethod_Get;
}

// Returns true if an input of `type` blocks implicit submission (html/#implicit-submission).
bool blocksSubmission(PrDomInputType type) {
    switch (type) {
        case PrDomInputType_Text:
        case PrDomInputType_Search:
        case PrDomInputType_Tel:
        case PrDomInputType_Url:
        case PrDomInputType_Email:
        case PrDomInputType_Password:
        case PrDomInputType_Date:
        case PrDomInputType_Month:
        case PrDomInputType_Week:
        case PrDomInputType_Time:
        case PrDomInputType_DatetimeLocal:
        case PrDomInputType_Number: return true;
        default: return false;
    }
}

// Returns the state of an enctype attribute's value, which is application/x-www-form-urlencoded for a missing or
// invalid value.
FormEnctype enctypeOf(PrStringView value) {
    if (prAsciiEqualsFold(value, "multipart/form-data"))
        return FormEnctype_Multipart;
    if (prAsciiEqualsFold(value, "text/plain"))
        return FormEnctype_TextPlain;
    return FormEnctype_Urlencoded;
}

// Returns the value of the submitter's attribute `override` if the submitter is a submit button that has it, or else
// the form's attribute `attribute` (html/#form-submission-attributes), or the null view if neither has one.
PrStringView submissionAttribute(const PrDomElement* form, const PrDomElement* submitter, PrStringView override,
        PrStringView attribute) {
    if (submitter != form) {
        PrStringView value = domAttributeValue(submitter, override);
        if (value.data != nullptr)
            return value;
    }
    return domAttributeValue(form, attribute);
}

// Returns the window whose document is the element's, if that document is fully active (html/#fully-active).
PrHtmlWindow* PR_NULLABLE activeWindowOf(const PrDomElement* element) {
    PrHtmlPage* page = htmlDocumentPage(element->document);
    if (page == nullptr || page->window->document != element->document || !htmlWindowIsFullyActive(page->window))
        return nullptr;
    return page->window;
}

// Returns true if the form cannot navigate (html/#cannot-navigate): it is not connected, or its document is not fully
// active.
bool cannotNavigate(const PrDomElement* form) {
    return !domIsConnected(form) || activeWindowOf(form) == nullptr;
}

// Returns the charset that the form submits in (html/#picking-an-encoding-for-the-form): the first of its
// accept-charset attribute's labels that names one, or else its document's.
PrCharset pickEncoding(const PrDomElement* form) {
    PrStringView labels = domAttributeValue(form, "accept-charset");
    for (size_t at = 0; at < labels.size;) {
        while (at < labels.size && prAsciiIsSpace(labels.data[at]))
            ++at;
        size_t end = at;
        while (end < labels.size && !prAsciiIsSpace(labels.data[end]))
            ++end;
        PrCharset charset = prCharsetFromLabel(prStringSlice(labels, at, end - at));
        if (charset != PrCharset_None)
            return prCharsetOutput(charset);
        at = end;
    }
    return prCharsetOutput(form->document->charset);
}

// Appends `text` with each line break, a CR or an LF alone or a CRLF, as a CRLF
// (html/#converting-an-entry-list-to-a-list-of-name-value-pairs).
void appendNormalizedBreaks(PrTextBuffer* out, PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        char c = text.data[i];
        if (c != '\r' && c != '\n') {
            prTextBufferAppendChar(out, c);
            continue;
        }
        prTextBufferAppend(out, "\r\n");
        if (c == '\r' && i + 1 < text.size && text.data[i + 1] == '\n')
            ++i;
    }
}

// Returns the entry list as a list of name-value pairs (html/#converting-an-entry-list-to-a-list-of-name-value-pairs),
// in a list that the caller destroys.
PrUrlSearchParams* pairsOf(const DomEntryList* list) {
    PrUrlSearchParams* pairs = prUrlSearchParamsCreate();
    PrTextBuffer name = {};
    PrTextBuffer value = {};
    for (const DomEntry& entry : list->entries) {
        prTextBufferClear(&name);
        prTextBufferClear(&value);
        appendNormalizedBreaks(&name, prRawStringView(&entry.name));
        appendNormalizedBreaks(&value, prRawStringView(&entry.value));
        prUrlSearchParamsAppend(pairs, prTextBufferView(&name), prTextBufferView(&value));
    }
    prTextBufferReset(&name);
    prTextBufferReset(&value);
    return pairs;
}

// Returns the pairs encoded as text/plain (html/#text/plain-encoding-algorithm) in `charset`.
PrRawString encodeTextPlain(const PrUrlSearchParams* pairs, PrCharset charset) {
    PrTextBuffer text = {};
    for (uint32_t i = 0; i < prUrlSearchParamsSize(pairs); ++i) {
        prTextBufferAppend(&text, prUrlSearchParamsNameAt(pairs, i));
        prTextBufferAppendChar(&text, '=');
        prTextBufferAppend(&text, prUrlSearchParamsValueAt(pairs, i));
        prTextBufferAppend(&text, "\r\n");
    }
    PrTextBuffer encoded = {};
    htmlAppendEncoded(&encoded, prTextBufferView(&text), charset);
    prTextBufferReset(&text);
    return prTextBufferTake(&encoded);
}

// A navigation that a form's submission planned (html/#plan-to-navigate), which runs in a task of the form's document
// if it is still the form's planned navigation then (html/#planned-navigation). It takes an id from the page of the
// browsing context that it navigates too, and does not run if a navigation of that context started since: a link that
// the click follows after its listener submitted a form supersedes the plan.
struct PlannedNavigation {
    PrDomElement* form;                 // held
    PrHtmlWindow* source;               // the window of the form's document, held
    PrHtmlWindow* target;               // the window of the browsing context that the form's target chose, held
    PrUrl* url;
    HtmlPostResource* PR_NULLABLE post;
    PrHtmlHistoryHandling handling;
    PrFetchReferrerPolicy referrerPolicy;
    uint32_t id;                        // the plan's number among the form's
    uint32_t navigation;                // the plan's id among its browsing context's navigations
};

void dropPlanned(void* data) {
    PlannedNavigation* planned = static_cast<PlannedNavigation*>(data);
    prUrlDestroy(planned->url);
    htmlPostResourceDestroy(planned->post);
    domEventTargetRelease(planned->target);
    domEventTargetRelease(planned->source);
    domNodeRelease(planned->form);
    prMemoryFree(planned);
}

void runPlanned(void* data) {
    PlannedNavigation* planned = static_cast<PlannedNavigation*>(data);
    DomForm* record = domFormFromElement(planned->form);
    PrHtmlPage* page = htmlDocumentPage(planned->target->document);
    bool current = record->plannedNavigation == planned->id;
    if (current)
        record->plannedNavigation = 0;
    if (current && page != nullptr && page->window == planned->target && page->navigations == planned->navigation) {
        PrUrl* url = planned->url;
        planned->url = nullptr;
        htmlWindowNavigate(planned->target, planned->source, url, planned->handling, planned->referrerPolicy,
            planned->post);
    }
    dropPlanned(planned);
}

// The navigation that a submission makes, once its URL and its POST resource are known.
struct Submission {
    PrDomElement* form;
    PrHtmlWindow* source;
    PrHtmlWindow* target;
    PrHtmlHistoryHandling handling;
};

// Plans to navigate to `url`, which the call takes, with `post` (html/#plan-to-navigate). The plan replaces the
// navigation that the form planned before, which no longer runs.
void planToNavigate(const Submission& submission, PrUrl* url, const HtmlPostResource* PR_NULLABLE post) {
    PrFetchReferrerPolicy referrerPolicy = PrFetchReferrerPolicy_Default;
    if (htmlRelHolds(submission.form, "noreferrer"))
        referrerPolicy = PrFetchReferrerPolicy_NoReferrer;
    PrHtmlPage* page = htmlDocumentPage(submission.target->document);
    if (page == nullptr) {
        prUrlDestroy(url);
        return;
    }
    DomForm* record = domFormFromElement(submission.form);
    PlannedNavigation* planned = allocZeroed<PlannedNavigation>();
    planned->form = submission.form;
    domNodeRetain(planned->form);
    planned->source = submission.source;
    domEventTargetRetain(planned->source);
    planned->target = submission.target;
    domEventTargetRetain(planned->target);
    planned->url = url;
    planned->post = htmlPostResourceCopy(post);
    planned->handling = submission.handling;
    planned->referrerPolicy = referrerPolicy;
    planned->id = record->plannedNavigation = ++record->navigationsPlanned;
    planned->navigation = ++page->navigations;
    htmlWindowQueueTask(submission.source, runPlanned, planned, dropPlanned);
}

// Sets the URL's query to the urlencoded pairs and plans to navigate to it (html/#submit-mutate-action).
void mutateActionUrl(const Submission& submission, PrUrl* url, const PrUrlSearchParams* pairs, PrCharset charset) {
    PrRawString query = prUrlSearchParamsToString(pairs, charset);
    prUrlSetQuery(url, prRawStringView(&query));
    prRawStringReset(&query);
    planToNavigate(submission, url, nullptr);
}

// Plans to navigate to the URL with the entry list as the body of a POST in the form's enctype (html/#submit-body).
void submitAsEntityBody(const Submission& submission, PrUrl* url, const DomEntryList* list,
        const PrUrlSearchParams* pairs, FormEnctype enctype, PrCharset charset) {
    HtmlPostResource post{};
    switch (enctype) {
        case FormEnctype_Urlencoded:
            post.body = prUrlSearchParamsToString(pairs, charset);
            post.contentType = prRawStringCopy("application/x-www-form-urlencoded");
            break;
        case FormEnctype_Multipart:
            post.body = htmlFormEncodeMultipart(list, charset, &post.contentType);
            break;
        case FormEnctype_TextPlain:
            post.body = encodeTextPlain(pairs, charset);
            post.contentType = prRawStringCopy("text/plain");
            break;
    }
    planToNavigate(submission, url, &post);
    prRawStringReset(&post.body);
    prRawStringReset(&post.contentType);
}

// Plans to navigate to a mailto: URL whose query holds the pairs as its headers (html/#submit-mailto-headers).
void mailWithHeaders(const Submission& submission, PrUrl* url, const PrUrlSearchParams* pairs, PrCharset charset) {
    PrRawString headers = prUrlSearchParamsToString(pairs, charset);
    PrTextBuffer query = {};
    PrStringView text = prRawStringView(&headers);
    for (size_t i = 0; i < text.size; ++i) {
        if (text.data[i] == '+')
            prTextBufferAppend(&query, "%20");
        else
            prTextBufferAppendChar(&query, text.data[i]);
    }
    prRawStringReset(&headers);
    prUrlSetQuery(url, prTextBufferView(&query));
    prTextBufferReset(&query);
    planToNavigate(submission, url, nullptr);
}

// Plans to navigate to a mailto: URL whose query adds the pairs as its body (html/#submit-mailto-body).
void mailAsBody(const Submission& submission, PrUrl* url, const PrUrlSearchParams* pairs, FormEnctype enctype,
        PrCharset charset) {
    PrRawString body{};
    if (enctype == FormEnctype_TextPlain)
        body = encodeTextPlain(pairs, charset);
    else
        body = prUrlSearchParamsToString(pairs, charset);
    PrTextBuffer query = {};
    PrStringView current = prUrlQuery(url);
    prTextBufferAppend(&query, current.data != nullptr ? current : PrStringView{""});
    if (current.size != 0)
        prTextBufferAppendChar(&query, '&');
    prTextBufferAppend(&query, "body=");
    PrStringView text = prRawStringView(&body);
    size_t size = prUrlPercentEncode(text, PrUrlPercentEncodeSet_Path, nullptr, 0);
    uint32_t start = query.size;
    prTextBufferResize(&query, start + uint32_t(size));
    prUrlPercentEncode(text, PrUrlPercentEncodeSet_Path, query.data + start, size);
    prRawStringReset(&body);
    prUrlSetQuery(url, prTextBufferView(&query));
    prTextBufferReset(&query);
    planToNavigate(submission, url, nullptr);
}

// Fires submit at the form, with the submitter that is not the form itself (html/#concept-form-submit, firing
// submission events). Returns false if a listener canceled it.
bool fireSubmit(PrDomElement* form, PrDomElement* submitter) {
    PrDomEventInit init = prDomEventInitDefault();
    init.bubbles = true;
    init.cancelable = true;
    init.timeStamp = domDocumentNow(form->document);
    PrHtmlElement* button = submitter != form ? static_cast<PrHtmlElement*>(submitter) : nullptr;
    PrHtmlSubmitEvent* event = prHtmlSubmitEventCreate("submit", &init, button);
    event->trusted = true;
    bool proceeds = domEventDispatch(prDomNodeAsEventTarget(form), event);
    domEventRelease(event);
    return proceeds;
}

// Closes the form's nearest ancestor dialog with the submitter's value (html/#concept-form-submit, the dialog method).
void closeDialog(PrDomElement* form, const PrDomElement* submitter) {
    PrDomElement* dialog = nullptr;
    for (PrDomNode* at = form->parent; at != nullptr && dialog == nullptr; at = at->parent) {
        PrDomElement* element = domElementFromNode(at);
        if (domIsHtml(element, PrDomTag_Dialog))
            dialog = element;
    }
    if (dialog == nullptr)
        return;
    PrStringView result = PrStringView{nullptr, 0};
    if (submitter != form && domIsHtml(submitter, PrDomTag_Input) &&
            domElementInputType(submitter) == PrDomInputType_Image)
        result = "0,0";
    else if (submitter != form)
        result = domAttributeValue(submitter, "value");
    prHtmlDialogElementClose(static_cast<PrHtmlDialogElement*>(dialog), result);
}

} // namespace

void htmlFormSubmit(PrDomElement* form, PrDomElement* submitter, bool fromSubmitMethod) {
    if (cannotNavigate(form))
        return;
    DomForm* record = domFormFromElement(form);
    if (record->constructingEntryList)
        return;
    PrHtmlWindow* source = activeWindowOf(form);
    if ((source->sandbox & HtmlSandboxFlag_Forms) != 0)
        return;
    domNodeRetain(form);
    domNodeRetain(submitter);
    if (!fromSubmitMethod) {
        if (record->firingSubmissionEvents) {
            domNodeRelease(submitter);
            domNodeRelease(form);
            return;
        }
        record->firingSubmissionEvents = true;
        bool proceeds = fireSubmit(form, submitter);
        domFormFromElement(form)->firingSubmissionEvents = false;
        if (!proceeds || cannotNavigate(form)) {
            domNodeRelease(submitter);
            domNodeRelease(form);
            return;
        }
    }
    PrCharset charset = pickEncoding(form);
    PrHtmlElement* button = submitter != form ? static_cast<PrHtmlElement*>(submitter) : nullptr;
    DomEntryList* list = htmlFormEntryList(static_cast<PrHtmlFormElement*>(form), button, charset);
    source = activeWindowOf(form);
    if (list == nullptr || source == nullptr || !domIsConnected(form)) {
        domEntryListRelease(list);
        domNodeRelease(submitter);
        domNodeRelease(form);
        return;
    }
    FormMethod method = methodOf(submissionAttribute(form, submitter, "formmethod", "method"));
    if (method == FormMethod_Dialog) {
        closeDialog(form, submitter);
        domEntryListRelease(list);
        domNodeRelease(submitter);
        domNodeRelease(form);
        return;
    }
    // An action that is missing or empty is the document's URL (html/#concept-fs-action).
    PrStringView action = submissionAttribute(form, submitter, "formaction", "action");
    PrRawString documentUrl = prUrlSerialize(submitter->document->url, PrUrlSerialization_Whole);
    if (action.size == 0)
        action = prRawStringView(&documentUrl);
    PrUrl* url = nullptr;
    PrStatus parsed = domDocumentParseUrl(submitter->document, action, &url);
    prRawStringReset(&documentUrl);
    FormEnctype enctype = enctypeOf(submissionAttribute(form, submitter, "formenctype", "enctype"));
    PrStringView formTarget = submitter != form ? domAttributeValue(submitter, "formtarget") : PrStringView{nullptr, 0};
    PrStringView target = htmlElementTarget(form, formTarget);
    HtmlOpenFlags flags = htmlElementNoopener(form, target) ? HtmlOpenFlag_NoOpener : 0;
    HtmlChosenNavigable chosen{.window = nullptr, .type = HtmlWindowType_ExistingOrNone};
    if (parsed == PrStatus_Ok) {
        PrRawString serialized = prUrlSerialize(url, PrUrlSerialization_Whole);
        chosen = htmlPageChooseNavigable(source, target, flags, prRawStringView(&serialized));
        prRawStringReset(&serialized);
    }
    if (chosen.window == nullptr) {
        prUrlDestroy(url);
        domEntryListRelease(list);
        domNodeRelease(submitter);
        domNodeRelease(form);
        return;
    }
    // A new browsing context navigates in place of its initial about:blank, and a form navigates its own document's
    // context in place of a document that is still loading.
    PrHtmlHistoryHandling handling = PrHtmlHistoryHandling_Push;
    if (chosen.type != HtmlWindowType_ExistingOrNone ||
            (chosen.window->document == form->document && !htmlWindowIsCompletelyLoaded(chosen.window)))
        handling = PrHtmlHistoryHandling_Replace;
    Submission submission{.form = form, .source = source, .target = chosen.window, .handling = handling};
    PrUrlSearchParams* pairs = pairsOf(list);
    PrStringView scheme = prUrlScheme(url);
    bool post = method == FormMethod_Post;
    if (prAsciiEqualsFold(scheme, "http") || prAsciiEqualsFold(scheme, "https") || prAsciiEqualsFold(scheme, "data")) {
        if (post)
            submitAsEntityBody(submission, url, list, pairs, enctype, charset);
        else
            mutateActionUrl(submission, url, pairs, charset);
    } else if (prAsciiEqualsFold(scheme, "mailto")) {
        if (post)
            mailAsBody(submission, url, pairs, enctype, charset);
        else
            mailWithHeaders(submission, url, pairs, charset);
    } else {
        // ftp:, javascript: and the schemes that the spec leaves to the user agent navigate to the action URL as it is
        // (html/#submit-get-action).
        planToNavigate(submission, url, nullptr);
    }
    prUrlSearchParamsDestroy(pairs);
    domEntryListRelease(list);
    domNodeRelease(submitter);
    domNodeRelease(form);
}

PrDomElement* PR_NULLABLE htmlFormDefaultButton(PrDomElement* form) {
    PrDomNode* root = domNodeRoot(form);
    for (PrDomNode* node = domNodeNext(root, root); node != nullptr; node = domNodeNext(root, node)) {
        PrDomElement* element = domElementFromNode(node);
        if (element != nullptr && domIsSubmitButton(element) && domFormOwner(element) == form)
            return element;
    }
    return nullptr;
}

bool htmlFormSubmitsWithoutButton(PrDomElement* form) {
    uint32_t blocking = 0;
    for (const PrDomElement* control : domFormFromElement(form)->controls)
        blocking += domIsHtml(control, PrDomTag_Input) && blocksSubmission(domElementInputType(control)) ? 1 : 0;
    return blocking <= 1;
}

bool htmlButtonActivates(const PrDomElement* element) {
    return domIsHtml(element, PrDomTag_Button);
}

void htmlButtonActivate(PrDomElement* button) {
    if (domElementDisabled(button))
        return;
    PrDomElement* form = domFormOwner(button);
    if (form != nullptr && domIsSubmitButton(button))
        htmlFormSubmit(form, button, false);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
