// Semantics (semantics.h): the window's tree, composed of the chrome's and the page's, and the actions on it.

#include "apps/browser/semantics.h"

#include "pr/construct.h"
#include "pr/dom.h"
#include "pr/html_semantics.h"
#include "pr/semantic.h"
#include "pr/string.h"
#include "pr/ui.h"

namespace browser {

// A request that the page's thread answers: the window's tree, whose page's part it makes, or an action on a node of
// the page. The window's thread owns it, except that the page's thread writes the answer and then sets `answered`,
// under the browser's semantics mutex.
struct SemanticsRequest {
    Tab* tab = nullptr;
    bool act = false;

    // A tree: the chrome's, and its node of the page's box, where the page shows it, within `area`, at the tab's zoom.
    // The page's thread makes `page`, or leaves it null if the tab has no page.
    PrSemanticTree* chrome = nullptr;
    PrSemanticNode box = kPrSemanticNodeNone;
    PrVec2 origin{};
    PrRect area{};
    float zoom = 1;
    PrSemanticTree* page = nullptr;
    PrAppSemanticsFn done = nullptr;
    void* doneContext = nullptr;

    // An action on the node of the page that `key` names.
    uint64_t key = 0;
    PrSemanticActionFlags action = 0;
    String value;
    PrClockTime time{};             // when the input happens, on the application's clock
    bool acted = false;
    PrAppActedFn actedFn = nullptr;
    void* actedContext = nullptr;

    bool answered = false;
};

namespace {

// Returns true if the tab's page is open on the page's thread, which then owns the tab. Used on the page's thread.
bool pageOpen(const Browser& b, const Tab* tab) {
    for (const Tab* open : b.open) {
        if (open == tab)
            return tab->page != nullptr && tab->view.load() != nullptr;
    }
    return false;
}

// Answers the request on the page's thread, and wakes the window's thread to take the answer.
void answerOnPage(void* PR_NULLABLE context) {
    SemanticsRequest* request = static_cast<SemanticsRequest*>(context);
    Browser& b = *request->tab->browser;
    if (pageOpen(b, request->tab)) {
        PrHtmlView* view = request->tab->view.load();
        prHtmlViewPrepare(view);
        if (request->act) {
            request->acted =
                prHtmlSemanticsAct(request->tab->page, view, request->key, request->action, request->value.view(),
                    request->time);
        } else {
            request->page = prSemanticTreeCreate(nullptr);
            prHtmlSemanticsAppend(request->tab->page, request->page, kPrSemanticRoot, PrHtmlSemanticsFlag_Bounds);
        }
    }
    prMutexLock(&b.semanticsMutex);
    request->answered = true;
    prMutexUnlock(&b.semanticsMutex);
    prAppWake(b.app);
}

// Gives the request's answer to whoever asked, and frees it. The page's tree, if the page's thread made one, is the
// scope below the page's box, which takes the document's language.
void deliver(SemanticsRequest* request) {
    if (request->act) {
        request->actedFn(request->actedContext, request->acted);
    } else {
        if (request->page != nullptr) {
            PrSemanticPlacement placement{.offset = request->origin, .scale = request->zoom, .clip = request->area};
            prSemanticTreeAppendTree(request->chrome, request->box, request->page, &placement, 1);
            PrSemanticNodeDesc box = prSemanticTreeNodeDesc(request->chrome, request->box);
            box.language = prSemanticTreeNodeDesc(request->page, kPrSemanticRoot).language;
            prSemanticTreeNodeSetDesc(request->chrome, request->box, &box);
        }
        request->done(request->doneContext, request->chrome);
    }
    prSemanticTreeDestroy(request->page);
    prSemanticTreeDestroy(request->chrome);
    destroy(request);
}

// Posts the request to the page's thread, and keeps it until the answer comes back.
void post(Browser& b, SemanticsRequest* request) {
    b.semanticsRequests.push(request);
    prDomAgentPost(b.agent, answerOnPage, request);
}

// Returns the active tab whose page the chrome's page box shows, or null if the box shows none.
Tab* PR_NULLABLE shownTab(const Browser& b) {
    Tab* tab = browserActiveTab(b);
    return b.chrome.slot != kPrLayoutNodeNone && tab != nullptr && tab->view.load() != nullptr ? tab : nullptr;
}

// Makes the window's tree: the chrome's, from the UI context, and below its page box the page's, which the page's
// thread makes.
void windowSemantics(void* PR_NULLABLE context, PrAppSemanticsFn done, void* PR_NULLABLE doneContext) {
    Browser& b = *static_cast<Browser*>(context);
    PrSemanticNodeDesc root = prSemanticNodeDescDefault(PrSemanticRole_Application);
    root.name = prAppWindowTitle(b.window);
    PrSemanticTree* chrome = prSemanticTreeCreate(&root);
    prUiSemanticAppend(b.ui, kPrUiViewportMain, chrome, kPrSemanticRoot);
    PrSemanticNode box = kPrSemanticNodeNone;
    for (PrSemanticNode node = 0; node < prSemanticTreeNodeCount(chrome) && b.chrome.slot != kPrLayoutNodeNone; ++node) {
        if (prSemanticTreeNodeDesc(chrome, node).key == prUiSemanticId(b.ui, b.chrome.slot))
            box = node;
    }
    Tab* tab = shownTab(b);
    if (tab == nullptr || box == kPrSemanticNodeNone) {
        done(doneContext, chrome);
        prSemanticTreeDestroy(chrome);
        return;
    }
    SemanticsRequest* request = create<SemanticsRequest>();
    request->tab = tab;
    request->chrome = chrome;
    request->box = box;
    request->origin = PrVec2{b.chrome.page.left, b.chrome.page.top};
    request->area = b.chrome.page;
    request->zoom = tab->zoom;
    request->done = done;
    request->doneContext = doneContext;
    post(b, request);
}

// Acts on a node of the chrome, or through the page box's scope on a node of the page.
void windowAct(void* PR_NULLABLE context, const PrSemanticAddress* address, PrSemanticActionFlags action,
        PrStringView value, PrAppActedFn done, void* PR_NULLABLE doneContext) {
    Browser& b = *static_cast<Browser*>(context);
    if (address->scopeCount == 0) {
        done(doneContext, prUiSemanticAct(b.ui, address->key, action, value));
        return;
    }
    Tab* tab = shownTab(b);
    if (tab == nullptr || address->scopeCount != 1 || address->scopes[0] != prUiSemanticId(b.ui, b.chrome.slot)) {
        done(doneContext, false);
        return;
    }
    SemanticsRequest* request = create<SemanticsRequest>();
    request->tab = tab;
    request->act = true;
    request->key = address->key;
    request->action = action;
    request->value = String(value);
    request->time = prClockNow(b.clock);
    request->actedFn = done;
    request->actedContext = doneContext;
    post(b, request);
}

} // namespace

void semanticsOpen(Browser& b) {
    prAppWindowSetSemantics(b.window, windowSemantics, windowAct, &b);
}

void semanticsRefresh(Browser& b) {
    Array<SemanticsRequest*> answered;
    prMutexLock(&b.semanticsMutex);
    for (uint32_t i = 0; i < b.semanticsRequests.count();) {
        if (!b.semanticsRequests[i]->answered) {
            ++i;
            continue;
        }
        answered.push(b.semanticsRequests[i]);
        b.semanticsRequests.erase(i);
    }
    prMutexUnlock(&b.semanticsMutex);
    for (SemanticsRequest* request : answered)
        deliver(request);
}

void semanticsClose(Browser& b) {
    // The page's thread has stopped, so what it did not answer stays unanswered: the tree comes without the page's, and
    // the action was not done.
    Array<SemanticsRequest*> pending = move(b.semanticsRequests);
    for (SemanticsRequest* request : pending)
        deliver(request);
    if (b.window != nullptr)
        prAppWindowSetSemantics(b.window, nullptr, nullptr, nullptr);
}

} // namespace browser
