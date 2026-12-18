// Session history (html_history.h).

#include "html/src/html_history.h"

#include "pr/alloc.h"
#include "pr/url.h"

#include "dom/src/dom_event.h"
#include "dom/src/dom_node.h"
#include "html/src/html_interface.h"
#include "html/src/html_page.h"
#include "html/src/html_window.h"

namespace pr_impl {

namespace {

void resetEntry(HtmlHistoryEntry* entry) {
    prRawStringReset(&entry->url);
    prRawStringReset(&entry->state);
}

// Drops the entries after the current step.
void dropForward(HtmlSessionHistory* history) {
    while (history->entries.count != 0 && history->entries.last().step > history->step) {
        resetEntry(&history->entries.last());
        history->entries.pop();
    }
}

// Returns the index of the entry of `navigable` at `step`, its last at or before it, or -1 if it has none.
int64_t entryAt(const HtmlSessionHistory* history, uint64_t navigable, uint32_t step) {
    int64_t found = -1;
    for (uint32_t i = 0; i < history->entries.count && history->entries.data[i].step <= step; ++i) {
        if (history->entries.data[i].navigable == navigable)
            found = i;
    }
    return found;
}

// Returns the index of the window's current entry, or -1 if it has none.
int64_t currentEntry(const PrHtmlWindow* window) {
    return entryAt(window->history, window->historyNavigable, window->history->step);
}

// Returns the entry of the window's document if it is current, as it is unless a traversal left it.
HtmlHistoryEntry* PR_NULLABLE activeEntry(const PrHtmlWindow* window) {
    int64_t current = currentEntry(window);
    if (current < 0 || window->history->entries.data[current].document != window->historyDocument)
        return nullptr;
    return &window->history->entries.data[current];
}

// Adds `entry` after the entries at or before its step.
void insertEntry(HtmlSessionHistory* history, const HtmlHistoryEntry& entry) {
    uint32_t at = history->entries.count;
    while (at > 0 && history->entries.data[at - 1].step > entry.step)
        --at;
    history->entries.insert(at, entry);
}

// Pushes `entry` at a new step after the current one, which becomes current, and drops the steps after it.
void pushEntry(HtmlSessionHistory* history, HtmlHistoryEntry entry) {
    dropForward(history);
    if (history->entries.count != 0)
        ++history->step;
    entry.step = history->step;
    history->entries.push(entry);
}

// Returns the number of steps that the entries have (html/#getting-all-used-history-steps), and the position among them
// of `step`, the number of them before it.
uint32_t usedSteps(const HtmlSessionHistory* history, uint32_t step, uint32_t* position) {
    uint32_t count = 0;
    *position = 0;
    for (uint32_t i = 0; i < history->entries.count; ++i) {
        uint32_t at = history->entries.data[i].step;
        if (i != 0 && history->entries.data[i - 1].step == at)
            continue;
        if (at < step)
            ++*position;
        ++count;
    }
    return count;
}

// Returns the step at `position` among the steps that the entries have.
uint32_t usedStep(const HtmlSessionHistory* history, uint32_t position) {
    uint32_t seen = 0;
    for (uint32_t i = 0; i < history->entries.count; ++i) {
        if (i != 0 && history->entries.data[i - 1].step == history->entries.data[i].step)
            continue;
        if (seen++ == position)
            return history->entries.data[i].step;
    }
    return history->step;
}

// html/#can-have-its-url-rewritten
bool canRewrite(const PrUrl* document, const PrUrl* target) {
    if (prUrlScheme(document) != prUrlScheme(target) || prUrlUsername(document) != prUrlUsername(target) ||
            prUrlPassword(document) != prUrlPassword(target) || prUrlHost(document) != prUrlHost(target) ||
            prUrlPort(document) != prUrlPort(target))
        return false;
    PrStringView scheme = prUrlScheme(target);
    if (scheme == "http" || scheme == "https")
        return true;
    if (prUrlPath(document) != prUrlPath(target))
        return false;
    return scheme == "file" || prUrlQuery(document) == prUrlQuery(target);
}

// A hashchange that a task of the window fires.
struct HashChange {
    PrHtmlWindow* window;
    PrHtmlHashChangeEvent* event;
};

void fireHashChange(void* data) {
    HashChange* change = static_cast<HashChange*>(data);
    domEventDispatch(change->window, change->event);
    domEventRelease(change->event);
    prMemoryFree(change);
}

void dropHashChange(void* data) {
    HashChange* change = static_cast<HashChange*>(data);
    domEventRelease(change->event);
    prMemoryFree(change);
}

// A traversal by a delta (html/#traverse-the-history-by-a-delta), which a task of the window runs. `source` is the
// window whose script requested it, held, or null if the user requested it.
struct Traversal {
    PrHtmlWindow* window;
    PrHtmlWindow* PR_NULLABLE source;
    int32_t delta;
};

// Adds the window and the windows of the frames nested in it, held, to `out`, each before those nested in it.
void collectWindows(PrHtmlWindow* window, RawArray<PrHtmlWindow*>* out) {
    domEventTargetRetain(window);
    out->push(window);
    for (uint32_t i = 0; i < window->frames.count; ++i)
        collectWindows(window->frames.data[i].window, out);
}

// Returns true if `window` is nested in one of the first `count` entries of `windows` that `loads` marks as loading a
// new document.
bool insideLoad(const PrHtmlWindow* window, PrHtmlWindow* const* windows, const bool* loads, uint32_t count) {
    for (const PrHtmlWindow* at = window->parent; at != nullptr; at = at->parent) {
        for (uint32_t i = 0; i < count; ++i) {
            if (loads[i] && windows[i] == at)
                return true;
        }
    }
    return false;
}

// Moves the window's document to the URL of its entry, as a traversal within the document does, and fires popstate.
void traverseWithin(PrHtmlWindow* window, const HtmlHistoryEntry& entry) {
    PrUrl* url = nullptr;
    if (prUrlCreate(prRawStringView(&entry.url), nullptr, PrCharset_Utf8, &url) != PrStatus_Ok)
        return;
    PrDomDocument* document = window->document;
    PrRawString old = prUrlSerialize(document->url, PrUrlSerialization_Whole);
    prUrlDestroy(document->url);
    document->url = url;
    ++window->historyGeneration;
    htmlHistoryNotify(window, prRawStringView(&old));
    prRawStringReset(&old);
}

void dropTraversal(void* data) {
    Traversal* traversal = static_cast<Traversal*>(data);
    if (traversal->source != nullptr)
        domEventTargetRelease(traversal->source);
    prMemoryFree(traversal);
}

// Returns true if `source`, if any, may navigate each of the windows whose entry differs between steps `from` and
// `step` (html/#allowed-to-navigate). Applying a history step checks only the navigables that cross documents
// (html/#apply-the-history-step). The engine checks every navigable that the traversal changes, so that a sandboxed
// frame cannot move an ancestor between the entries of its document either.
bool traversalAllowed(const HtmlSessionHistory* history, const PrHtmlWindow* PR_NULLABLE source,
        PrHtmlWindow* const* windows, uint32_t count, uint32_t from, uint32_t step) {
    if (source == nullptr)
        return true;
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t navigable = windows[i]->historyNavigable;
        if (entryAt(history, navigable, from) != entryAt(history, navigable, step) &&
                !htmlWindowAllowedToNavigate(source, windows[i]))
            return false;
    }
    return true;
}

void traverse(void* data) {
    Traversal* traversal = static_cast<Traversal*>(data);
    PrHtmlWindow* window = traversal->window;
    PrHtmlWindow* source = traversal->source;
    int32_t delta = traversal->delta;
    HtmlSessionHistory* history = window->history;
    // A reload loads the window's document again through the host.
    if (delta == 0) {
        int64_t current = currentEntry(window);
        if (current >= 0) {
            PrRawString url = prRawStringClone(&history->entries.data[current].url);
            htmlPageNavigate(window, nullptr, prRawStringView(&url), HtmlHistoryCommit_Reload);
            prRawStringReset(&url);
        }
        dropTraversal(traversal);
        return;
    }
    uint32_t position = 0;
    uint32_t count = usedSteps(history, history->step, &position);
    int64_t target = int64_t(position) + delta;
    if (target < 0 || target >= int64_t(count)) {
        dropTraversal(traversal);
        return;
    }
    uint32_t from = history->step;
    uint32_t step = usedStep(history, uint32_t(target));
    // Each navigable whose entry differs at the target step moves to its entry at that step. An entry of another
    // document loads through the host, which replaces the frames nested in it. Any other entry is a move within the
    // current document.
    RawArray<PrHtmlWindow*> windows;
    collectWindows(htmlTopWindow(window), &windows);
    RawArray<bool> loads;
    loads.resizeZeroed(windows.count);
    // A traversal that the source may not make of one of the navigables changes none of them.
    bool allowed = traversalAllowed(history, source, windows.data, windows.count, from, step);
    if (allowed)
        history->step = step;
    for (uint32_t i = 0; i < windows.count && allowed; ++i) {
        PrHtmlWindow* each = windows.data[i];
        int64_t before = entryAt(history, each->historyNavigable, from);
        int64_t after = entryAt(history, each->historyNavigable, step);
        if (after < 0 || after == before || each->history != history || insideLoad(each, windows.data, loads.data, i))
            continue;
        HtmlHistoryEntry& entry = history->entries.data[after];
        if (entry.document != each->historyDocument) {
            PrRawString url = prRawStringClone(&entry.url);
            loads.data[i] = htmlPageNavigate(each, nullptr, prRawStringView(&url), HtmlHistoryCommit_Traverse, step);
            prRawStringReset(&url);
        } else {
            traverseWithin(each, entry);
        }
    }
    for (uint32_t i = 0; i < windows.count; ++i)
        domEventTargetRelease(windows.data[i]);
    windows.reset();
    loads.reset();
    dropTraversal(traversal);
}

// Queues a traversal of the window's session history by `delta`, which `source`, if any, asks for.
void queueTraversal(PrHtmlWindow* window, PrHtmlWindow* PR_NULLABLE source, int32_t delta) {
    Traversal* traversal = allocZeroed<Traversal>();
    *traversal = Traversal{window, source, delta};
    if (source != nullptr)
        domEventTargetRetain(source);
    htmlWindowQueueTask(window, traverse, traversal, dropTraversal);
}

} // namespace

uint64_t htmlHistoryCommit(HtmlSessionHistory* history, uint64_t navigable, PrStringView url, HtmlHistoryCommit commit,
        uint32_t step) {
    bool initial = commit == HtmlHistoryCommit_Initial;
    uint64_t document = ++history->documents;
    HtmlHistoryEntry entry = {
        .url = prRawStringCopy(url),
        .state = prRawStringNull(),
        .document = document,
        .navigable = navigable,
        .step = history->step,
        .scrollRestoration = PrHtmlScrollRestoration_Auto,
        .initial = initial,
    };
    int64_t current = entryAt(history, navigable, history->step);
    if (initial && current >= 0 && history->entries.data[current].initial) {
        HtmlHistoryEntry& taken = history->entries.data[current];
        resetEntry(&taken);
        entry.step = taken.step;
        taken = entry;
        return document;
    }
    if (initial) {
        insertEntry(history, entry);
        return document;
    }
    int64_t target = commit == HtmlHistoryCommit_Traverse ? entryAt(history, navigable, step) : current;
    if (commit == HtmlHistoryCommit_Push && current >= 0 && history->entries.data[current].initial)
        commit = HtmlHistoryCommit_Replace;
    if (commit == HtmlHistoryCommit_Push || target < 0) {
        pushEntry(history, entry);
        return document;
    }
    HtmlHistoryEntry& taken = history->entries.data[target];
    prRawStringReset(&taken.url);
    taken.url = entry.url;
    taken.document = document;
    taken.initial = false;
    // A replacement starts with no state, and a traversal or a reload keeps the entry's.
    if (commit == HtmlHistoryCommit_Replace) {
        prRawStringReset(&taken.state);
        taken.scrollRestoration = PrHtmlScrollRestoration_Auto;
    }
    return document;
}

void htmlHistoryForget(HtmlSessionHistory* history, uint64_t navigable) {
    for (uint32_t i = history->entries.count; i-- > 0;) {
        if (history->entries.data[i].navigable == navigable) {
            resetEntry(&history->entries.data[i]);
            history->entries.erase(i);
        }
    }
    uint32_t step = 0;
    for (uint32_t i = 0; i < history->entries.count && history->entries.data[i].step <= history->step; ++i)
        step = history->entries.data[i].step;
    history->step = step;
}

uint32_t htmlHistoryTopLevelEntryCount(const HtmlSessionHistory* history) {
    uint32_t count = 0;
    for (const HtmlHistoryEntry& entry : history->entries)
        count += entry.navigable == 0 ? 1 : 0;
    return count;
}

void htmlHistoryReset(HtmlSessionHistory* history) {
    for (uint32_t i = 0; i < history->entries.count; ++i)
        resetEntry(&history->entries.data[i]);
    history->entries.reset();
    history->step = 0;
}

void htmlHistoryNotify(PrHtmlWindow* window, PrStringView oldUrl) {
    PrDomEventInit init = prDomEventInitDefault();
    init.timeStamp = htmlWindowClockNow(window);
    PrHtmlPopStateEvent* popState = prHtmlPopStateEventCreate("popstate", &init, false);
    popState->trusted = true;
    popState->history->historyState = true;
    domEventDispatch(window, popState);
    domEventRelease(popState);
    PrDomDocument* document = window->document;
    PrUrl* old = nullptr;
    if (prUrlCreate(oldUrl, nullptr, PrCharset_Utf8, &old) != PrStatus_Ok)
        return;
    PrStringView was = prUrlFragment(old);
    PrStringView now = prUrlFragment(document->url);
    bool changed = was != now || (was.data == nullptr) != (now.data == nullptr);
    prUrlDestroy(old);
    if (!changed)
        return;
    PrRawString newUrl = prUrlSerialize(document->url, PrUrlSerialization_Whole);
    PrHtmlHashChangeEvent* hashChange =
        prHtmlHashChangeEventCreate("hashchange", &init, oldUrl, prRawStringView(&newUrl));
    prRawStringReset(&newUrl);
    hashChange->trusted = true;
    HashChange* change = allocZeroed<HashChange>();
    *change = HashChange{window, hashChange};
    htmlWindowQueueTask(window, fireHashChange, change, dropHashChange);
}

void htmlHistoryUpdate(PrHtmlWindow* window, PrRawString state, PrHtmlHistoryHandling handling) {
    HtmlHistoryEntry* active = activeEntry(window);
    if (active == nullptr) {
        prRawStringReset(&state);
        return;
    }
    HtmlHistoryEntry entry = {
        .url = prUrlSerialize(window->document->url, PrUrlSerialization_Whole),
        .state = state,
        .document = window->historyDocument,
        .navigable = window->historyNavigable,
        .step = active->step,
        .scrollRestoration = active->scrollRestoration,
        .initial = false,
    };
    if (handling == PrHtmlHistoryHandling_Replace || active->initial) {
        resetEntry(active);
        *active = entry;
    } else {
        pushEntry(window->history, entry);
    }
    ++window->historyGeneration;
}

void htmlHistoryTraverse(PrHtmlWindow* window, int32_t delta) {
    queueTraversal(window, nullptr, delta);
}

PrHtmlBeforeUnloadEvent* htmlBeforeUnloadEventCreate(PrClockTime time) {
    PrDomEventInit init = prDomEventInitDefault();
    init.cancelable = true;
    init.timeStamp = time;
    PrHtmlBeforeUnloadEvent* event =
        domEventCreate<PrHtmlBeforeUnloadEvent>("beforeunload", init, PrDomEventKind_BeforeUnload);
    event->history = allocZeroed<DomHistoryEventData>();
    event->history->returnValue = prRawStringEmpty();
    event->trusted = true;
    return event;
}

} // namespace pr_impl

using namespace pr_impl;

// ---------------------------------------------------------------------------------------------------------------------
// Session history

PrHtmlSessionHistory* prHtmlSessionHistoryCreate(void) {
    return allocZeroed<PrHtmlSessionHistory>();
}

void prHtmlSessionHistoryDestroy(PrHtmlSessionHistory* PR_NULLABLE history) {
    if (history == nullptr)
        return;
    htmlHistoryReset(history);
    prMemoryFree(history);
}

uint32_t prHtmlSessionHistoryLength(const PrHtmlSessionHistory* history) {
    uint32_t position = 0;
    return usedSteps(history, history->step, &position);
}

uint32_t prHtmlSessionHistoryIndex(const PrHtmlSessionHistory* history) {
    uint32_t position = 0;
    usedSteps(history, history->step, &position);
    return position;
}

PrStringView prHtmlSessionHistoryUrl(const PrHtmlSessionHistory* history, uint32_t index) {
    uint32_t position = 0;
    if (index >= usedSteps(history, history->step, &position))
        return PrStringView{};
    int64_t entry = entryAt(history, 0, usedStep(history, index));
    return entry >= 0 ? prRawStringView(&history->entries.data[entry].url) : PrStringView{};
}

// ---------------------------------------------------------------------------------------------------------------------
// History

PrStatus prHtmlHistoryLength(const PrHtmlWindow* window, uint32_t* out) {
    *out = 0;
    if (!htmlWindowIsFullyActive(window))
        return PrStatus_NotAllowed;
    // A browsing context that has yet to load a document into a host's history still shows its initial about:blank.
    uint32_t position = 0;
    uint32_t count = usedSteps(window->history, window->history->step, &position);
    *out = count != 0 ? count : 1;
    return PrStatus_Ok;
}

PrStatus prHtmlHistoryState(const PrHtmlWindow* window, PrStringView* out, uint32_t* generation) {
    *out = PrStringView{};
    *generation = window->historyGeneration;
    if (!htmlWindowIsFullyActive(window))
        return PrStatus_NotAllowed;
    const HtmlHistoryEntry* entry = activeEntry(window);
    if (entry != nullptr && !prRawStringIsNull(&entry->state))
        *out = prRawStringView(&entry->state);
    return PrStatus_Ok;
}

PrStatus prHtmlHistoryPushState(PrHtmlWindow* window, PrStringView serialized, PrStringView url,
        PrHtmlHistoryHandling handling) {
    if (!htmlWindowIsFullyActive(window))
        return PrStatus_NotAllowed;
    PrDomDocument* document = window->document;
    PrUrl* newUrl = nullptr;
    if (url.size != 0) {
        PrUrl* base = domDocumentBaseUrl(document);
        PrStatus status = prUrlCreate(url, base, document->charset, &newUrl);
        prUrlDestroy(base);
        if (status != PrStatus_Ok)
            return PrStatus_Syntax;
        if (!canRewrite(document->url, newUrl)) {
            prUrlDestroy(newUrl);
            return PrStatus_NotAllowed;
        }
        prUrlDestroy(document->url);
        document->url = newUrl;
    }
    htmlHistoryUpdate(window, serialized.data != nullptr ? prRawStringCopy(serialized) : prRawStringNull(), handling);
    return PrStatus_Ok;
}

PrStatus prHtmlHistoryGo(PrHtmlWindow* window, int32_t delta) {
    if (!htmlWindowIsFullyActive(window))
        return PrStatus_NotAllowed;
    // A document that is unloading moves its history nowhere, as it navigates nowhere (html/#navigate): the navigation
    // that unloads it goes on.
    if (window->document->unloadCounter != 0)
        return PrStatus_Ok;
    queueTraversal(window, window, delta);
    return PrStatus_Ok;
}

PrStatus prHtmlHistoryScrollRestoration(const PrHtmlWindow* window, PrHtmlScrollRestoration* out) {
    *out = PrHtmlScrollRestoration_Auto;
    if (!htmlWindowIsFullyActive(window))
        return PrStatus_NotAllowed;
    int64_t current = currentEntry(window);
    if (current >= 0)
        *out = window->history->entries.data[current].scrollRestoration;
    return PrStatus_Ok;
}

PrStatus prHtmlHistorySetScrollRestoration(PrHtmlWindow* window, PrHtmlScrollRestoration mode) {
    if (!htmlWindowIsFullyActive(window))
        return PrStatus_NotAllowed;
    int64_t current = currentEntry(window);
    if (current >= 0)
        window->history->entries.data[current].scrollRestoration = mode;
    return PrStatus_Ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// PopStateEvent and HashChangeEvent

PrHtmlPopStateEvent* PR_NULLABLE prHtmlPopStateEventQuery(PrDomEvent* PR_NULLABLE object) {
    return object != nullptr && object->kind == PrDomEventKind_PopState ? static_cast<PrHtmlPopStateEvent*>(object) : nullptr;
}

PrHtmlPopStateEvent* prHtmlPopStateEventCreate(PrStringView type, const PrDomEventInit* init,
        bool hasUAVisualTransition) {
    PrHtmlPopStateEvent* event = domEventCreate<PrHtmlPopStateEvent>(type, *init, PrDomEventKind_PopState);
    event->history = allocZeroed<DomHistoryEventData>();
    *event->history = DomHistoryEventData{.hasUAVisualTransition = hasUAVisualTransition};
    return event;
}

bool prHtmlPopStateEventCarriesHistoryState(const PrHtmlPopStateEvent* event) {
    return event->history->historyState;
}

bool prHtmlPopStateEventHasUAVisualTransition(const PrHtmlPopStateEvent* event) {
    return event->history->hasUAVisualTransition;
}

PrHtmlHashChangeEvent* PR_NULLABLE prHtmlHashChangeEventQuery(PrDomEvent* PR_NULLABLE object) {
    return object != nullptr && object->kind == PrDomEventKind_HashChange ? static_cast<PrHtmlHashChangeEvent*>(object) : nullptr;
}

PrHtmlHashChangeEvent* prHtmlHashChangeEventCreate(PrStringView type, const PrDomEventInit* init,
        PrStringView oldUrl, PrStringView newUrl) {
    PrHtmlHashChangeEvent* event = domEventCreate<PrHtmlHashChangeEvent>(type, *init, PrDomEventKind_HashChange);
    event->history = allocZeroed<DomHistoryEventData>();
    *event->history = DomHistoryEventData{.oldUrl = prRawStringCopy(oldUrl), .newUrl = prRawStringCopy(newUrl)};
    return event;
}

PrStringView prHtmlHashChangeEventOldUrl(const PrHtmlHashChangeEvent* event) {
    return prRawStringView(&event->history->oldUrl);
}

PrStringView prHtmlHashChangeEventNewUrl(const PrHtmlHashChangeEvent* event) {
    return prRawStringView(&event->history->newUrl);
}

// ---------------------------------------------------------------------------------------------------------------------
// PageTransitionEvent and BeforeUnloadEvent

PrHtmlPageTransitionEvent* PR_NULLABLE prHtmlPageTransitionEventQuery(PrDomEvent* PR_NULLABLE object) {
    if (object == nullptr || object->kind != PrDomEventKind_PageTransition)
        return nullptr;
    return static_cast<PrHtmlPageTransitionEvent*>(object);
}

PrHtmlPageTransitionEvent* prHtmlPageTransitionEventCreate(PrStringView type, const PrDomEventInit* init,
        bool persisted) {
    PrHtmlPageTransitionEvent* event =
        domEventCreate<PrHtmlPageTransitionEvent>(type, *init, PrDomEventKind_PageTransition);
    event->history = allocZeroed<DomHistoryEventData>();
    *event->history = DomHistoryEventData{.persisted = persisted};
    return event;
}

bool prHtmlPageTransitionEventPersisted(const PrHtmlPageTransitionEvent* event) {
    return event->history->persisted;
}

PrHtmlBeforeUnloadEvent* PR_NULLABLE prHtmlBeforeUnloadEventQuery(PrDomEvent* PR_NULLABLE object) {
    if (object == nullptr || object->kind != PrDomEventKind_BeforeUnload)
        return nullptr;
    return static_cast<PrHtmlBeforeUnloadEvent*>(object);
}

PrStringView prHtmlBeforeUnloadEventReturnValue(const PrHtmlBeforeUnloadEvent* event) {
    return prRawStringView(&event->history->returnValue);
}

void prHtmlBeforeUnloadEventSetReturnValue(PrHtmlBeforeUnloadEvent* event, PrStringView value) {
    prRawStringReplace(&event->history->returnValue, value);
}
