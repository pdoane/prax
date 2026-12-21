// The engine that runs HTML documents' scripts in lib/js. Each host that it wraps has an HtmlJsContext, the record of
// its browsing context, and each window that the browsing context opens has an HtmlJsRealm, whose realm of lib/js has
// the window's wrapper as its global object. The wrapper keeps what the window's timers and animation frame requests
// call in tables, its internal values, by their ids.
//
// html - https://html.spec.whatwg.org/multipage/webappapis.html

#include "pr/html_js.h"
#include "html/js/src/html_js.h"

#include "pr/alloc.h"
#include "pr/base64.h"
#include "pr/charset_js.h"
#include "pr/count_of.h"
#include "pr/css_js.h"
#include "pr/dom_abort.h"
#include "pr/dom_js.h"
#include "pr/dom_js_binding.h"
#include "pr/dom_xml_serialize.h"
#include "pr/fetch_blob_js.h"
#include "pr/fetch_js.h"
#include "pr/html.h"
#include "pr/html_custom_elements.h"
#include "pr/html_forms.h"
#include "pr/html_message.h"
#include "pr/html_pointer.h"
#include "pr/html_view.h"
#include "pr/integer.h"
#include "pr/intl_js.h"
#include "pr/js_serialize.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"
#include "pr/thread.h"
#include "pr/time.h"
#include "pr/url.h"
#include "pr/url_js.h"
#include "pr/wasm_js.h"
#include "pr/webidl_js.h"
#include "pr/webidl_js_binding.h"

#include "html/js/src/html_console_js.h"
#include "html/js/src/html_cross_origin_js.h"
#include "html/js/src/html_custom_elements_js.h"
#include "html/js/src/html_document_js.h"
#include "html/js/src/html_elements_js.h"
#include "html/js/src/html_forms_js.h"
#include "html/js/src/html_media_js.h"
#include "html/js/src/html_message_js.h"
#include "html/js/src/html_modules_js.h"
#include "html/js/src/html_performance_js.h"
#include "html/js/src/html_window_js.h"

namespace pr_impl {

using namespace pr;

namespace {

// The internal value of an ErrorEvent's wrapper: the error that it reports (html/#dom-errorevent-error).
constexpr uint32_t kInternalError = kPrDomJsInternalCount;

// The internal values of a PromiseRejectionEvent's wrapper: its promise and its reason.
constexpr uint32_t kInternalPromise = kPrDomJsInternalCount;
constexpr uint32_t kInternalReason = kPrDomJsInternalCount + 1;

void livenessRelease(HtmlJsLiveness* liveness) {
    if (--liveness->references == 0)
        prMemoryFree(liveness);
}

// Dispatches an ErrorEvent of an exception at the window that is the realm's global, which a listener may cancel
// (html/#report-an-exception). Returns true if the exception still needs to be reported: if no listener canceled the
// event, or if the realm's global is no window.
bool dispatchError(HtmlJsEngine* engine, PrJsRealm* realm, PrJsValue exception, PrStringView message) {
    void* global = prJsValueHandle(prJsObjectValue(prJsRealmGlobal(realm)), &engine->classes[HtmlJsClass_Window]);
    PrHtmlWindow* window = global != nullptr ? prHtmlWindowQuery(static_cast<PrDomEventTarget*>(global)) : nullptr;
    if (window == nullptr)
        return true;
    PrHtmlErrorEventInit init = prHtmlErrorEventInitDefault();
    init.event.cancelable = true;
    init.event.timeStamp = prClockNow(prJsRealmClock(realm));
    init.message = message;
    // The script and the line where the error was made.
    PrStringView filename = {};
    uint32_t lineno = 0;
    if (prJsErrorLocation(realm, exception, &filename, &lineno)) {
        init.filename = filename;
        init.lineno = lineno;
    }
    PrHtmlErrorEvent* event = prHtmlErrorEventCreate("error", &init);
    PrJsObject* wrapper = prJsWrap(realm, &engine->classes[HtmlJsClass_ErrorEvent], prHtmlErrorEventAsEvent(event));
    prJsWrapperSetInternal(wrapper, kInternalError, exception);
    bool unhandled = prHtmlWindowReportError(window, event);
    prDomEventRelease(prHtmlErrorEventAsEvent(event));
    return unhandled;
}

// Reports an exception (html/#report-an-exception): to the realm's window as an ErrorEvent, and then to the engine's
// host unless a listener canceled the event. One that `terminates` script, as an interrupt's does, no listener sees.
// Reports an exception to the host (PrHtmlJsEngineDesc::report), which reads its stack, as it says how script came to
// the exception, or else its text.
void reportToHost(HtmlJsEngine* engine, PrJsRealm* realm, PrJsValue exception, PrStringView text) {
    if (engine->desc.report == nullptr)
        return;
    PrJsObject* object = prJsValueObject(exception);
    PrStringView stack = object != nullptr ? prJsObjectStack(prJsRealmHeap(realm), object) : PrStringView{};
    engine->desc.report(engine->desc.context, realm, stack.data != nullptr ? stack : text);
}

// The text of an exception, as its report and its ErrorEvent's message name it, which runs no script: a primitive's
// string, the header of an error's stack (its name and message as it was made), or another object's own message if it
// holds one as data. Reporting runs none of the page's code. The text is a copy, which the caller resets, as the
// listeners that the report runs may let go of the strings that it came from.
PrRawString exceptionText(PrJsRealm* realm, PrJsValue exception) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsObject* object = prJsValueObject(exception);
    if (object == nullptr) {
        if (prJsValueIsSymbol(exception))
            return prRawStringCopy("a symbol");
        PrStringView text = {};
        prJsValueToString(realm, exception, &text);
        return prRawStringCopy(text);
    }
    PrStringView stack = prJsObjectStack(heap, object);
    if (stack.data != nullptr) {
        size_t end = 0;
        while (end < stack.size && stack.data[end] != '\n')
            ++end;
        return prRawStringCopy({stack.data, end});
    }
    PrJsValue message = prJsObjectOwnProperty(heap, object, "message");
    return prRawStringCopy(prJsValueIsString(message) ? prJsStringView(message) : PrStringView{"an object"});
}

void reportException(HtmlJsEngine* engine, PrJsRealm* realm, PrJsValue exception, bool terminates) {
    PrRawString text = exceptionText(realm, exception);
    if (terminates || dispatchError(engine, realm, exception, prRawStringView(&text)))
        reportToHost(engine, realm, exception, prRawStringView(&text));
    prRawStringReset(&text);
}

// Reports what a DOM callback of `realm` threw (prDomJsSetReportFn).
void reportCallback(void* PR_NULLABLE context, PrJsRealm* realm) {
    htmlJsReport(static_cast<HtmlJsEngine*>(context), realm);
}

// Makes a PromiseRejectionEvent whose wrapper holds `promise` and `reason`, in the current scope. The wrapper holds the
// event's reference.
PrJsObject* rejectionEvent(HtmlJsEngine* engine, PrJsRealm* realm, PrStringView type, const PrDomEventInit* init,
        PrJsValue promise, PrJsValue reason) {
    PrHtmlPromiseRejectionEvent* event = prHtmlPromiseRejectionEventCreate(type, init);
    PrJsObject* wrapper = prJsWrap(realm, &engine->classes[HtmlJsClass_PromiseRejectionEvent],
        prHtmlPromiseRejectionEventAsEvent(event));
    prDomEventRelease(prHtmlPromiseRejectionEventAsEvent(event));
    prJsWrapperSetInternal(wrapper, kInternalPromise, promise);
    prJsWrapperSetInternal(wrapper, kInternalReason, reason);
    return wrapper;
}

// A task that takes the first of its window's rejection tasks' entries (kHtmlJsWindowRejectionTasks), which holds the
// realm, and which does nothing once the engine goes. An entry is a map of promises to notify about to their reasons,
// or a rejectionhandled event to fire. A task that the window drops takes its entry without running it.
struct RejectionTask {
    HtmlJsLiveness* liveness;
    HtmlJsRealm* realm;     // valid, and held, while the liveness is alive
};

void rejectionTaskRun(void* data);

// Takes the first of the realm's window's rejection tasks' entries, or undefined if none is left.
PrJsValue takeRejectionEntry(PrJsRealm* realm) {
    PrJsObject* entries = prJsValueObject(prJsWrapperInternal(prJsRealmGlobal(realm), kHtmlJsWindowRejectionTasks));
    PrJsValue number = prJsUndefined();
    PrJsValue entry = prJsUndefined();
    if (entries != nullptr)
        prJsCollectionTakeFirst(entries, &number, &entry);
    return entry;
}

// Lets go of the task, its entry, and the realm that it held, without running it, as the window's closing clears it.
void rejectionTaskDrop(void* data) {
    RejectionTask* task = static_cast<RejectionTask*>(data);
    if (task->liveness->alive) {
        takeRejectionEntry(task->realm->realm);
        prJsRealmRelease(task->realm->realm);
    }
    livenessRelease(task->liveness);
    prMemoryFree(task);
}

// Appends `entry` to what the window's rejection tasks take, and queues the task that takes it, on the window's DOM
// manipulation task source as both of HTML's tasks of rejections are.
void queueRejectionTask(HtmlJsEngine* engine, HtmlJsRealm* realm, PrHtmlWindow* window, PrJsValue entry) {
    PrJsRealm* jsRealm = realm->realm;
    PrJsObject* global = prJsRealmGlobal(jsRealm);
    PrJsObject* entries = prJsValueObject(prJsWrapperInternal(global, kHtmlJsWindowRejectionTasks));
    if (entries == nullptr) {
        entries = prJsObjectCreateMap(jsRealm);
        prJsWrapperSetInternal(global, kHtmlJsWindowRejectionTasks, prJsObjectValue(entries));
    }
    prJsCollectionSet(entries, prJsNumber(double(++realm->rejectionTasks)), entry);
    prJsRealmRetain(jsRealm);
    ++engine->liveness->references;
    RejectionTask* task = allocZeroed<RejectionTask>();
    *task = {.liveness = engine->liveness, .realm = realm};
    prHtmlWindowQueueTask(window, rejectionTaskRun, task, rejectionTaskDrop);
}

// Returns the engine's count of `agent` if a realm of the engine that is open runs on it, which then lives, or null.
HtmlJsAgent* PR_NULLABLE countedAgent(HtmlJsEngine* engine, const PrDomAgent* PR_NULLABLE agent) {
    for (uint32_t i = 0; i < engine->agents.count; ++i) {
        if (engine->agents.data[i].agent == agent)
            return &engine->agents.data[i];
    }
    return nullptr;
}

// HostPromiseRejectionTracker (html/#the-hostpromiserejectiontracker-implementation): a promise rejected with no
// handler joins its window's promises about to be notified. One that gets a handler leaves them if it is still there,
// and if it was notified about as outstanding, fires rejectionhandled in a task.
void trackRejection(void* PR_NULLABLE context, PrJsRealm* realm, PrJsObject* promise, PrJsValue reason, bool handled) {
    HtmlJsEngine* engine = static_cast<HtmlJsEngine*>(context);
    HtmlJsRealm* owner = htmlJsRealmOf(realm);
    PrHtmlWindow* window = owner != nullptr ? htmlJsRealmWindow(owner) : nullptr;
    if (window == nullptr)
        return;
    PrJsObject* global = prJsRealmGlobal(realm);
    PrJsObject* list = prJsValueObject(prJsWrapperInternal(global, kHtmlJsWindowRejected));
    if (!handled) {
        if (list == nullptr) {
            list = prJsObjectCreateMap(realm);
            prJsWrapperSetInternal(global, kHtmlJsWindowRejected, prJsObjectValue(list));
        }
        prJsCollectionSet(list, prJsObjectValue(promise), reason);
        if (HtmlJsAgent* counted = countedAgent(engine, owner->agent))
            counted->rejected = true;
        return;
    }
    // A promise about to be notified leaves the list.
    if (list != nullptr && prJsCollectionDelete(list, prJsObjectValue(promise)))
        return;
    PrJsObject* outstanding = prJsValueObject(prJsWrapperInternal(global, kHtmlJsWindowOutstanding));
    if (outstanding == nullptr || !prJsCollectionDelete(outstanding, prJsObjectValue(promise)))
        return;
    PrDomEventInit init = prDomEventInitDefault();
    init.timeStamp = prClockNow(prJsRealmClock(realm));
    PrJsObject* event = rejectionEvent(engine, realm, "rejectionhandled", &init, prJsObjectValue(promise), reason);
    queueRejectionTask(engine, owner, window, prJsObjectValue(event));
}

// Notifies the realm's window about the rejected promises of `list`, which a checkpoint found
// (html/#notify-about-rejected-promises): for each that is still unhandled, an unhandledrejection event, a report if no
// listener canceled it, and a place among the outstanding rejected promises if it is still unhandled after.
void notifyRejected(HtmlJsEngine* engine, HtmlJsRealm* realm, PrHtmlWindow* window, PrJsObject* list) {
    PrJsRealm* jsRealm = realm->realm;
    PrJsObject* global = prJsRealmGlobal(jsRealm);
    PrDomEventInit init = prDomEventInitDefault();
    init.cancelable = true;
    PrJsValue promise = prJsUndefined();
    PrJsValue reason = prJsUndefined();
    while (prJsCollectionTakeFirst(list, &promise, &reason)) {
        if (prJsPromiseIsHandled(prJsValueObject(promise)))
            continue;
        init.timeStamp = prClockNow(prJsRealmClock(jsRealm));
        PrJsObject* event = rejectionEvent(engine, jsRealm, "unhandledrejection", &init, promise, reason);
        void* handle = prJsValueHandle(prJsObjectValue(event), &engine->classes[HtmlJsClass_PromiseRejectionEvent]);
        PrHtmlPromiseRejectionEvent* rejection = prHtmlPromiseRejectionEventQuery(static_cast<PrDomEvent*>(handle));
        // A rejection that no listener handled goes to the host's report alone, never to error listeners.
        if (prHtmlWindowNotifyRejection(window, rejection)) {
            PrRawString text = exceptionText(jsRealm, reason);
            reportToHost(engine, jsRealm, reason, prRawStringView(&text));
            prRawStringReset(&text);
        }
        if (!prJsPromiseIsHandled(prJsValueObject(promise))) {
            PrJsObject* outstanding = prJsValueObject(prJsWrapperInternal(global, kHtmlJsWindowOutstanding));
            if (outstanding == nullptr) {
                outstanding = prJsObjectCreateWeakMap(jsRealm);
                prJsWrapperSetInternal(global, kHtmlJsWindowOutstanding, prJsObjectValue(outstanding));
            }
            prJsCollectionSet(outstanding, promise, reason);
        }
    }
}

// Takes the first of the window's rejection tasks' entries, and notifies about its promises or fires its event.
void rejectionTaskRun(void* data) {
    RejectionTask* task = static_cast<RejectionTask*>(data);
    if (task->liveness->alive) {
        HtmlJsRealm* realm = task->realm;
        PrJsRealm* jsRealm = realm->realm;
        PrJsHeap* heap = prJsRealmHeap(jsRealm);
        uint32_t scope = prJsScopeBegin(heap);
        PrJsValue entry = takeRejectionEntry(jsRealm);
        PrHtmlWindow* window = htmlJsRealmWindow(realm);
        void* handle = prJsValueHandle(entry, &realm->engine->classes[HtmlJsClass_PromiseRejectionEvent]);
        if (window != nullptr && handle != nullptr)
            prHtmlWindowNotifyRejection(window, prHtmlPromiseRejectionEventQuery(static_cast<PrDomEvent*>(handle)));
        else if (window != nullptr && prJsValueObject(entry) != nullptr)
            notifyRejected(realm->engine, realm, window, prJsValueObject(entry));
        prJsScopeEnd(heap, scope);
        prJsRealmRelease(jsRealm);
    }
    livenessRelease(task->liveness);
    prMemoryFree(task);
}

// Queues the task that notifies the realm's window about the rejected promises that the checkpoint left it, if any: the
// list that it takes is the window's promises about to be notified, which start empty again
// (html/#notify-about-rejected-promises).
void queueRejections(HtmlJsEngine* engine, HtmlJsRealm* realm) {
    PrHtmlWindow* window = htmlJsRealmWindow(realm);
    if (window == nullptr)
        return;
    PrJsObject* global = prJsRealmGlobal(realm->realm);
    PrJsObject* list = prJsValueObject(prJsWrapperInternal(global, kHtmlJsWindowRejected));
    if (list == nullptr)
        return;
    prJsWrapperSetInternal(global, kHtmlJsWindowRejected, prJsUndefined());
    if (prJsCollectionSize(list) != 0)
        queueRejectionTask(engine, realm, window, prJsObjectValue(list));
}

// Runs a job of the engine's heap, and reports the exception that it threw for its realm. A promise's job runs whatever
// its realm's window has become (html/#hostenqueuepromisejob). The task that another job is has no window to run in
// once its realm's window closes, and drops.
void runJob(HtmlJsEngine* engine, PrJsJob* job) {
    PrJsRealm* realm = prJsJobRealm(job);
    HtmlJsRealm* owner = realm != nullptr ? htmlJsRealmOf(realm) : nullptr;
    if (prJsJobKind(job) != PrJsJobKind_Promise && owner != nullptr && owner != engine->own && owner->page == nullptr) {
        prJsJobDrop(job);
        return;
    }
    prJsJobRun(job);
    if (realm != nullptr && prJsExceptionPending(engine->heap) && !htmlJsReport(engine, realm))
        engine->stopped = true;
}

// A job of a window's realm, as a microtask of the window's agent or a task of the window, which holds the job. The
// job's realm lives while the job is queued, and with it the engine, until the heap goes.
void queuedJobRun(void* PR_NULLABLE data) {
    PrJsJob* job = static_cast<PrJsJob*>(data);
    PrJsRealm* realm = prJsJobRealm(job);
    if (realm == nullptr)
        prJsJobDrop(job);
    else
        runJob(htmlJsRealmOf(realm)->engine, job);
}

void queuedJobDrop(void* PR_NULLABLE data) {
    prJsJobDrop(static_cast<PrJsJob*>(data));
}

// The heap's queue of jobs (PrJsEnqueueJobFn). A promise's job is a microtask of the agent that the realm runs on
// (html/#hostenqueuepromisejob), which is the agent that runs any script that reaches the realm, even once its window
// closes. Another job is a task of the realm's window on the JavaScript engine task source
// (html/#hostenqueuegenericjob, html/#hostenqueuefinalizationregistrycleanupjob). The engine's checkpoint runs the
// others: those of its own realm, and of a realm whose agent no open window of the engine runs on, which may be gone.
void enqueueJob(void* PR_NULLABLE context, PrJsJob* job) {
    HtmlJsEngine* engine = static_cast<HtmlJsEngine*>(context);
    HtmlJsRealm* owner = htmlJsRealmOf(prJsJobRealm(job));
    if (owner == nullptr)
        engine->jobs.push(job);
    else if (prJsJobKind(job) == PrJsJobKind_Promise && countedAgent(engine, owner->agent) != nullptr)
        prDomAgentQueueMicrotask(owner->agent, queuedJobRun, queuedJobDrop, job);
    else if (prJsJobKind(job) != PrJsJobKind_Promise && owner->page != nullptr)
        prHtmlWindowQueueTask(prHtmlPageWindow(owner->page), queuedJobRun, job, queuedJobDrop);
    else
        engine->jobs.push(job);
}

// Runs the jobs of realms on no agent's event loop, and those that they queue, oldest first.
void runEngineJobs(HtmlJsEngine* engine) {
    while (engine->jobsHead != engine->jobs.count) {
        PrJsJob* job = engine->jobs.data[engine->jobsHead++];
        if (engine->jobsHead == engine->jobs.count) {
            engine->jobs.clear();
            engine->jobsHead = 0;
        }
        runJob(engine, job);
    }
}

// Ends a checkpoint of no agent, or of `agent`, one of the engine's: runs the jobs of realms on no agent, queues a task
// for each window of the agent that the checkpoint left rejected promises to notify about, and clears the kept objects
// (html/#perform-a-microtask-checkpoint).
void endCheckpoint(HtmlJsEngine* engine, PrDomAgent* PR_NULLABLE agent) {
    if (!engine->checkpointing) {
        engine->checkpointing = true;
        runEngineJobs(engine);
        engine->checkpointing = false;
    }
    HtmlJsAgent* counted = countedAgent(engine, agent);
    if (counted != nullptr && counted->rejected) {
        counted->rejected = false;
        for (uint32_t i = 0; i < engine->contexts.count; ++i) {
            HtmlJsContext* browsing = engine->contexts.data[i];
            for (uint32_t j = 0; j < browsing->realms.count; ++j) {
                if (browsing->realms.data[j]->agent == agent)
                    queueRejections(engine, browsing->realms.data[j]);
            }
        }
    }
    prJsHeapClearKeptObjects(engine->heap);
}

// The engine's step of its agents' checkpoints (PrDomAgentScript).
void agentCheckpointed(void* PR_NULLABLE context, PrDomAgent* agent) {
    endCheckpoint(static_cast<HtmlJsEngine*>(context), agent);
}

// Whether the engine's script runs on its agents (PrDomAgentScript): their checkpoints wait for it.
bool scriptRunning(void* PR_NULLABLE context) {
    return prJsHeapScriptRunning(static_cast<HtmlJsEngine*>(context)->heap);
}

// Cleans up after running script (html/#clean-up-after-running-script), once the execution context stack is empty:
// performs a microtask checkpoint of each agent that the engine's realms run on, or with none, runs the jobs of the
// engine's own realm. An agent on which another engine's script runs has a stack that is not empty, and that engine's
// cleanup performs its checkpoint. A checkpoint that is running, as one whose microtask ran a callback is, ends itself.
void checkpoint(HtmlJsEngine* engine) {
    // An exception's report comes before the cleanup of its script.
    if (prJsHeapScriptRunning(engine->heap) || engine->reporting != 0)
        return;
    // A checkpoint may add or remove agents, as a job that opens or closes a window does, so each pass finds the next
    // agent among those that the engine counts after the last checkpoint.
    RawArray<PrDomAgent* PR_NONNULL> done;
    for (;;) {
        PrDomAgent* next = nullptr;
        for (uint32_t i = 0; i < engine->agents.count && next == nullptr; ++i) {
            PrDomAgent* agent = engine->agents.data[i].agent;
            if (!done.contains(agent))
                next = agent;
        }
        if (next == nullptr)
            break;
        done.push(next);
        if (!prDomAgentScriptRunning(next))
            prDomAgentPerformMicrotaskCheckpoint(next);
    }
    done.reset();
    if (engine->agents.count == 0)
        endCheckpoint(engine, nullptr);
}

void checkpointHook(void* PR_NULLABLE context) {
    checkpoint(static_cast<HtmlJsEngine*>(context));
}

// Counts a realm that runs on `agent`, and adds the engine's checkpoint to the agent for its first realm.
void addAgent(HtmlJsEngine* engine, PrDomAgent* agent) {
    for (uint32_t i = 0; i < engine->agents.count; ++i) {
        if (engine->agents.data[i].agent == agent) {
            ++engine->agents.data[i].realms;
            return;
        }
    }
    engine->agents.push({.agent = agent, .realms = 1});
    PrDomAgentScript script{.running = scriptRunning, .checkpointed = agentCheckpointed, .context = engine};
    prDomAgentAddScript(agent, &script);
}

// Stops counting a realm that ran on `agent`, and removes the engine's checkpoint from the agent with its last realm.
void removeAgent(HtmlJsEngine* engine, PrDomAgent* agent) {
    for (uint32_t i = 0; i < engine->agents.count; ++i) {
        HtmlJsAgent& counted = engine->agents.data[i];
        if (counted.agent != agent)
            continue;
        if (--counted.realms == 0) {
            prDomAgentRemoveScript(agent, engine);
            engine->agents.erase(i);
        }
        return;
    }
}

bool run(HtmlJsEngine* engine, PrJsRealm* realm, PrStringView source, PrStringView url, uint32_t firstLine = 1) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    uint32_t scope = prJsScopeBegin(heap);
    bool ok = prJsEvaluate(realm, source, url, firstLine, nullptr);
    if (!ok)
        htmlJsReport(engine, realm);
    prJsScopeEnd(heap, scope);
    return ok;
}

// The clock that a realm's clock reads now: its window's, or the engine's for a realm without a window.
const PrClock* realmClockNow(const PrClock* clock) {
    const HtmlJsRealm* realm = static_cast<const HtmlJsRealmClock*>(clock)->realm;
    return realm->page != nullptr ? prHtmlPageClock(realm->page) : realm->engine->desc.clock;
}

// The API base URL of a realm's window (html/#api-base-url): its document's base URL. The engine's own realm has none.
PrRawString realmBaseUrl(void* PR_NULLABLE context) {
    HtmlJsRealm* realm = static_cast<HtmlJsRealm*>(context);
    if (realm->page == nullptr)
        return prRawStringNull();
    return prDomNodeBaseUri(prDomDocumentAsNode(prHtmlWindowDocument(prHtmlPageWindow(realm->page))));
}

// The window's child navigables, which its WindowProxy has as its own read-only index properties
// (html/#windowproxy-getownproperty): each one's WindowProxy.
bool windowIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out) {
    PrHtmlWindow* window = prHtmlWindowQuery(static_cast<PrDomEventTarget*>(handle));
    PrHtmlWindow* frame = window != nullptr ? prHtmlWindowFrame(window, index) : nullptr;
    if (frame == nullptr)
        return false;
    *out = htmlJsWindowValue(htmlJsRealmOf(realm), frame);
    return true;
}

// html/#windowproxy: what the WindowProxy of a browsing context presents to script of `realm`, the global of the window
// that the context shows now, or its cross-origin object to a realm whose window is not same origin-domain with it
// (html/#isplatformobjectsameorigin-(-o-)). Null once the context's last window is gone.
PrJsObject* PR_NULLABLE presentWindow(void* handle, PrJsRealm* PR_NULLABLE realm) {
    PrHtmlWindow* window = prHtmlBrowsingContextWindow(static_cast<PrHtmlBrowsingContext*>(handle));
    if (window == nullptr)
        return nullptr;
    // To no realm in particular, the window's own global, which stands for the window to every view of it.
    if (realm == nullptr)
        return prDomJsTargetWrapper(prHtmlWindowAsEventTarget(window));
    HtmlJsRealm* viewer = htmlJsRealmOf(realm);
    if (viewer == nullptr)
        return nullptr;
    PrHtmlWindow* viewerWindow = htmlJsRealmWindow(viewer);
    bool crossOrigin = viewerWindow != nullptr && !prHtmlWindowIsSameOriginDomain(viewerWindow, window);
    return prJsValueObject(crossOrigin ? htmlJsCrossOriginWindow(viewer, window) : htmlJsWindowGlobal(viewer, window));
}

// webidl/#dfn-perform-a-security-check: a window's members other than its cross-origin ones are for script whose window
// is same origin-domain with it, which other script reaches through its WindowProxy or its cross-origin object. A realm
// without a window, as the engine's own is, sees every window as same origin, as presentWindow shows it.
bool windowThisCheck(void* handle, PrJsRealm* realm) {
    PrHtmlWindow* window = prHtmlWindowQuery(static_cast<PrDomEventTarget*>(handle));
    HtmlJsRealm* viewer = htmlJsRealmOf(realm);
    if (window == nullptr || viewer == nullptr || !htmlJsWindowIsCrossOrigin(viewer, window))
        return true;
    return prWebIdlJsThrow(realm, "SecurityError", "The property of a cross-origin object cannot be reached");
}

void browsingContextRetain(void* handle) {
    prHtmlBrowsingContextRetain(static_cast<PrHtmlBrowsingContext*>(handle));
}

void browsingContextRelease(void* handle) {
    prHtmlBrowsingContextRelease(static_cast<PrHtmlBrowsingContext*>(handle));
}

// A WindowProxy keeps the Window that it presents, as its [[Window]] does (html/#windowproxy): the global of the
// window, and so its realm, which a browsing context that is discarded still presents.
void traceWindowProxy(void* handle, PrJsTracer* tracer) {
    PrHtmlWindow* window = prHtmlBrowsingContextWindow(static_cast<PrHtmlBrowsingContext*>(handle));
    PrJsObject* global = window != nullptr ? prDomJsTargetWrapper(prHtmlWindowAsEventTarget(window)) : nullptr;
    if (global != nullptr)
        prJsTracerVisit(tracer, prJsObjectValue(global));
}

// A browsing context's WindowProxy, a forwarding wrapper of the context, which holds a reference to it.
constexpr PrJsHostClass kWindowProxyClass = {
    .name = "WindowProxy",
    .retainFn = browsingContextRetain,
    .releaseFn = browsingContextRelease,
    .traceFn = traceWindowProxy,
    .presentsFn = presentWindow,
};

void realmFree(HtmlJsRealm* realm) {
    htmlJsModulesReset(realm);
    htmlJsConsoleDestroy(realm->console);
    prXhrJsDestroy(realm->xhr);
    prSvgJsDestroy(realm->svg);
    prCanvasJsDestroy(realm->canvas);
    prCssJsDestroy(realm->css);
    prFetchJsDestroy(realm->fetch);
    prDomJsDestroy(realm->dom);
    prMemoryFree(realm);
}

// The heap frees a window's realm that the engine released once script no longer reaches it, and what the engine kept
// for it with it.
void realmFreed(void* PR_NULLABLE context) {
    realmFree(static_cast<HtmlJsRealm*>(context));
}

// The times of a realm's global (PrDomJsTimeFromClockFn): its window's, or for a global that is not a window, from the
// realm's creation.
double realmTimeFromClock(void* PR_NULLABLE context, PrClockTime time) {
    HtmlJsRealm* realm = static_cast<HtmlJsRealm*>(context);
    if (PrHtmlWindow* window = htmlJsRealmWindow(realm))
        return prHtmlPerformanceTimeFromClock(prHtmlWindowPerformance(window), time);
    return prHtmlRelativeCoarseTime(realm->created, time);
}

// Creates a realm with the bindings that every realm has, those of a secure context only if `secure`.
HtmlJsRealm* realmCreate(HtmlJsEngine* engine, bool secure) {
    HtmlJsRealm* realm = allocZeroed<HtmlJsRealm>();
    realm->engine = engine;
    realm->clock.destroyFn = [](PrClock*) {};
    realm->clock.nowFn = [](const PrClock* clock) { return prClockNow(realmClockNow(clock)); };
    realm->clock.systemNowFn = [](const PrClock* clock) { return prClockSystemNow(realmClockNow(clock)); };
    realm->clock.realm = realm;
    const PrJsRealmDesc desc = {
        .insecure = !secure,
        .clock = &realm->clock,
        .hostContext = realm,
        .freedFn = realmFreed,
    };
    realm->realm = prJsRealmCreate(engine->heap, &desc);
    prWebIdlJsBind(realm->realm);
    HtmlJsConsolePrinter printer = {.print = engine->desc.console, .context = engine->desc.context};
    realm->console = htmlJsConsoleDefine(realm->realm, printer);
    prCharsetJsBind(realm->realm);
    prUrlJsBind(realm->realm);
    realm->created = prClockNow(&realm->clock);
    realm->dom = prDomJsCreate(realm->realm, nullptr, realmTimeFromClock, realm);
    PrFetchJsDesc fetch = {.dom = realm->dom, .baseUrl = realmBaseUrl, .formData = htmlJsFormDataBody, .context = realm};
    realm->fetch = prFetchJsCreate(&fetch);
    prWasmJsBind(realm->realm);
    prIntlJsBind(realm->realm);
    // url/#url-class: [LegacyWindowAlias=webkitURL]
    PrJsHeap* heap = engine->heap;
    uint32_t scope = prJsScopeBegin(heap);
    prJsObjectDefine(heap, prJsRealmGlobal(realm->realm), "webkitURL",
        prJsObjectValue(prJsRealmClassConstructor(realm->realm, "URL")),
        PrJsAttribute_Writable | PrJsAttribute_Configurable);
    prJsScopeEnd(heap, scope);
    return realm;
}

// ---------------------------------------------------------------------------------------------------------------------
// Window

HtmlJsRealm* realmOf(void* PR_NULLABLE context) {
    return static_cast<HtmlJsRealm*>(context);
}

// The window that the realm's global is, or null if it is no window.
PrHtmlWindow* PR_NULLABLE globalWindow(HtmlJsEngine* engine, PrJsRealm* realm) {
    void* handle = prJsValueHandle(prJsObjectValue(prJsRealmGlobal(realm)), &engine->classes[HtmlJsClass_Window]);
    return handle != nullptr ? prHtmlWindowQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

bool resultTarget(HtmlJsRealm* realm, PrJsCall* call, PrDomEventTarget* target) {
    return prJsCallReturn(call, prJsObjectValue(prDomJsWrap(realm->dom, target)));
}

// window, self and frames: the window itself.
bool windowSelf(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlWindow* window = htmlJsThisWindow(realm, call);
    return window != nullptr && prJsCallReturn(call, htmlJsWindowValue(realm, window));
}

// The window of the parent browsing context, or the window itself at the top (html/#dom-parent).
bool windowParent(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlWindow* window = htmlJsThisWindow(realm, call);
    if (window == nullptr)
        return false;
    PrHtmlWindow* parent = prHtmlWindowParent(window);
    return prJsCallReturn(call, htmlJsWindowValue(realm, parent != nullptr ? parent : window));
}

// The window of the top-level browsing context (html/#dom-top).
bool windowTop(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlWindow* window = htmlJsThisWindow(realm, call);
    if (window == nullptr)
        return false;
    while (PrHtmlWindow* parent = prHtmlWindowParent(window))
        window = parent;
    return prJsCallReturn(call, htmlJsWindowValue(realm, window));
}

// html/#dom-opener: the WindowProxy of the browsing context's opener, or null.
bool windowOpener(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlWindow* window = htmlJsThisWindow(realm, call);
    return window != nullptr && prJsCallReturn(call, htmlJsBrowsingContextValue(realm, prHtmlWindowOpener(window)));
}

// opener's setter (html/#dom-opener): null disowns the opener, and any other value replaces the attribute with a data
// property of the window.
bool windowSetOpener(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlWindow* window = htmlJsThisWindow(realmOf(context), call);
    if (window == nullptr)
        return false;
    if (!prJsValueIsNull(prJsCallArg(call, 0)))
        return htmlJsReplaceable<"opener">(context, call);
    prHtmlWindowDisownOpener(window);
    return true;
}

// focus() (html/#dom-window-focus), which focuses the window's navigable.
bool windowFocus(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlWindow* window = htmlJsThisWindow(realmOf(context), call);
    return window != nullptr && htmlJsWindowFocus(call, window);
}

// blur() (html/#dom-window-blur), which does nothing, as it once let a window give up the system focus.
bool windowBlur(void* PR_NULLABLE context, PrJsCall* call) {
    return htmlJsThisWindow(realmOf(context), call) != nullptr && prJsCallReturn(call, prJsUndefined());
}

// open(url, target, features) (html/#dom-open).
bool windowOpen(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlWindow* window = htmlJsThisWindow(realm, call);
    return window != nullptr && htmlJsOpenWindow(realm, call, window);
}

// close() (html/#dom-window-close), for a script whose incumbent window may close the window's browsing context.
bool windowClose(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlWindow* window = htmlJsThisWindow(realm, call);
    return window != nullptr && htmlJsWindowClose(realm, call, window);
}

bool windowDocument(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlWindow* window = htmlJsThisWindow(realm, call);
    if (window == nullptr)
        return false;
    PrDomNode* document = prDomDocumentAsNode(prHtmlWindowDocument(window));
    return resultTarget(realm, call, prDomNodeAsEventTarget(document));
}

// What the window calls for a timer, an animation frame request or an idle request, which finds its entry in its table,
// a window's internal value, by its id. The window holds the callback while the request waits, and releases it once the
// request has run or is canceled, which removes the entry.
struct Callback {
    uint32_t references;
    HtmlJsLiveness* liveness;
    HtmlJsEngine* engine;   // valid while the liveness is alive
    PrJsRealm* realm;
    uint32_t table;         // kHtmlJsWindowTimers, kHtmlJsWindowFrames or kHtmlJsWindowIdle
    uint32_t id;
};

PrJsObject* tableOf(PrJsRealm* realm, uint32_t table) {
    return prJsValueObject(prJsWrapperInternal(prJsRealmGlobal(realm), table));
}

// Reads the callback's entry, in the current scope. Returns false if it has none.
bool callbackEntry(Callback* callback, PrJsValue* out) {
    PrJsValue table = prJsObjectValue(tableOf(callback->realm, callback->table));
    return prJsValueIndex(callback->realm, table, callback->id, out) && !prJsValueIsUndefined(*out);
}

void callbackRetain(void* PR_NULLABLE context) {
    ++static_cast<Callback*>(context)->references;
}

void callbackRelease(void* PR_NULLABLE context) {
    Callback* callback = static_cast<Callback*>(context);
    if (--callback->references != 0)
        return;
    if (callback->liveness->alive) {
        PrJsHeap* heap = prJsRealmHeap(callback->realm);
        uint32_t scope = prJsScopeBegin(heap);
        prJsObjectDefineIndex(heap, tableOf(callback->realm, callback->table), callback->id,
            prJsUndefined(), PrJsAttribute_Writable | PrJsAttribute_Configurable);
        prJsScopeEnd(heap, scope);
    }
    livenessRelease(callback->liveness);
    prMemoryFree(callback);
}

// The realm whose global is `window`, whose table keeps the window's callbacks under the ids that the window gives
// them, and in whose global they run (html/#timer-initialisation-steps), whichever realm's script asked: a window's
// callbacks go with it, before its realm can be freed.
HtmlJsRealm* windowRealmOf(HtmlJsRealm* realm, PrHtmlWindow* window) {
    PrJsObject* global = prJsValueObject(htmlJsWindowGlobal(realm, window));
    return htmlJsRealmOf(prJsWrapperRealm(global));
}

// A callback of the window of `owner` (windowRealmOf).
Callback* callbackCreate(HtmlJsRealm* owner, uint32_t table) {
    Callback* callback = allocZeroed<Callback>();
    *callback = {
        .references = 1,
        .liveness = owner->engine->liveness,
        .engine = owner->engine,
        .realm = owner->realm,
        .table = table,
    };
    ++callback->liveness->references;
    return callback;
}

// Stores the callback's entry under the id that the window gave it, where the window's copy of the callback finds it,
// and lets go of the creator's reference.
void callbackStore(Callback* callback, uint32_t id, PrJsValue entry) {
    callback->id = id;
    prJsObjectDefineIndex(prJsRealmHeap(callback->realm), tableOf(callback->realm, callback->table), id,
        entry, PrJsAttribute_Writable | PrJsAttribute_Configurable);
    callbackRelease(callback);
}

// The realm that reports what a callback throws (webidl/#invoke-a-callback-function, html/#report-the-exception): the
// callback's own, which another window's script may have given, or `fallback` for a callback whose realm is gone.
PrJsRealm* callbackReportRealm(PrJsRealm* fallback, PrJsValue callback) {
    PrJsRealm* realm = fallback;
    PrJsObject* object = prJsValueObject(callback);
    if (object != nullptr && !prJsFunctionRealm(fallback, object, &realm)) {
        prJsExceptionTake(prJsRealmHeap(fallback));
        realm = fallback;
    }
    return realm;
}

// Runs a timer's handler, whose entry is an array of the function or source text, then the arguments, in a task of its
// own, which the agent's checkpoint follows.
void timerInvoke(void* PR_NULLABLE context) {
    Callback* timer = static_cast<Callback*>(context);
    if (!timer->liveness->alive)
        return;
    PrJsRealm* realm = timer->realm;
    PrJsHeap* heap = prJsRealmHeap(realm);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsValue entry = prJsUndefined();
    PrJsValue handler = prJsUndefined();
    PrJsValue length = prJsUndefined();
    bool ok = callbackEntry(timer, &entry) &&
        prJsValueObject(entry) != nullptr && prJsValueProperty(realm, entry, "0", &handler) &&
        prJsValueProperty(realm, entry, "length", &length);
    if (ok && prJsValueIsString(handler)) {
        // Source text runs as a script of the timer's window, which runs none where its scripting is disabled, though
        // another window's script set the timer (html/#timer-initialisation-steps, html/#run-a-classic-script).
        PrHtmlWindow* window = htmlJsRealmWindow(htmlJsRealmOf(realm));
        if (window == nullptr || !prHtmlWindowScriptingDisabled(window))
            ok = prJsEvaluate(realm, prJsStringView(handler), "timer", 1, nullptr);
    } else if (ok) {
        uint32_t count = uint32_t(prJsValueNumber(length));
        RawArray<PrJsValue> args;
        for (uint32_t i = 1; ok && i < count; ++i) {
            PrJsValue arg = prJsUndefined();
            ok = prJsValueIndex(realm, entry, i, &arg);
            args.push(arg);
        }
        ok = ok && prJsCall(realm, handler, prJsObjectValue(prJsRealmGlobalThis(realm)), args.data, args.count, nullptr);
        args.reset();
    }
    // A function's exception is its own realm's, and source text's the timer's window's.
    if (!ok && prJsExceptionPending(heap))
        htmlJsReport(timer->engine, prJsValueIsString(handler) ? realm : callbackReportRealm(realm, handler));
    prJsScopeEnd(heap, scope);
}

// Calls an animation frame request's function with the frame's time (html/#run-the-animation-frame-callbacks).
void frameInvoke(void* PR_NULLABLE context, double now) {
    Callback* frame = static_cast<Callback*>(context);
    if (!frame->liveness->alive)
        return;
    PrJsRealm* realm = frame->realm;
    PrJsHeap* heap = prJsRealmHeap(realm);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsValue function = prJsUndefined();
    PrJsValue time = prJsNumber(now);
    bool ok = callbackEntry(frame, &function) &&
        prJsCall(realm, function, prJsObjectValue(prJsRealmGlobalThis(realm)), &time, 1, nullptr);
    if (!ok && prJsExceptionPending(heap))
        htmlJsReport(frame->engine, callbackReportRealm(realm, function));
    prJsScopeEnd(heap, scope);
}

// setTimeout and setInterval, by `repeats` (html/#timer-initialisation-steps).
bool setTimer(void* PR_NULLABLE context, PrJsCall* call, bool repeats) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlWindow* window = htmlJsThisWindow(realm, call);
    if (window == nullptr)
        return false;
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrJsHeap* heap = prJsRealmHeap(jsRealm);
    // A handler that is not a function is source text.
    PrJsValue handler = prJsCallArg(call, 0);
    if (!prJsValueIsCallable(handler)) {
        PrStringView text = {};
        if (!prJsValueToString(jsRealm, handler, &text))
            return false;
        handler = prJsString(heap, text);
    }
    // The timeout is a long, which wraps (webidl/#es-long), and a negative one is none.
    double timeout = 0;
    if (!prJsValueIsUndefined(prJsCallArg(call, 1)) && !webIdlJsToInteger(jsRealm, prJsCallArg(call, 1), 32, true, &timeout))
        return false;
    int32_t milliseconds = timeout > 0 ? int32_t(timeout) : 0;
    // The entry is the handler, then the arguments past the timeout.
    HtmlJsRealm* owner = windowRealmOf(realm, window);
    PrJsObject* entryObject = prJsObjectCreateArray(owner->realm);
    prJsArrayPush(entryObject, handler);
    for (uint32_t i = 2; i < prJsCallArgCount(call); ++i)
        prJsArrayPush(entryObject, prJsCallArg(call, i));
    PrJsValue entry = prJsObjectValue(entryObject);
    Callback* timer = callbackCreate(owner, kHtmlJsWindowTimers);
    PrHtmlTimerHandler timerHandler = {
        .invoke = timerInvoke,
        .context = timer,
        .retain = callbackRetain,
        .release = callbackRelease,
    };
    int32_t id = prHtmlWindowSetTimeout(window, &timerHandler, milliseconds, repeats);
    callbackStore(timer, uint32_t(id), entry);
    return prJsCallReturn(call, prJsNumber(id));
}

// AbortSignal.timeout's timer (dom/#dom-abortsignal-timeout), which holds its signal while it lives, so that the
// signal's listeners and onabort hear the abort. The realm is the window's, whose timers go with it.
struct SignalTimeout {
    uint32_t references;
    HtmlJsLiveness* liveness;
    PrJsRealm* realm;           // valid while the liveness is alive
    PrDomAbortSignal* signal;
};

void signalTimeoutRetain(void* PR_NULLABLE context) {
    ++static_cast<SignalTimeout*>(context)->references;
}

void signalTimeoutRelease(void* PR_NULLABLE context) {
    SignalTimeout* timeout = static_cast<SignalTimeout*>(context);
    if (--timeout->references != 0)
        return;
    prDomEventTargetUnhold(prDomAbortSignalAsEventTarget(timeout->signal));
    livenessRelease(timeout->liveness);
    prMemoryFree(timeout);
}

// Aborts the signal with a TimeoutError, once its time has passed.
void signalTimeoutInvoke(void* PR_NULLABLE context) {
    SignalTimeout* timeout = static_cast<SignalTimeout*>(context);
    if (!timeout->liveness->alive)
        return;
    PrJsHeap* heap = prJsRealmHeap(timeout->realm);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsValue error = prWebIdlJsDomException(timeout->realm, "TimeoutError", "The signal timed out");
    prDomAbortSignalSignalAbort(timeout->signal, &error, prClockNow(prJsRealmClock(timeout->realm)));
    prJsScopeEnd(heap, scope);
}

// A timeout that the heap asked for (PrJsTimeoutFn), as Atomics.waitAsync does, which the window of its realm runs as a
// timer (HostEnqueueTimeoutJob, html/#hostenqueuetimeoutjob).
struct HeapTimeout {
    uint32_t references;
    HtmlJsLiveness* liveness;
    HtmlJsEngine* engine;       // valid while the liveness is alive
    uint64_t id;
};

void heapTimeoutRetain(void* PR_NULLABLE context) {
    ++static_cast<HeapTimeout*>(context)->references;
}

void heapTimeoutRelease(void* PR_NULLABLE context) {
    HeapTimeout* timeout = static_cast<HeapTimeout*>(context);
    if (--timeout->references != 0)
        return;
    livenessRelease(timeout->liveness);
    prMemoryFree(timeout);
}

void heapTimeoutInvoke(void* PR_NULLABLE context) {
    HeapTimeout* timeout = static_cast<HeapTimeout*>(context);
    if (!timeout->liveness->alive)
        return;
    PrJsHeap* heap = timeout->engine->heap;
    uint32_t scope = prJsScopeBegin(heap);
    prJsHeapRunTimeout(heap, timeout->id);
    prJsScopeEnd(heap, scope);
}

// A realm without a window has no timers, and its timeouts never pass.
void scheduleTimeout(void* PR_NULLABLE context, PrJsRealm* realm, uint64_t id, double milliseconds) {
    HtmlJsEngine* engine = static_cast<HtmlJsEngine*>(context);
    HtmlJsRealm* owner = htmlJsRealmOf(realm);
    PrHtmlWindow* window = owner != nullptr ? htmlJsRealmWindow(owner) : nullptr;
    if (window == nullptr)
        return;
    HeapTimeout* timeout = allocZeroed<HeapTimeout>();
    *timeout = {.references = 1, .liveness = engine->liveness, .engine = engine, .id = id};
    ++timeout->liveness->references;
    PrHtmlTimerHandler handler = {
        .invoke = heapTimeoutInvoke,
        .context = timeout,
        .retain = heapTimeoutRetain,
        .release = heapTimeoutRelease,
    };
    prHtmlWindowRunAfterTimeout(window, &handler, milliseconds);
    heapTimeoutRelease(timeout);
}

// AbortSignal.timeout(milliseconds) (dom/#dom-abortsignal-timeout): a signal that aborts with a TimeoutError once the
// window's timers pass `milliseconds`, an [EnforceRange] unsigned long long.
bool abortSignalTimeout(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    double milliseconds = 0;
    if (!prJsValueToNumber(jsRealm, prJsCallArg(call, 0), &milliseconds))
        return false;
    milliseconds = prF64Trunc(milliseconds);
    if (!(milliseconds >= 0 && milliseconds <= 9007199254740991.0))
        return prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "The timeout is outside the range of an unsigned long long");
    PrDomAbortSignal* signal = prDomJsAbortSignal(realm->dom);
    PrJsObject* wrapper = prDomJsWrap(realm->dom, prDomAbortSignalAsEventTarget(signal));
    if (PrHtmlWindow* window = htmlJsRealmWindow(realm)) {
        SignalTimeout* timeout = allocZeroed<SignalTimeout>();
        *timeout = {.references = 1, .liveness = realm->engine->liveness, .realm = jsRealm, .signal = signal};
        ++timeout->liveness->references;
        prDomEventTargetHold(prDomAbortSignalAsEventTarget(signal));
        PrHtmlTimerHandler handler = {
            .invoke = signalTimeoutInvoke,
            .context = timeout,
            .retain = signalTimeoutRetain,
            .release = signalTimeoutRelease,
        };
        prHtmlWindowRunAfterTimeout(window, &handler, milliseconds);
        signalTimeoutRelease(timeout);
    }
    prDomAbortSignalRelease(signal);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

constexpr PrJsMember kAbortSignalMembers[] = {jsStaticOperation("timeout", 1, abortSignalTimeout)};

bool windowSetTimeout(void* PR_NULLABLE context, PrJsCall* call) {
    return setTimer(context, call, false);
}

bool windowSetInterval(void* PR_NULLABLE context, PrJsCall* call) {
    return setTimer(context, call, true);
}

// clearTimeout and clearInterval, which cancel either kind of timer, by an id that is a long (webidl/#es-long), 0 when
// it is not given.
bool windowClearTimer(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlWindow* window = htmlJsThisWindow(realmOf(context), call);
    double id = 0;
    if (window == nullptr || !webIdlJsToInteger(prJsCallRealm(call), prJsCallArg(call, 0), 32, true, &id))
        return false;
    prHtmlWindowClearTimeout(window, int32_t(id));
    return true;
}

// requestAnimationFrame(callback) (html/#dom-animationframeprovider-requestanimationframe).
bool windowRequestAnimationFrame(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlWindow* window = htmlJsThisWindow(realm, call);
    if (window == nullptr)
        return false;
    PrJsValue function = prJsCallArg(call, 0);
    if (!prJsValueIsCallable(function))
        return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "requestAnimationFrame takes a function");
    Callback* frame = callbackCreate(windowRealmOf(realm, window), kHtmlJsWindowFrames);
    PrHtmlFrameRequestCallback frameCallback = {
        .invoke = frameInvoke,
        .context = frame,
        .retain = callbackRetain,
        .release = callbackRelease,
    };
    uint32_t handle = prHtmlWindowRequestAnimationFrame(window, &frameCallback);
    callbackStore(frame, handle, function);
    return prJsCallReturn(call, prJsNumber(handle));
}

bool windowCancelAnimationFrame(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlWindow* window = htmlJsThisWindow(realmOf(context), call);
    uint32_t handle = 0;
    if (window == nullptr || !prJsValueToUint32(prJsCallRealm(call), prJsCallArg(call, 0), &handle))
        return false;
    prHtmlWindowCancelAnimationFrame(window, handle);
    return true;
}

// IdleDeadline (requestidlecallback/#the-idledeadline-interface), which holds its window, whose clock it reads.
struct IdleDeadline {
    PrHtmlWindow* window;
    PrClockTime deadline;
    bool didTimeout;
};

IdleDeadline* deadlineOf(void* handle) {
    return static_cast<IdleDeadline*>(handle);
}

constexpr PrJsHostClass kIdleDeadlineClass = {
    .name = "IdleDeadline",
    .releaseFn = [](void* handle) {
        prDomEventTargetRelease(prHtmlWindowAsEventTarget(deadlineOf(handle)->window));
        prMemoryFree(handle);
    },
};

// timeRemaining(): the time left before the deadline, or 0 for a request whose timeout passed.
bool idleDeadlineTimeRemaining(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = prJsCallThisHandle(call, &kIdleDeadlineClass);
    if (handle == nullptr)
        return false;
    IdleDeadline* deadline = deadlineOf(handle);
    double remaining = deadline->didTimeout ? 0 : prHtmlWindowIdleTimeRemaining(deadline->window, deadline->deadline);
    return prJsCallReturn(call, prJsNumber(remaining));
}

bool idleDeadlineDidTimeout(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = prJsCallThisHandle(call, &kIdleDeadlineClass);
    return handle != nullptr && prJsCallReturn(call, prJsBool(deadlineOf(handle)->didTimeout));
}

constexpr PrJsMember kIdleDeadlineMembers[] = {
    jsOperation("timeRemaining", 0, idleDeadlineTimeRemaining),
    jsAttribute("didTimeout", idleDeadlineDidTimeout),
};

// Calls an idle request's function with an IdleDeadline of the period
// (requestidlecallback/#invoke-idle-callbacks-algorithm).
void idleInvoke(void* PR_NULLABLE context, PrClockTime end, bool didTimeout) {
    Callback* idle = static_cast<Callback*>(context);
    if (!idle->liveness->alive)
        return;
    PrJsRealm* realm = idle->realm;
    PrJsHeap* heap = prJsRealmHeap(realm);
    void* global = prJsValueHandle(prJsObjectValue(prJsRealmGlobal(realm)), &idle->engine->classes[HtmlJsClass_Window]);
    PrHtmlWindow* window = global != nullptr ? prHtmlWindowQuery(static_cast<PrDomEventTarget*>(global)) : nullptr;
    if (window == nullptr)
        return;
    uint32_t scope = prJsScopeBegin(heap);
    IdleDeadline* deadline = allocZeroed<IdleDeadline>();
    *deadline = {.window = window, .deadline = end, .didTimeout = didTimeout};
    prDomEventTargetRetain(prHtmlWindowAsEventTarget(window));
    PrJsValue argument = prJsObjectValue(prJsWrap(realm, &kIdleDeadlineClass, deadline));
    PrJsValue function = prJsUndefined();
    bool ok = callbackEntry(idle, &function) &&
        prJsCall(realm, function, prJsObjectValue(prJsRealmGlobalThis(realm)), &argument, 1, nullptr);
    if (!ok && prJsExceptionPending(heap))
        htmlJsReport(idle->engine, callbackReportRealm(realm, function));
    prJsScopeEnd(heap, scope);
}

// requestIdleCallback(callback, options) (requestidlecallback/#the-requestidlecallback-method).
bool windowRequestIdleCallback(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrHtmlWindow* window = htmlJsThisWindow(realm, call);
    if (window == nullptr)
        return false;
    PrJsValue function = prJsCallArg(call, 0);
    if (!prJsValueIsCallable(function))
        return prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "requestIdleCallback takes a function");
    PrJsValue options = prJsCallArg(call, 1);
    PrJsValue timeoutValue = prJsUndefined();
    uint32_t timeout = 0;
    if (prJsValueObject(options) != nullptr && (!prJsValueProperty(jsRealm, options, "timeout", &timeoutValue) ||
            (!prJsValueIsUndefined(timeoutValue) && !prJsValueToUint32(jsRealm, timeoutValue, &timeout))))
        return false;
    Callback* idle = callbackCreate(windowRealmOf(realm, window), kHtmlJsWindowIdle);
    PrHtmlIdleRequestCallback idleCallback = {
        .invoke = idleInvoke,
        .context = idle,
        .retain = callbackRetain,
        .release = callbackRelease,
    };
    uint32_t handle = prHtmlWindowRequestIdleCallback(window, &idleCallback, timeout);
    callbackStore(idle, handle, function);
    return prJsCallReturn(call, prJsNumber(handle));
}

bool windowCancelIdleCallback(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlWindow* window = htmlJsThisWindow(realmOf(context), call);
    uint32_t handle = 0;
    if (window == nullptr || !prJsValueToUint32(prJsCallRealm(call), prJsCallArg(call, 0), &handle))
        return false;
    prHtmlWindowCancelIdleCallback(window, handle);
    return true;
}

// Stops following the fetch's signal, lets its realm go, and frees the fetch.
void fetchFree(HtmlJsFetch* fetch) {
    prDomAbortSignalRemove(fetch->signal, fetch->abort);
    prDomAbortSignalRelease(fetch->signal);
    prJsRootDestroy(fetch->promise);
    if (fetch->engine != nullptr)
        prJsRealmRelease(fetch->realm->realm);
    prMemoryFree(fetch);
}

// Settles a fetch's promise with `value`, resolved or rejected, and frees the fetch.
void fetchSettle(HtmlJsFetch* fetch, bool resolve, PrJsValue value) {
    // The answered fetch hears no abort. Its root keeps the promise, and its hold the realm, while settling runs
    // script, as resolving with a thenable does, and it is freed after.
    fetch->engine->fetches.removeFirst(fetch);
    prDomAbortSignalRemove(fetch->signal, fetch->abort);
    PrJsRealm* realm = fetch->realm->realm;
    PrJsObject* promise = prJsValueObject(prJsRootValue(fetch->promise));
    if (resolve)
        prJsPromiseResolve(realm, promise, value);
    else
        prJsPromiseReject(realm, promise, value);
    fetchFree(fetch);
}

// The response to a fetch(), or the failure to fetch it, resolves its promise with a Response, or rejects it with a
// TypeError for a network error. A fetch whose engine is gone, or whose client went away, is dropped unsettled.
void fetched(void* PR_NULLABLE context, const PrFetchResult* response) {
    HtmlJsFetch* fetch = static_cast<HtmlJsFetch*>(context);
    HtmlJsEngine* engine = fetch->engine;
    if (engine == nullptr || response->status == PrStatus_Lost) {
        if (engine != nullptr)
            engine->fetches.removeFirst(fetch);
        fetchFree(fetch);
        return;
    }
    HtmlJsRealm* realm = fetch->realm;
    PrJsHeap* heap = engine->heap;
    uint32_t scope = prJsScopeBegin(heap);
    if (response->status == PrStatus_Ok) {
        PrJsObject* wrapper = prFetchJsResponse(realm->fetch, prFetchResponseCreateFromResult(response), fetch->signal);
        fetchSettle(fetch, true, prJsObjectValue(wrapper));
    } else {
        prJsThrowError(realm->realm, PrJsErrorKind_TypeError, "Failed to fetch");
        fetchSettle(fetch, false, prJsExceptionTake(heap));
    }
    prJsScopeEnd(heap, scope);
    checkpoint(engine);
}

// The request's signal aborts while the fetch waits (fetch/#abort-fetch): the fetch stops, and its promise rejects with
// the signal's reason.
void fetchAborted(void* PR_NULLABLE context, PrDomAbortSignal* signal) {
    HtmlJsFetch* fetch = static_cast<HtmlJsFetch*>(context);
    HtmlJsRealm* realm = fetch->realm;
    if (realm->page != nullptr)
        prHtmlPageCancelFetch(realm->page, fetch);
    fetch->abort = 0;
    PrJsHeap* heap = fetch->engine->heap;
    uint32_t scope = prJsScopeBegin(heap);
    fetchSettle(fetch, false, prDomJsAbortSignalReason(realm->dom, signal));
    prJsScopeEnd(heap, scope);
}

// fetch(input, init) (fetch/#dom-global-fetch): fetches the request that `input` and `init` make, as new Request()
// makes it, through the window's browsing context. A request that does not make, a window without a browsing context,
// or a signal that has aborted rejects the promise.
bool windowFetch(void* PR_NULLABLE context, PrJsCall* call) {
    // The window's browsing context fetches, whatever realm the function is of.
    HtmlJsRealm* realm = htmlJsThisWindowRealm(realmOf(context), call);
    if (realm == nullptr)
        return false;
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrJsHeap* heap = prJsRealmHeap(jsRealm);
    PrJsObject* promise = prJsObjectCreatePromise(jsRealm);
    PrFetchRequest* request = nullptr;
    PrDomAbortSignal* signal = nullptr;
    bool ok = prFetchJsRequestRead(realm->fetch, prJsCallArg(call, 0), prJsCallArg(call, 1), &request, &signal);
    PrJsValue reason = prJsUndefined();
    if (ok && prDomAbortSignalAborted(signal))
        reason = prDomJsAbortSignalReason(realm->dom, signal);
    else if (ok && realm->page == nullptr)
        ok = prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "fetch() needs a browsing context");
    PrFetchClientRequest client = {};
    if (ok && prJsValueIsUndefined(reason) &&
            prFetchRequestToClient(request, PrFetchInitiator_Fetch, &client) != PrStatus_Ok)
        ok = prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "The request's body has already been read");
    if (ok && prJsValueIsUndefined(reason)) {
        HtmlJsFetch* fetch = allocZeroed<HtmlJsFetch>();
        prDomAbortSignalRetain(signal);
        prJsRealmRetain(realm->realm);
        *fetch = {
            .engine = realm->engine,
            .realm = realm,
            .promise = prJsRootCreate(heap, prJsObjectValue(promise)),
            .signal = signal,
            .abort = 0,
        };
        if (prHtmlPageFetch(realm->page, &client, fetched, fetch) == PrStatus_Ok) {
            realm->engine->fetches.push(fetch);
            PrDomAbortAlgorithm algorithm = {.invoke = fetchAborted, .context = fetch};
            fetch->abort = prDomAbortSignalAdd(signal, &algorithm);
        } else {
            fetchFree(fetch);
            ok = prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "Invalid URL");
        }
    }
    prFetchRequestRelease(request);
    if (!ok)
        prJsPromiseReject(jsRealm, promise, prJsExceptionTake(heap));
    else if (!prJsValueIsUndefined(reason))
        prJsPromiseReject(jsRealm, promise, reason);
    return prJsCallReturn(call, prJsObjectValue(promise));
}

// queueMicrotask(callback) (html/#dom-queuemicrotask).
bool windowQueueMicrotask(void* PR_NULLABLE context, PrJsCall* call) {
    if (htmlJsThisWindow(realmOf(context), call) == nullptr)
        return false;
    PrJsValue callback = prJsCallArg(call, 0);
    if (!prJsValueIsCallable(callback))
        return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "queueMicrotask takes a function");
    // The job runs in the callback's realm, which reports what it throws.
    prJsRealmEnqueueCall(callbackReportRealm(prJsCallRealm(call), callback), callback);
    return true;
}

// html/#dom-reporterror: reports the value as an exception that no script caught.
bool windowReportError(void* PR_NULLABLE context, PrJsCall* call) {
    // The exception is reported for the window, whatever realm the function is of.
    HtmlJsRealm* realm = htmlJsThisWindowRealm(realmOf(context), call);
    if (realm == nullptr)
        return false;
    reportException(realm->engine, realm->realm, prJsCallArg(call, 0), false);
    return true;
}

// html/#dom-btoa: the base64 of the string's code units, which must each be a byte. Throws an InvalidCharacterError for
// one that is not.
bool windowBtoa(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView text = {};
    if (htmlJsThisWindow(realmOf(context), call) == nullptr || !prJsValueToString(realm, prJsCallArg(call, 0), &text))
        return false;
    RawArray<char> bytes = {};
    for (size_t at = 0; at < text.size;) {
        uint32_t codePoint = 0;
        at += prWtf8Decode(text, at, &codePoint);
        if (codePoint > 0xff) {
            bytes.reset();
            return prWebIdlJsThrow(realm, "InvalidCharacterError", "The string has a character outside Latin-1");
        }
        bytes.push(char(codePoint));
    }
    RawArray<char> encoded = {};
    encoded.resize(uint32_t(prBase64EncodedSize(bytes.count)));
    prBase64Encode({bytes.data, bytes.count}, encoded.data, encoded.count);
    PrJsValue value = prJsString(prJsRealmHeap(realm), {encoded.data, encoded.count});
    bytes.reset();
    encoded.reset();
    return prJsCallReturn(call, value);
}

// html/#dom-atob: the string whose code units are the bytes that the forgiving-base64 text decodes to. Throws an
// InvalidCharacterError for text that does not decode.
bool windowAtob(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView text = {};
    if (htmlJsThisWindow(realmOf(context), call) == nullptr || !prJsValueToString(realm, prJsCallArg(call, 0), &text))
        return false;
    RawArray<char> decoded = {};
    decoded.resize(uint32_t(prBase64DecodedCapacity(text.size)));
    size_t size = 0;
    if (!prBase64Decode(text, decoded.data, decoded.count, &size)) {
        decoded.reset();
        return prWebIdlJsThrow(realm, "InvalidCharacterError", "The string is not base64");
    }
    PrTextBuffer latin1 = {};
    for (size_t i = 0; i < size; ++i)
        prTextBufferAppendCodePoint(&latin1, uint8_t(decoded.data[i]));
    PrJsValue value = prJsString(prJsRealmHeap(realm), prTextBufferView(&latin1));
    decoded.reset();
    prTextBufferReset(&latin1);
    return prJsCallReturn(call, value);
}

PrDomDocument* PR_NULLABLE thisDocument(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kDomJsDocumentClass);
    return handle != nullptr ? prDomDocumentQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

// The window of a document, or null for a document without one (html/#dom-document-defaultview).
bool documentDefaultView(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrDomDocument* document = thisDocument(call);
    if (document == nullptr)
        return false;
    PrHtmlWindow* window = prHtmlDocumentDefaultView(document);
    if (window == nullptr)
        return prJsCallReturn(call, prJsNull());
    return prJsCallReturn(call, htmlJsWindowValue(realm, window));
}

// Sets the call's result to the document's selection, or to null if the document has no browsing context
// (selection-api/#dom-document-getselection).
bool resultSelection(HtmlJsRealm* realm, PrJsCall* call, PrDomDocument* document) {
    if (prHtmlDocumentDefaultView(document) == nullptr)
        return prJsCallReturn(call, prJsNull());
    return prJsCallReturn(call, prJsObjectValue(prDomJsSelection(realm->dom, prDomDocumentSelection(document))));
}

bool documentGetSelection(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomDocument* document = thisDocument(call);
    return document != nullptr && resultSelection(realmOf(context), call, document);
}

// getComputedStyle(elt, pseudoElt) (cssom-1/#dom-window-getcomputedstyle).
bool windowGetComputedStyle(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = realm->realm;
    if (htmlJsThisWindow(realm, call) == nullptr)
        return false;
    PrDomNode* node = prDomJsNodeFromValue(prJsCallArg(call, 0));
    PrDomElement* element = node != nullptr ? prDomElementQuery(prDomNodeAsEventTarget(node)) : nullptr;
    if (element == nullptr)
        return prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "getComputedStyle takes an Element");
    PrJsValue pseudo = prJsCallArg(call, 1);
    PrStringView pseudoElement = {};
    if (!prJsValueIsUndefined(pseudo) && !prJsValueIsNull(pseudo) &&
            !prJsValueToString(jsRealm, pseudo, &pseudoElement))
        return false;
    return prJsCallReturn(call, prCssJsComputedStyle(realm->css, element, pseudoElement));
}

bool windowGetSelection(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlWindow* window = htmlJsThisWindow(realm, call);
    return window != nullptr && resultSelection(realm, call, prHtmlWindowDocument(window));
}

bool documentReadyState(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomDocument* document = thisDocument(call);
    if (document == nullptr)
        return false;
    const PrStringView states[] = {"loading", "interactive", "complete"};
    return prJsCallReturn(call,
        prJsString(prJsRealmHeap(prJsCallRealm(call)), states[prHtmlDocumentReadyState(document)]));
}

// ---------------------------------------------------------------------------------------------------------------------
// DOM parsing and serialization (html/#dom-parsing-and-serialization)

// Supplies DomJsTraits with the DOM binding of a member's realm (dom_js_binding.h).
struct HtmlDom {
    static PrDomJs* dom(void* PR_NULLABLE context) {
        PrDomJs* dom = realmOf(context)->dom;
        PR_ASSERT(dom != nullptr);
        return dom;
    }
};

using ElementTraits = DomJsElementTraits<HtmlDom>;
using ShadowRootTraits = DomJsShadowRootTraits<HtmlDom>;

PrStatus elementInnerHtml(PrDomElement* element, PrRawString* out) {
    return prHtmlSerializeFragment(prDomElementAsNode(element), true, out);
}

PrStatus elementSetInnerHtml(PrDomElement* element, PrStringView markup) {
    return prHtmlSetInnerHtml(prDomElementAsNode(element), markup);
}

PrStatus elementSetHtmlUnsafe(PrDomElement* element, PrStringView markup) {
    return prHtmlSetHtmlUnsafe(prDomElementAsNode(element), markup);
}

PrStatus shadowRootSetHtmlUnsafe(PrDomShadowRoot* shadow, PrStringView markup) {
    return prHtmlSetHtmlUnsafe(prDomShadowRootAsNode(shadow), markup);
}

PrStatus elementInsertAdjacentHtml(PrDomElement* element, PrStringView where, PrStringView markup) {
    PrDomInsertPosition position = 0;
    PrStatus status = prDomInsertPositionParse(where, &position);
    return status == PrStatus_Ok ? prHtmlInsertAdjacentHtml(element, position, markup) : status;
}

PrStatus shadowRootInnerHtml(PrDomShadowRoot* shadow, PrRawString* out) {
    return prHtmlSerializeFragment(prDomShadowRootAsNode(shadow), true, out);
}

PrStatus shadowRootSetInnerHtml(PrDomShadowRoot* shadow, PrStringView markup) {
    return prHtmlSetInnerHtml(prDomShadowRootAsNode(shadow), markup);
}

// pageX, pageY, offsetX, offsetY, layerX and layerY of a MouseEvent
// (cssom-view-1/#extensions-to-the-mouseevent-interface, with the non-standard layerX and layerY), by `Coordinate` in
// that order. An event that the user agent dispatched has the place that its dispatch recorded (PrDomMousePlace), whose
// offset and layer coordinates resolve on their first read during the dispatch. For any other event, the page
// coordinates are the client coordinates plus the scroll of the current realm's window, and the offset and layer
// coordinates are the page coordinates (cssom-view-1/#dom-mouseevent-offsetx).
template <uint32_t Coordinate>
bool mousePlace(void* PR_NULLABLE context, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kDomJsEventClass);
    PrDomMouseEvent* event = prDomMouseEventQuery(static_cast<PrDomEvent*>(handle));
    if (handle == nullptr)
        return false;
    if (event == nullptr)
        return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "Illegal invocation");
    PrDomMousePlace place{};
    bool placed = prDomMouseEventPlace(event, &place);
    bool dispatching = prDomEventPhase(prDomMouseEventAsEvent(event)) != PrDomEventPhase_None;
    if (placed && !place.resolved && Coordinate >= 2 && dispatching) {
        prHtmlMouseEventResolvePlace(event);
        prDomMouseEventPlace(event, &place);
    }
    if (!placed) {
        PrDomMouseEventInit members = prDomMouseEventMembers(event);
        PrHtmlWindow* window = htmlJsRealmWindow(realmOf(context));
        place.pageX = members.clientX + (window != nullptr ? prHtmlWindowScrollX(window) : 0);
        place.pageY = members.clientY + (window != nullptr ? prHtmlWindowScrollY(window) : 0);
        place.offsetX = place.layerX = place.pageX;
        place.offsetY = place.layerY = place.pageY;
    }
    const double values[] = {place.pageX, place.pageY, place.offsetX, place.offsetY, place.layerX, place.layerY};
    return prJsCallReturn(call, prJsNumber(values[Coordinate]));
}

constexpr PrJsMember kMouseEventMembers[] = {
    jsAttribute("pageX", mousePlace<0>),
    jsAttribute("pageY", mousePlace<1>),
    jsAttribute("offsetX", mousePlace<2>),
    jsAttribute("offsetY", mousePlace<3>),
    jsAttribute("layerX", mousePlace<4>),
    jsAttribute("layerY", mousePlace<5>),
};

// The members that DOM parsing adds to Element (html/#dom-parsing-and-serialization), and those of pointer capture
// (pointerevents4/#extensions-to-the-element-interface), whose pointer id is a long. The setters treat null as the
// empty string.
constexpr PrJsMember kElementMembers[] = {
    jsAttribute("innerHTML", jsBind<elementInnerHtml, idl::DomString, ElementTraits>,
        jsBindSetter<elementSetInnerHtml, ElementTraits, idl::NullToEmptyString>),
    jsAttribute("outerHTML", jsBind<prHtmlOuterHtml, idl::DomString, ElementTraits>,
        jsBindSetter<prHtmlSetOuterHtml, ElementTraits, idl::NullToEmptyString>),
    jsOperation("insertAdjacentHTML", 2,
        jsBind<elementInsertAdjacentHtml, JsUndefined, ElementTraits, idl::DomString, idl::DomString>),
    jsOperation("setHTMLUnsafe", 1, jsBind<elementSetHtmlUnsafe, JsUndefined, ElementTraits, idl::DomString>),
    jsOperation("setPointerCapture", 1, jsBind<prHtmlElementSetPointerCapture, JsUndefined, ElementTraits, idl::Long>),
    jsOperation("releasePointerCapture", 1,
        jsBind<prHtmlElementReleasePointerCapture, JsUndefined, ElementTraits, idl::Long>),
    jsOperation("hasPointerCapture", 1, jsBind<prHtmlElementHasPointerCapture, idl::Boolean, ElementTraits, idl::Long>),
};

constexpr PrJsMember kShadowRootMembers[] = {
    jsAttribute("innerHTML", jsBind<shadowRootInnerHtml, idl::DomString, ShadowRootTraits>,
        jsBindSetter<shadowRootSetInnerHtml, ShadowRootTraits, idl::NullToEmptyString>),
    jsOperation("setHTMLUnsafe", 1, jsBind<shadowRootSetHtmlUnsafe, JsUndefined, ShadowRootTraits, idl::DomString>),
};

// A DOMParser has no state. It parses on behalf of the document of its realm's window.
struct DomParser {
    HtmlJsRealm* realm;
};

constexpr PrJsHostClass kDomParserClass = {
    .name = "DOMParser",
    .releaseFn = [](void* handle) { prMemoryFree(handle); },
};

bool domParserConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "DOMParser must be called with new");
    DomParser* parser = allocZeroed<DomParser>();
    parser->realm = realm;
    return prJsCallReturn(call, prJsObjectValue(prJsWrap(realm->realm, &kDomParserClass, parser)));
}

// DOMParser.parseFromString(string, type). `type` must be a DOMParserSupportedType
// (html/#dom-domparser-parsefromstring).
bool domParserParseFromString(void* PR_NULLABLE context, PrJsCall* call) {
    struct SupportedType {
        PrStringView name;
        PrHtmlDomParserSupportedType type;
    };
    constexpr SupportedType kTypes[] = {
        {"text/html", PrHtmlDomParserSupportedType_TextHtml},
        {"text/xml", PrHtmlDomParserSupportedType_TextXml},
        {"application/xml", PrHtmlDomParserSupportedType_ApplicationXml},
        {"application/xhtml+xml", PrHtmlDomParserSupportedType_ApplicationXhtmlXml},
        {"image/svg+xml", PrHtmlDomParserSupportedType_ImageSvgXml},
    };
    HtmlJsRealm* realm = realmOf(context);
    if (prJsCallThisHandle(call, &kDomParserClass) == nullptr)
        return false;
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrStringView source = {};
    PrStringView typeName = {};
    bool ok = prJsValueToString(jsRealm, prJsCallArg(call, 0), &source) &&
        prJsValueToString(jsRealm, prJsCallArg(call, 1), &typeName);
    const SupportedType* type = nullptr;
    for (const SupportedType& candidate : kTypes) {
        if (ok && typeName == candidate.name)
            type = &candidate;
    }
    if (ok && type == nullptr)
        ok = prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "the type is not a DOMParserSupportedType");
    if (ok) {
        PrHtmlWindow* window = prHtmlWindowQuery(static_cast<PrDomEventTarget*>(
            prJsValueHandle(prJsObjectValue(prJsRealmGlobal(jsRealm)), &realm->engine->classes[HtmlJsClass_Window])));
        PrDomDocument* creator = window != nullptr ? prHtmlWindowDocument(window) : nullptr;
        PrDomDocument* document = prHtmlDomParserParseFromString(creator, source, type->type);
        resultTarget(realm, call, prDomNodeAsEventTarget(prDomDocumentAsNode(document)));
        prDomDocumentRelease(document);
    }
    return ok;
}

constexpr PrJsMember kDomParserMembers[] = {jsOperation("parseFromString", 2, domParserParseFromString)};

// An XMLSerializer has no state (DOM-Parsing/#the-xmlserializer-interface).
struct XmlSerializer {
    uint8_t unused;
};

constexpr PrJsHostClass kXmlSerializerClass = {
    .name = "XMLSerializer",
    .releaseFn = [](void* handle) { prMemoryFree(handle); },
};

bool xmlSerializerConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "XMLSerializer must be called with new");
    XmlSerializer* serializer = allocZeroed<XmlSerializer>();
    return prJsCallReturn(call, prJsObjectValue(prJsWrap(realm->realm, &kXmlSerializerClass, serializer)));
}

// serializeToString(root) (DOM-Parsing/#dom-xmlserializer-serializetostring): the XML serialization of the node, which
// need not be well-formed.
bool xmlSerializerSerializeToString(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (prJsCallThisHandle(call, &kXmlSerializerClass) == nullptr)
        return false;
    PrDomNode* node = prDomJsNodeFromValue(prJsCallArg(call, 0));
    if (node == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "The argument is not a Node");
    // A serialization that does not require well-formed nodes fails only past what a buffer holds.
    PrRawString markup = prRawStringNull();
    if (prDomXmlSerialize(node, false, &markup) != PrStatus_Ok)
        return prJsThrowError(realm, PrJsErrorKind_RangeError, "the result is too large");
    PrJsValue result = prJsString(prJsRealmHeap(realm), prRawStringView(&markup));
    prRawStringReset(&markup);
    return prJsCallReturn(call, result);
}

constexpr PrJsMember kXmlSerializerMembers[] = {jsOperation("serializeToString", 1, xmlSerializerSerializeToString)};

// The members of Window (html/#the-window-object), with WindowOrWorkerGlobalScope's and AnimationFrameProvider's. The
// measures of the viewport (cssom-view-1/#extensions-to-the-window-interface).
template <typename T, T (*Fn)(PrHtmlWindow*)>
bool windowMeasure(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlWindow* window = htmlJsThisWindow(realmOf(context), call);
    return window != nullptr && prJsCallReturn(call, prJsNumber(double(Fn(window))));
}

// scroll and scrollTo, and scrollBy, by `Scroll` (cssom-view-1/#dom-window-scroll), each of which completes as it is
// made.
template <void (*Scroll)(PrHtmlWindow*, const PrCssScrollToOptions*)>
bool windowScroll(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlWindow* window = htmlJsThisWindow(realmOf(context), call);
    PrCssScrollToOptions options = {};
    bool ok = window != nullptr && prCssJsScrollToOptionsRead(call, &options);
    if (ok)
        Scroll(window, &options);
    return prJsCallReturn(call, prJsObjectValue(prCssJsScrollPromise(realm, ok)));
}

// cssom-view-1/#dom-window-matchmedia: a new MediaQueryList of the window's environment.
bool windowMatchMedia(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlWindow* window = htmlJsThisWindow(realm, call);
    PrStringView query = {};
    if (window == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &query))
        return false;
    PrCssMediaQueryList* list = prHtmlWindowMatchMedia(window, query);
    PrJsObject* wrapper = prDomJsWrap(realm->dom, prCssMediaQueryListAsEventTarget(list));
    prCssMediaQueryListRelease(list);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

// The [Replaceable] attribute `Name`, whose getter is `Get`.
template <JsName Name, PrJsNativeFn Get>
constexpr PrJsMember replaceable(PrJsMemberFlags flags = 0) {
    return jsAttribute(Name.view(), Get, htmlJsReplaceable<Name>, flags);
}

// The members that script of another origin may use are marked (PrJsMemberFlag_CrossOrigin), as
// html/#crossoriginproperties-(-o-) lists them.
constexpr PrJsMember kWindowMembers[] = {
    jsUnforgeableAttribute("window", windowSelf, nullptr, PrJsMemberFlag_CrossOrigin),
    replaceable<"self", windowSelf>(PrJsMemberFlag_CrossOrigin),
    jsUnforgeableAttribute("document", windowDocument),
    replaceable<"frames", windowSelf>(PrJsMemberFlag_CrossOrigin),
    jsUnforgeableAttribute("top", windowTop, nullptr, PrJsMemberFlag_CrossOrigin),
    jsAttribute("opener", windowOpener, windowSetOpener, PrJsMemberFlag_CrossOrigin),
    jsOperation("open", 0, windowOpen),
    jsOperation("close", 0, windowClose, PrJsMemberFlag_CrossOrigin),
    jsOperation("focus", 0, windowFocus, PrJsMemberFlag_CrossOrigin),
    jsOperation("blur", 0, windowBlur, PrJsMemberFlag_CrossOrigin),
    replaceable<"parent", windowParent>(PrJsMemberFlag_CrossOrigin),
    jsOperation("setTimeout", 1, windowSetTimeout),
    jsOperation("clearTimeout", 0, windowClearTimer),
    jsOperation("setInterval", 1, windowSetInterval),
    jsOperation("clearInterval", 0, windowClearTimer),
    jsOperation("queueMicrotask", 1, windowQueueMicrotask),
    jsOperation("reportError", 1, windowReportError),
    jsOperation("btoa", 1, windowBtoa),
    jsOperation("atob", 1, windowAtob),
    jsOperation("fetch", 1, windowFetch, PrJsMemberFlag_ReturnsPromise),
    jsOperation("requestAnimationFrame", 1, windowRequestAnimationFrame),
    jsOperation("cancelAnimationFrame", 1, windowCancelAnimationFrame),
    jsOperation("requestIdleCallback", 1, windowRequestIdleCallback),
    jsOperation("cancelIdleCallback", 1, windowCancelIdleCallback),
    jsOperation("getSelection", 0, windowGetSelection),
    jsOperation("getComputedStyle", 1, windowGetComputedStyle),
    jsOperation("matchMedia", 1, windowMatchMedia),
    jsOperation("scroll", 0, windowScroll<prHtmlWindowScroll>),
    jsOperation("scrollTo", 0, windowScroll<prHtmlWindowScroll>),
    jsOperation("scrollBy", 0, windowScroll<prHtmlWindowScrollBy>),
    replaceable<"innerWidth", windowMeasure<int32_t, prHtmlWindowInnerWidth>>(),
    replaceable<"innerHeight", windowMeasure<int32_t, prHtmlWindowInnerHeight>>(),
    replaceable<"devicePixelRatio", windowMeasure<double, prHtmlWindowDevicePixelRatio>>(),
    replaceable<"scrollX", windowMeasure<double, prHtmlWindowScrollX>>(),
    replaceable<"scrollY", windowMeasure<double, prHtmlWindowScrollY>>(),
    replaceable<"pageXOffset", windowMeasure<double, prHtmlWindowScrollX>>(),
    replaceable<"pageYOffset", windowMeasure<double, prHtmlWindowScrollY>>(),
};

// The realm of a document's window, whose global the window's wrapper is, or null for a document without one.
PrJsRealm* PR_NULLABLE documentRealm(void* PR_NULLABLE context, PrDomDocument* document) {
    (void)context;
    PrHtmlWindow* window = prHtmlDocumentDefaultView(document);
    PrJsObject* wrapper = window != nullptr ? prDomJsTargetWrapper(prHtmlWindowAsEventTarget(window)) : nullptr;
    return wrapper != nullptr ? prJsWrapperRealm(wrapper) : nullptr;
}

// The document of the window that is the realm's global.
PrDomDocument* PR_NULLABLE windowDocument(void* PR_NULLABLE context) {
    PrHtmlWindow* window = htmlJsRealmWindow(realmOf(context));
    return window != nullptr ? prHtmlWindowDocument(window) : nullptr;
}

// The named properties of the Window's named properties object (html/#named-access-on-the-window-object): the windows
// of its child navigables by name, and its named elements. The window answers an array index itself (windowIndex).
bool windowNamed(void* PR_NULLABLE context, PrJsRealm* jsRealm, PrStringView name, PrJsValue* out) {
    (void)jsRealm;
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlWindow* window = htmlJsRealmWindow(realm);
    if (window == nullptr)
        return false;
    PrHtmlWindow* frame = prHtmlWindowFrameFromName(window, name);
    if (frame != nullptr) {
        *out = htmlJsWindowValue(realm, frame);
        return true;
    }
    PrDomElement* element = prHtmlWindowNamedItem(window, name);
    if (element == nullptr)
        return false;
    *out = prJsObjectValue(prDomJsWrap(realm->dom, prDomElementAsEventTarget(element)));
    return true;
}

// The class of a target that HTML defines: an HTML element, a Performance, a ScreenOrientation, a PreferenceObject or a
// MessagePort.
const PrJsHostClass* PR_NULLABLE targetClassOf(void* PR_NULLABLE context, PrDomEventTarget* target, const PrJsHostClass* base) {
    HtmlJsEngine* engine = static_cast<HtmlJsEngine*>(context);
    if (base == &kDomJsElementClass && prHtmlElementQuery(target) != nullptr)
        return htmlJsElementClass(engine, prDomElementQuery(target));
    if (prHtmlPerformanceQuery(target) != nullptr)
        return &engine->classes[HtmlJsClass_Performance];
    if (prHtmlScreenOrientationQuery(target) != nullptr)
        return &engine->classes[HtmlJsClass_ScreenOrientation];
    if (prHtmlPreferenceObjectQuery(target) != nullptr)
        return &engine->classes[HtmlJsClass_PreferenceObject];
    if (prHtmlMessagePortQuery(target) != nullptr)
        return &engine->classes[HtmlJsClass_MessagePort];
    return htmlJsMediaTargetClass(engine, target);
}

// ---------------------------------------------------------------------------------------------------------------------
// ErrorEvent (html/#errorevent)

PrHtmlErrorEvent* PR_NULLABLE thisErrorEvent(HtmlJsRealm* realm, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &realm->engine->classes[HtmlJsClass_ErrorEvent]);
    return handle != nullptr ? prHtmlErrorEventQuery(static_cast<PrDomEvent*>(handle)) : nullptr;
}

// A DOMString member of an ErrorEventInit (html/#erroreventinit) that is an object, unchanged if it is undefined.
bool initText(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, PrStringView* out) {
    PrJsValue value = prJsUndefined();
    return prJsValueProperty(realm, dictionary, name, &value) &&
        (prJsValueIsUndefined(value) || prJsValueToString(realm, value, out));
}

// An unsigned long member of an ErrorEventInit that is an object, unchanged if it is undefined.
bool initUnsigned(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, uint32_t* out) {
    PrJsValue value = prJsUndefined();
    return prJsValueProperty(realm, dictionary, name, &value) &&
        (prJsValueIsUndefined(value) || prJsValueToUint32(realm, value, out));
}

// ErrorEvent's constructor, the event constructor (dom/#concept-event-constructor) with an ErrorEventInit
// (html/#erroreventinit), whose members are read in lexicographic order, the inherited ones first.
bool errorEventConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "an event's constructor must be called with new");
    PrStringView type = {};
    if (!prJsValueToString(jsRealm, prJsCallArg(call, 0), &type))
        return false;
    PrJsValue dictionary = prJsCallArg(call, 1);
    PrHtmlErrorEventInit init = prHtmlErrorEventInitDefault();
    PrJsValue error = prJsUndefined();
    if (!prDomJsEventInitRead(jsRealm, dictionary, &init.event))
        return false;
    if (prJsValueObject(dictionary) != nullptr && (!initUnsigned(jsRealm, dictionary, "colno", &init.colno) ||
            !prJsValueProperty(jsRealm, dictionary, "error", &error) ||
            !initText(jsRealm, dictionary, "filename", &init.filename) ||
            !initUnsigned(jsRealm, dictionary, "lineno", &init.lineno) ||
            !initText(jsRealm, dictionary, "message", &init.message)))
        return false;
    PrHtmlErrorEvent* event = prHtmlErrorEventCreate(type, &init);
    PrJsObject* wrapper =
        prJsWrap(jsRealm, &realm->engine->classes[HtmlJsClass_ErrorEvent], prHtmlErrorEventAsEvent(event));
    prJsWrapperSetInternal(wrapper, kInternalError, error);
    prDomEventRelease(prHtmlErrorEventAsEvent(event));
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

template <PrStringView (*Fn)(const PrHtmlErrorEvent*)>
bool errorEventText(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlErrorEvent* event = thisErrorEvent(realmOf(context), call);
    return event != nullptr && prJsCallReturn(call, prJsString(prJsRealmHeap(prJsCallRealm(call)), Fn(event)));
}

template <uint32_t (*Fn)(const PrHtmlErrorEvent*)>
bool errorEventNumber(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlErrorEvent* event = thisErrorEvent(realmOf(context), call);
    return event != nullptr && prJsCallReturn(call, prJsNumber(Fn(event)));
}

bool errorEventError(void* PR_NULLABLE context, PrJsCall* call) {
    if (thisErrorEvent(realmOf(context), call) == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call, prJsWrapperInternal(wrapper, kInternalError));
}

// PromiseRejectionEvent's constructor (html/#promiserejectionevent), with a PromiseRejectionEventInit
// (html/#promiserejectioneventinit), whose promise is required.
bool rejectionEventConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "an event's constructor must be called with new");
    PrStringView type = {};
    if (!prJsValueToString(jsRealm, prJsCallArg(call, 0), &type))
        return false;
    PrJsValue dictionary = prJsCallArg(call, 1);
    PrDomEventInit init = prDomEventInitDefault();
    PrJsValue promise = prJsUndefined();
    PrJsValue reason = prJsUndefined();
    if (!prDomJsEventInitRead(jsRealm, dictionary, &init))
        return false;
    // The required promise throws as it is read, before reason is (webidl/#es-dictionary).
    if (prJsValueObject(dictionary) != nullptr && !prJsValueProperty(jsRealm, dictionary, "promise", &promise))
        return false;
    if (prJsValueObject(promise) == nullptr)
        return prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "PromiseRejectionEventInit needs a promise object");
    if (!prJsValueProperty(jsRealm, dictionary, "reason", &reason))
        return false;
    return prJsCallReturn(call, prJsObjectValue(rejectionEvent(realm->engine, jsRealm, type, &init, promise, reason)));
}

// promise and reason, which the event's wrapper holds.
template <uint32_t Internal>
bool rejectionEventMember(void* PR_NULLABLE context, PrJsCall* call) {
    if (prJsCallThisHandle(call, &realmOf(context)->engine->classes[HtmlJsClass_PromiseRejectionEvent]) == nullptr)
        return false;
    return prJsCallReturn(call, prJsWrapperInternal(prJsCallThisWrapper(call), Internal));
}

constexpr PrJsMember kRejectionEventMembers[] = {
    jsAttribute("promise", rejectionEventMember<kInternalPromise>),
    jsAttribute("reason", rejectionEventMember<kInternalReason>),
};

// PageRevealEvent's constructor and viewTransition (html/#pagerevealevent): no view transition runs, so it is null.
bool pageRevealConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "an event's constructor must be called with new");
    PrStringView type = {};
    PrDomEventInit init = prDomEventInitDefault();
    if (!prJsValueToString(jsRealm, prJsCallArg(call, 0), &type) || !prDomJsEventInitRead(jsRealm, prJsCallArg(call, 1), &init))
        return false;
    PrHtmlPageRevealEvent* event = prHtmlPageRevealEventCreate(type, &init);
    PrJsObject* wrapper =
        prJsWrap(jsRealm, &realm->engine->classes[HtmlJsClass_PageRevealEvent], prHtmlPageRevealEventAsEvent(event));
    prDomEventRelease(prHtmlPageRevealEventAsEvent(event));
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

bool pageRevealViewTransition(void* PR_NULLABLE context, PrJsCall* call) {
    if (prJsCallThisHandle(call, &realmOf(context)->engine->classes[HtmlJsClass_PageRevealEvent]) == nullptr)
        return false;
    return prJsCallReturn(call, prJsNull());
}

constexpr PrJsMember kPageRevealEventMembers[] = {jsAttribute("viewTransition", pageRevealViewTransition)};

constexpr PrJsMember kErrorEventMembers[] = {
    jsAttribute("message", errorEventText<prHtmlErrorEventMessage>),
    jsAttribute("filename", errorEventText<prHtmlErrorEventFilename>),
    jsAttribute("lineno", errorEventNumber<prHtmlErrorEventLineno>),
    jsAttribute("colno", errorEventNumber<prHtmlErrorEventColno>),
    jsAttribute("error", errorEventError),
};

// The class of an event that HTML defines.
const PrJsHostClass* PR_NULLABLE eventClassOf(void* PR_NULLABLE context, PrDomEvent* event, const PrJsHostClass* base) {
    (void)base;
    HtmlJsEngine* engine = static_cast<HtmlJsEngine*>(context);
    if (prHtmlErrorEventQuery(event) != nullptr)
        return &engine->classes[HtmlJsClass_ErrorEvent];
    if (prHtmlPopStateEventQuery(event) != nullptr)
        return &engine->classes[HtmlJsClass_PopStateEvent];
    if (prHtmlHashChangeEventQuery(event) != nullptr)
        return &engine->classes[HtmlJsClass_HashChangeEvent];
    if (prHtmlPageTransitionEventQuery(event) != nullptr)
        return &engine->classes[HtmlJsClass_PageTransitionEvent];
    if (prHtmlBeforeUnloadEventQuery(event) != nullptr)
        return &engine->classes[HtmlJsClass_BeforeUnloadEvent];
    if (prHtmlSubmitEventQuery(event) != nullptr)
        return &engine->classes[HtmlJsClass_SubmitEvent];
    if (prHtmlFormDataEventQuery(event) != nullptr)
        return &engine->classes[HtmlJsClass_FormDataEvent];
    if (prHtmlToggleEventQuery(event) != nullptr)
        return &engine->classes[HtmlJsClass_ToggleEvent];
    if (prHtmlCommandEventQuery(event) != nullptr)
        return &engine->classes[HtmlJsClass_CommandEvent];
    if (prHtmlMessageEventQuery(event) != nullptr)
        return &engine->classes[HtmlJsClass_MessageEvent];
    if (prHtmlPromiseRejectionEventQuery(event) != nullptr)
        return &engine->classes[HtmlJsClass_PromiseRejectionEvent];
    if (prHtmlPageRevealEventQuery(event) != nullptr)
        return &engine->classes[HtmlJsClass_PageRevealEvent];
    return nullptr;
}

// Document's partial interface of HTML (html/#the-document-object).
constexpr PrJsMember kDocumentMembers[] = {
    jsAttribute("readyState", documentReadyState),
    jsAttribute("defaultView", documentDefaultView),
    jsOperation("getSelection", 0, documentGetSelection),
};

// URL.createObjectURL (FileAPI/#dfn-createObjectURL): a URL of the window's origin that names a blob until it is
// revoked.
bool urlCreateObjectUrl(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrJsValue object = prJsCallArg(call, 0);
    const PrFetchBlob* blob = prFetchJsBlobFromValue(object);
    // A MediaSource's URL names it for a media element to attach (media-source-2/#mediasource-object-url).
    PrHtmlMediaSource* source = htmlJsMediaSourceFromValue(realmOf(context)->engine, object);
    if (blob == nullptr && source == nullptr)
        return prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "the argument is not a Blob or a MediaSource");
    PrHtmlWindow* window = htmlJsRealmWindow(realmOf(context));
    if (window == nullptr)
        return prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "createObjectURL needs a window");
    PrRawString url = {};
    if (source != nullptr)
        url = prHtmlMediaSourceUrlCreate(window, source);
    else
        url = prHtmlWindowCreateObjectUrl(window, blob);
    PrJsValue value = prJsString(prJsRealmHeap(jsRealm), prRawStringView(&url));
    prRawStringReset(&url);
    return prJsCallReturn(call, value);
}

// URL.revokeObjectURL (FileAPI/#dfn-revokeObjectURL).
bool urlRevokeObjectUrl(void* PR_NULLABLE context, PrJsCall* call) {
    PrStringView url = {};
    if (!prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &url))
        return false;
    if (PrHtmlWindow* window = htmlJsRealmWindow(realmOf(context)))
        prHtmlWindowRevokeObjectUrl(window, url);
    return true;
}

// URL's partial interface of the File API (FileAPI/#creating-revoking).
constexpr PrJsMember kUrlMembers[] = {
    jsStaticOperation("createObjectURL", 1, urlCreateObjectUrl),
    jsStaticOperation("revokeObjectURL", 1, urlRevokeObjectUrl),
};

// Defines Window, whose prototype inherits EventTarget's, and makes the realm's global the window's wrapper. A window
// is its browsing context's WindowProxy to script (prDomJsSetTargetValueFn), and any other target that is no node its
// wrapper.
PrJsValue targetValue(void* PR_NULLABLE context, PrDomEventTarget* target) {
    PrHtmlWindow* window = prHtmlWindowQuery(target);
    return window != nullptr ? htmlJsWindowValue(realmOf(context), window) : prJsUndefined();
}

void bindWindow(HtmlJsRealm* realm, PrHtmlWindow* window) {
    PrJsRealm* jsRealm = realm->realm;
    PrJsHeap* heap = prJsRealmHeap(jsRealm);
    const PrJsHostClass* windowClass = &realm->engine->classes[HtmlJsClass_Window];
    const PrJsClassDesc windowInterface = {
        .name = "Window",
        .parent = "EventTarget",
        .hostClass = windowClass,
        .members = kWindowMembers,
        .memberCount = countOf(kWindowMembers),
        .flags = PrJsClassFlag_Global,
    };
    prJsRealmDefineClass(jsRealm, &windowInterface, realm);
    // The named properties object between Window.prototype and EventTarget.prototype
    // (html/#named-access-on-the-window-object).
    PrJsObject* windowPrototype = prJsRealmClassPrototype(jsRealm, "Window");
    PrJsObject* named = prJsObjectCreateNamedProperties(jsRealm, prJsRealmClassPrototype(jsRealm, "EventTarget"),
        windowNamed, realm);
    prJsObjectDefineSymbol(heap, named, PrJsWellKnownSymbol_ToStringTag, prJsString(heap, "WindowProperties"),
        PrJsAttribute_Configurable);
    prJsObjectSetPrototype(heap, windowPrototype, named);
    htmlJsDefineElements(realm);
    htmlJsDefineForms(realm);
    htmlJsDefineMedia(realm);
    htmlJsDefineDocumentMembers(realm);
    prDomJsAddTargetClassifier(realm->dom, targetClassOf, realm->engine);
    htmlJsDefinePerformance(realm);
    htmlJsDefineWindowMembers(realm);
    htmlJsDefineMessaging(realm);
    htmlJsDefineCustomElements(realm, window);
    const PrJsClassDesc idleDeadline = {
        .name = "IdleDeadline",
        .hostClass = &kIdleDeadlineClass,
        .members = kIdleDeadlineMembers,
        .memberCount = countOf(kIdleDeadlineMembers),
    };
    prJsRealmDefineClass(jsRealm, &idleDeadline, realm);
    // The event handlers of GlobalEventHandlers (html/#globaleventhandlers), which HTMLElement, Document and Window
    // include, and of WindowEventHandlers (html/#windoweventhandlers), which Window includes.
    htmlJsDefineForeignElements(realm);
    prDomJsDefineEventHandlerMixins(realm->dom, "Document", PrDomEventHandlerMixin_Global);
    const PrDomEventHandler documentHandlers[] = {
        PrDomEventHandler_onreadystatechange,
        PrDomEventHandler_onvisibilitychange,
    };
    prDomJsDefineEventHandlers(realm->dom, "Document", documentHandlers, countOf(documentHandlers));
    prDomJsDefineEventHandlerMixins(realm->dom, "Window",
        PrDomEventHandlerMixin_Global | PrDomEventHandlerMixin_Window);
    prDomJsSetGlobalDocumentFn(realm->dom, windowDocument, realm);
    prDomJsSetDocumentRealmFn(realm->dom, documentRealm, realm);
    jsExtendClass(jsRealm, "AbortSignal", kAbortSignalMembers, realm);
    prDomJsSetReportFn(realm->dom, reportCallback, realm->engine);
    const PrJsClassDesc errorEvent = {
        .name = "ErrorEvent",
        .parent = "Event",
        .hostClass = &realm->engine->classes[HtmlJsClass_ErrorEvent],
        .constructor = errorEventConstruct,
        .length = 1,
        .members = kErrorEventMembers,
        .memberCount = countOf(kErrorEventMembers),
    };
    prJsRealmDefineClass(jsRealm, &errorEvent, realm);
    const PrJsClassDesc events[] = {
        {
            .name = "PromiseRejectionEvent",
            .parent = "Event",
            .hostClass = &realm->engine->classes[HtmlJsClass_PromiseRejectionEvent],
            .constructor = rejectionEventConstruct,
            .length = 2,
            .members = kRejectionEventMembers,
            .memberCount = countOf(kRejectionEventMembers),
        },
        {
            .name = "PageRevealEvent",
            .parent = "Event",
            .hostClass = &realm->engine->classes[HtmlJsClass_PageRevealEvent],
            .constructor = pageRevealConstruct,
            .length = 1,
            .members = kPageRevealEventMembers,
            .memberCount = countOf(kPageRevealEventMembers),
        },
    };
    for (const PrJsClassDesc& desc : events)
        prJsRealmDefineClass(jsRealm, &desc, realm);
    prDomJsAddEventClassifier(realm->dom, eventClassOf, realm->engine);
    jsExtendClass(jsRealm, "Document", kDocumentMembers, realm);
    jsExtendClass(jsRealm, "Element", kElementMembers, realm);
    jsExtendClass(jsRealm, "MouseEvent", kMouseEventMembers, realm);
    jsExtendClass(jsRealm, "ShadowRoot", kShadowRootMembers, realm);
    jsExtendClass(jsRealm, "URL", kUrlMembers, realm);
    const PrJsClassDesc domParser = {
        .name = "DOMParser",
        .hostClass = &kDomParserClass,
        .constructor = domParserConstruct,
        .members = kDomParserMembers,
        .memberCount = countOf(kDomParserMembers),
    };
    prJsRealmDefineClass(jsRealm, &domParser, realm);
    const PrJsClassDesc xmlSerializer = {
        .name = "XMLSerializer",
        .hostClass = &kXmlSerializerClass,
        .constructor = xmlSerializerConstruct,
        .members = kXmlSerializerMembers,
        .memberCount = countOf(kXmlSerializerMembers),
    };
    prJsRealmDefineClass(jsRealm, &xmlSerializer, realm);
    prJsRealmSetGlobalHandle(jsRealm, windowClass, prHtmlWindowAsEventTarget(window), PrJsGlobalFlag_WindowProxy);
    // The getters and setters of the window's attributes that a cross-origin object offers, before script can replace
    // them (html/#crossorigingetownpropertyhelper-(-o,-p-)).
    PrJsObject* accessors = prJsObjectCreateInheriting(heap, nullptr);
    constexpr PrStringView kCrossOriginAttributes[] = {
        "window", "self", "location", "closed", "frames", "length", "top", "opener", "parent",
    };
    constexpr PrStringView kParts[] = {"get", "set"};
    for (PrStringView name : kCrossOriginAttributes) {
        PrJsValue key = prJsString(heap, name);
        PrJsValue args[2] = {prJsObjectValue(prJsRealmGlobal(jsRealm)), key};
        PrJsValue descriptor = prJsUndefined();
        if (!prJsReflect(jsRealm, PrJsProxyTrap_GetOwnPropertyDescriptor, args, 2, &descriptor) ||
                prJsValueObject(descriptor) == nullptr) {
            prJsExceptionTake(heap);
            continue;
        }
        for (PrStringView part : kParts) {
            PrJsValue function = prJsUndefined();
            prJsValueProperty(jsRealm, descriptor, part, &function);
            if (!prJsValueIsCallable(function))
                continue;
            PrRawString held = prRawStringCopy(part);
            prRawStringAppend(&held, " ");
            prRawStringAppend(&held, name);
            prJsObjectDefine(heap, accessors, prRawStringView(&held), function, 0);
            prRawStringReset(&held);
        }
    }
    prJsWrapperSetInternal(prJsRealmGlobal(jsRealm), kHtmlJsWindowIdlAccessors, prJsObjectValue(accessors));
    const uint32_t tables[] = {kHtmlJsWindowTimers, kHtmlJsWindowFrames, kHtmlJsWindowIdle};
    for (uint32_t table : tables)
        prJsWrapperSetInternal(prJsRealmGlobal(jsRealm), table,
            prJsObjectValue(prJsObjectCreateInheriting(heap, nullptr)));
    // A window's HTMLDocument is Document's interface object (html/#htmldocument), for historical reasons.
    PrJsObject* document = prJsRealmClassConstructor(jsRealm, "Document");
    prJsObjectDefine(heap, prJsRealmGlobal(jsRealm), "HTMLDocument", prJsObjectValue(document),
        PrJsAttribute_Writable | PrJsAttribute_Configurable);
    htmlJsDefineModules(realm);
}

// ---------------------------------------------------------------------------------------------------------------------
// The host's members that the engine runs

HtmlJsContext* contextOf(void* PR_NULLABLE context) {
    return static_cast<HtmlJsContext*>(context);
}

PrStatus execute(void* context, PrHtmlPage*, const PrHtmlScript* script) {
    HtmlJsContext* browsing = contextOf(context);
    if (browsing->engine == nullptr || browsing->realms.count == 0)
        return PrStatus_Ok;
    // An author's exception is reported. It does not stop the parser.
    HtmlJsRealm* realm = browsing->realms.data[browsing->realms.count - 1];
    if (script->kind == PrHtmlScriptKind_Module) {
        htmlJsRunModule(realm, script->module);
    } else {
        htmlJsRecordClassicScript(realm, script->url, script->baseUrl);
        run(browsing->engine, realm->realm, script->source, script->url, script->line != 0 ? script->line : 1);
    }
    checkpoint(browsing->engine);
    return PrStatus_Ok;
}

// Parses a module script, or a module that one imports, in the window's realm (PrHtmlHost::parseModule).
uint32_t parseModule(void* context, PrHtmlPage*, const PrHtmlScript* script, PrHtmlModuleRequestFn request,
        void* PR_NULLABLE requestContext) {
    HtmlJsContext* browsing = contextOf(context);
    if (browsing->engine == nullptr || browsing->realms.count == 0)
        return 0;
    return htmlJsParseModule(browsing->realms.data[browsing->realms.count - 1], script, request, requestContext);
}

// Compiles an event handler content attribute's body (html/#getting-the-current-value-of-the-event-handler) into a
// function of the window's realm. The scope of an element's handler is the element and then its document, and the
// Window's onerror receives an ErrorEvent's members. A body that does not compile is reported. Runs the script of a
// javascript: URL in the page's realm (html/#evaluate-a-javascript:-url). A string that it completes with is the body
// of a response, in UTF-8, so a lone surrogate is U+FFFD.
bool evaluate(void* context, PrHtmlPage*, PrStringView source, PrRawString* out) {
    HtmlJsContext* browsing = contextOf(context);
    HtmlJsEngine* engine = browsing->engine;
    if (engine == nullptr || browsing->realms.count == 0)
        return false;
    PrJsRealm* realm = browsing->realms.data[browsing->realms.count - 1]->realm;
    PrJsHeap* heap = prJsRealmHeap(realm);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsValue value = prJsUndefined();
    bool isString = false;
    if (!prJsEvaluate(realm, source, "javascript:", 1, &value)) {
        htmlJsReport(engine, realm);
    } else if (prJsValueIsString(value)) {
        PrStringView text = {};
        isString = webIdlJsToUsvString(realm, value, &text);
        if (isString)
            *out = prRawStringCopy(text);
    }
    prJsScopeEnd(heap, scope);
    checkpoint(engine);
    return isString;
}

bool compile(void* context, PrHtmlPage*, PrDomEventTarget* target, PrDomElement* element, PrDomEventHandler handler,
        PrStringView body, PrDomEventHandlerCallback* out) {
    HtmlJsContext* browsing = contextOf(context);
    if (browsing->engine == nullptr || browsing->realms.count == 0)
        return false;
    HtmlJsRealm* realm = browsing->realms.data[browsing->realms.count - 1];
    PrJsRealm* jsRealm = realm->realm;
    PrJsHeap* heap = prJsRealmHeap(jsRealm);
    bool scoped = prDomElementAsEventTarget(element) == target;
    bool error = !scoped && handler == PrDomEventHandler_onerror;
    // The Window's onerror takes an ErrorEvent's members. An SVG element's handler also names its event evt
    // (SVG2/interact.html#EventAttributes), in a statement before the body on its first line, which the body parses
    // with and which keeps the body's lines.
    PrStringView parameters = error ? "event, source, lineno, colno, error" : "event";
    PrTextBuffer source = {};
    if (scoped && prDomElementNamespace(element) == PrDomNamespace_Svg)
        prTextBufferAppend(&source, "var evt = event; ");
    prTextBufferAppend(&source, body);
    uint32_t scope = prJsScopeBegin(heap);
    // An element's handler's scope is its document, its form owner if it has one, and itself.
    PrJsValue scopes[3] = {};
    uint32_t scopeCount = 0;
    if (scoped) {
        PrDomDocument* document = prDomNodeOwnerDocument(prDomElementAsNode(element));
        scopes[scopeCount++] = prJsObjectValue(prDomJsWrap(realm->dom, prDomDocumentAsEventTarget(document)));
        PrHtmlElement* html = prHtmlElementQuery(target);
        if (PrHtmlFormElement* form = html != nullptr ? prHtmlElementForm(html) : nullptr) {
            PrDomElement* owner = prHtmlFormElementAsElement(form);
            scopes[scopeCount++] = prJsObjectValue(prDomJsWrap(realm->dom, prDomElementAsEventTarget(owner)));
        }
        scopes[scopeCount++] = prJsObjectValue(prDomJsWrap(realm->dom, target));
    }
    PrJsValue function = prJsUndefined();
    bool ok = prJsFunctionCreate(jsRealm, parameters, prTextBufferView(&source), scopes, scopeCount, "event handler", 1,
        &function);
    prTextBufferReset(&source);
    if (ok)
        prDomJsEventHandlerCallback(realm->dom, target, function, out);
    else
        htmlJsReport(browsing->engine, jsRealm);
    prJsScopeEnd(heap, scope);
    return ok;
}

PrHtmlHost engineHost(HtmlJsEngine* engine, const PrHtmlHost* host, bool scripting);

// An iframe's browsing context gets the host that the wrapped host gives it, if it gives one, wrapped by the engine in
// turn, so that every iframe has realms of its own.
void frame(void* context, PrHtmlPage* parent, PrHtmlHost* child) {
    HtmlJsContext* browsing = contextOf(context);
    if (browsing->host.frame != nullptr)
        browsing->host.frame(browsing->host.context, parent, child);
    if (browsing->engine != nullptr)
        *child = engineHost(browsing->engine, child, browsing->scripting);
}

// The client of a window's requests and readers (PrXhrClient), whose context is the window: its document's base URL,
// its browsing context's fetches, and its timers. A window whose document its browsing context no longer shows fetches
// nothing.
PrRawString xhrBaseUrl(void* PR_NULLABLE context) {
    PrDomDocument* document = prHtmlWindowDocument(static_cast<PrHtmlWindow*>(context));
    return prDomNodeBaseUri(prDomDocumentAsNode(document));
}

PrStatus xhrFetch(void* PR_NULLABLE context, const PrFetchClientRequest* request, PrFetchResultFn done,
        void* PR_NULLABLE doneContext) {
    PrHtmlPage* page = prHtmlWindowPage(static_cast<PrHtmlWindow*>(context));
    return page != nullptr ? prHtmlPageFetch(page, request, done, doneContext) : PrStatus_Lost;
}

void xhrCancelFetch(void* PR_NULLABLE context, void* PR_NULLABLE doneContext) {
    if (PrHtmlPage* page = prHtmlWindowPage(static_cast<PrHtmlWindow*>(context)))
        prHtmlPageCancelFetch(page, doneContext);
}

int32_t xhrSetTimeout(void* PR_NULLABLE context, const PrXhrTask* task, uint32_t milliseconds) {
    PrHtmlTimerHandler handler = {
        .invoke = task->invoke,
        .context = task->context,
        .retain = task->retain,
        .release = task->release,
    };
    return prHtmlWindowSetTimeout(static_cast<PrHtmlWindow*>(context), &handler, int32_t(milliseconds), false);
}

void xhrClearTimeout(void* PR_NULLABLE context, int32_t id) {
    prHtmlWindowClearTimeout(static_cast<PrHtmlWindow*>(context), id);
}

// A document that a request sends, as the fragment serializing algorithm writes its children, the doctype among them,
// without requiring them to be well-formed, encoded in UTF-8, so that a lone surrogate is U+FFFD
// (xhr/#dom-xmlhttprequest-send).
PrRawString xhrSerializeDocument(void* PR_NULLABLE, PrDomDocument* document) {
    PrRawString markup = prRawStringNull();
    if (prHtmlSerializeFragment(prDomDocumentAsNode(document), false, &markup) != PrStatus_Ok)
        return markup;
    PrTextBuffer scratch = {};
    PrRawString out = prRawStringCopy(prTextBufferUtf8FromWtf8(&scratch, prRawStringView(&markup)));
    prTextBufferReset(&scratch);
    prRawStringReset(&markup);
    return out;
}

// The time now on the clock of the window that is a request's client, which its events carry.
PrClockTime xhrNow(void* PR_NULLABLE context) {
    return prClockNow(prHtmlWindowClock(static_cast<PrHtmlWindow*>(context)));
}

PrXhrClient xhrClient(PrHtmlWindow* window) {
    return {
        .context = window,
        .now = xhrNow,
        .baseUrl = xhrBaseUrl,
        .fetch = xhrFetch,
        .cancelFetch = xhrCancelFetch,
        .setTimeout = xhrSetTimeout,
        .clearTimeout = xhrClearTimeout,
        .serializeDocument = xhrSerializeDocument,
    };
}

// A browsing context's window opens, with a realm of its own whose global is the window, as each window is the global
// of its own realm.
void windowOpened(void* context, PrHtmlPage* page) {
    HtmlJsContext* browsing = contextOf(context);
    if (HtmlJsEngine* engine = browsing->engine) {
        uint32_t scope = prJsScopeBegin(engine->heap);
        // The window's secureness, fixed when its document committed, decides what its realm exposes.
        HtmlJsRealm* realm = realmCreate(engine, prHtmlWindowIsSecureContext(prHtmlPageWindow(page)));
        realm->css = prCssJsCreate(realm->dom);
        prMathMlJsDefine(realm->dom);
        realm->svg = prSvgJsCreate(realm->dom, realm->css);
        realm->canvas = prCanvasJsCreate(realm->dom);
        // The window's wrapper, the realm's global, keeps the window that the client names while the realm lives.
        PrXhrClient client = xhrClient(prHtmlPageWindow(page));
        realm->xhr = prXhrJsCreate(realm->dom, &client);
        realm->agent = prHtmlPageAgent(page);
        htmlJsRealmRunReactions(realm, realm->agent);
        realm->page = page;
        bindWindow(realm, prHtmlPageWindow(page));
        // The realm's global this, and every window that script sees, is a browsing context's WindowProxy.
        prJsRealmSetGlobalThis(realm->realm, prJsValueObject(htmlJsWindowValue(realm, prHtmlPageWindow(page))));
        prDomJsSetTargetValueFn(realm->dom, targetValue, realm);
        browsing->realms.push(realm);
        addAgent(engine, prHtmlPageAgent(page));
        prJsScopeEnd(engine->heap, scope);
        if (engine->desc.realmOpened != nullptr)
            engine->desc.realmOpened(engine->desc.context, realm->realm, page, browsing->host.context);
    }
    if (browsing->host.windowOpened != nullptr)
        browsing->host.windowOpened(browsing->host.context, page);
}

void contextFree(HtmlJsContext* browsing) {
    for (uint32_t i = 0; i < browsing->realms.count; ++i)
        realmFree(browsing->realms.data[i]);
    browsing->realms.reset();
    prMemoryFree(browsing);
}

// The browsing context closes, and its realms stop counting on their agents. Their objects stay in the heap, as other
// realms may still reach them.
void closed(void* context, PrHtmlPage* page) {
    HtmlJsContext* browsing = contextOf(context);
    browsing->closed = true;
    PrHtmlHost host = browsing->host;
    for (uint32_t i = 0; i < browsing->realms.count; ++i)
        browsing->realms.data[i]->page = nullptr;
    if (browsing->engine != nullptr) {
        for (uint32_t i = 0; i < browsing->realms.count; ++i)
            removeAgent(browsing->engine, browsing->realms.data[i]->agent);
    } else {
        contextFree(browsing);
    }
    if (host.closed != nullptr)
        host.closed(host.context, page);
}

// The host's members that the engine passes on, with the host's own context.

void documentCommitted(void* context, PrHtmlPage* page, bool replaces) {
    const PrHtmlHost& host = contextOf(context)->host;
    host.documentCommitted(host.context, page, replaces);
}

// The page's window closes, and the engine releases its realm, which runs nothing more and stops counting on its agent.
// The heap frees it once script no longer reaches it (realmFreed).
void windowClosed(void* context, PrHtmlPage* page) {
    HtmlJsContext* browsing = contextOf(context);
    PrHtmlWindow* window = prHtmlPageWindow(page);
    for (uint32_t i = 0; i < browsing->realms.count; ++i) {
        HtmlJsRealm* realm = browsing->realms.data[i];
        if (browsing->engine == nullptr || htmlJsRealmWindow(realm) != window)
            continue;
        realm->page = nullptr;
        // The closed window's elements react no more (html/#custom-element-reactions).
        prHtmlWindowSetCustomElementHost(window, nullptr);
        removeAgent(browsing->engine, realm->agent);
        browsing->realms.erase(i);
        prJsRealmRelease(realm->realm);
        break;
    }
    const PrHtmlHost& host = browsing->host;
    if (host.windowClosed != nullptr)
        host.windowClosed(host.context, page);
}

// Reports that the window's module scripts cannot finish evaluating, and fails its load.
PrStatus stalled(HtmlJsRealm* realm, PrStringView message) {
    prJsThrowError(realm->realm, PrJsErrorKind_Error, message);
    htmlJsReport(realm->engine, realm->realm);
    return PrStatus_InvalidState;
}

// Waits for the evaluations of the window's module scripts to settle, running the agent's tasks and timers that they
// wait on, then runs the host's own settle.
PrStatus settle(void* context, PrHtmlPage* page) {
    HtmlJsContext* browsing = contextOf(context);
    PrDomAgent* agent = prHtmlWindowAgent(prHtmlPageWindow(page));
    while (browsing->engine != nullptr && browsing->realms.count != 0) {
        HtmlJsEngine* engine = browsing->engine;
        checkpoint(engine);
        HtmlJsRealm* realm = browsing->realms.data[browsing->realms.count - 1];
        if (htmlJsModulesEvaluating(realm) == 0)
            break;
        // An evaluation may wait for an import()'s graph, whose fetches the network posts to the agent.
        double delay = prDomAgentNextTaskDelay(agent);
        bool fetching = prHtmlPageIsFetching(page);
        if (delay < 0 && !fetching)
            return stalled(realm, "module evaluation is pending without a runnable job, timer or fetch");
        const PrHtmlJsEngineDesc& desc = engine->desc;
        if (delay != 0) {
            if (desc.wait != nullptr) {
                if (!desc.wait(desc.context, delay))
                    return PrStatus_Limit;
            } else {
                prThreadSleep(fetching ? 1 : delay);
            }
        }
        // A load that ends in a task, as a streamed load does, waits for its modules as a task that spins the event
        // loop waits.
        if (prDomAgentSpinTask(agent) || delay != 0)
            continue;
        // What is due cannot run inside this task, as a rendering update or a task of a window whose load waits here
        // cannot, so only the network can move the evaluation on.
        if (!fetching)
            return stalled(realm, "module evaluation is pending on work that cannot run while its document loads");
        if (desc.wait != nullptr) {
            if (!desc.wait(desc.context, -1))
                return PrStatus_Limit;
        } else {
            prThreadSleep(1);
        }
    }
    const PrHtmlHost& host = browsing->host;
    return host.settle != nullptr ? host.settle(host.context, page) : PrStatus_Ok;
}

PrDomHostState elementState(void* context, PrHtmlPage* page, const PrDomElement* element, PrDomHostState wanted) {
    const PrHtmlHost& host = contextOf(context)->host;
    return host.elementState(host.context, page, element, wanted);
}

PrHtmlPage* PR_NULLABLE openWindow(void* context, PrHtmlPage* page, const PrHtmlWindowOpening* opening) {
    const PrHtmlHost& host = contextOf(context)->host;
    return host.openWindow(host.context, page, opening);
}

void closeWindow(void* context, PrHtmlPage* page) {
    const PrHtmlHost& host = contextOf(context)->host;
    host.closeWindow(host.context, page);
}

void loaded(void* context, PrHtmlPage* page, PrStatus status) {
    const PrHtmlHost& host = contextOf(context)->host;
    host.loaded(host.context, page, status);
}

void rendered(void* context, PrHtmlPage* page) {
    const PrHtmlHost& host = contextOf(context)->host;
    host.rendered(host.context, page);
}

PrHtmlHost engineHost(HtmlJsEngine* engine, const PrHtmlHost* host, bool scripting) {
    // A browsing context has one set of realms: a host that the engine runs already is not given to it again.
    PR_ASSERT(host->windowOpened != windowOpened);
    HtmlJsContext* browsing = allocZeroed<HtmlJsContext>();
    browsing->engine = engine;
    browsing->host = *host;
    browsing->scripting = scripting;
    engine->contexts.push(browsing);
    PrHtmlHost result = *host;
    result.context = browsing;
    result.execute = scripting ? execute : nullptr;
    result.parseModule = scripting ? parseModule : nullptr;
    result.compile = scripting ? compile : nullptr;
    result.evaluate = scripting ? evaluate : nullptr;
    result.windowOpened = windowOpened;
    result.closed = closed;
    result.frame = frame;
    result.settle = scripting ? settle : host->settle;
    result.windowClosed = windowClosed;
    result.documentCommitted = host->documentCommitted != nullptr ? documentCommitted : nullptr;
    result.openWindow = host->openWindow != nullptr ? openWindow : nullptr;
    result.closeWindow = host->closeWindow != nullptr ? closeWindow : nullptr;
    result.loaded = host->loaded != nullptr ? loaded : nullptr;
    result.elementState = host->elementState != nullptr ? elementState : nullptr;
    result.rendered = host->rendered != nullptr ? rendered : nullptr;
    return result;
}

} // namespace

PrHtmlPromise htmlJsPromise(HtmlJsRealm* realm, PrJsObject* promise) {
    HtmlJsElementPromise* context = allocZeroed<HtmlJsElementPromise>();
    *context = {
        .engine = realm->engine,
        .realm = realm,
        .promise = prJsRootCreate(realm->engine->heap, prJsObjectValue(promise)),
    };
    prJsRealmRetain(realm->realm);
    realm->engine->promises.push(context);
    auto settle = [](void* PR_NULLABLE data, PrStringView rejection) {
        HtmlJsElementPromise* element = static_cast<HtmlJsElementPromise*>(data);
        if (element->engine == nullptr)
            return;
        PrJsRealm* jsRealm = element->realm->realm;
        PrJsHeap* heap = prJsRealmHeap(jsRealm);
        uint32_t scope = prJsScopeBegin(heap);
        PrJsObject* object = prJsValueObject(prJsRootValue(element->promise));
        if (rejection.data == nullptr)
            prJsPromiseResolve(jsRealm, object, prJsUndefined());
        else
            prJsPromiseReject(jsRealm, object, prWebIdlJsDomException(jsRealm, rejection, ""));
        prJsScopeEnd(heap, scope);
    };
    auto release = [](void* PR_NULLABLE data) {
        HtmlJsElementPromise* element = static_cast<HtmlJsElementPromise*>(data);
        if (element->engine != nullptr) {
            element->engine->promises.removeFirst(element);
            prJsRootDestroy(element->promise);
            prJsRealmRelease(element->realm->realm);
        }
        prMemoryFree(element);
    };
    return {.context = context, .settle = settle, .release = release};
}

bool htmlJsReport(HtmlJsEngine* engine, PrJsRealm* realm) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    bool terminates = prJsExceptionTerminates(heap);
    // A termination stays pending while script runs, which stops it, and the outermost caller reports it
    // (prJsExceptionTake).
    if (terminates && prJsHeapScriptRunning(heap))
        return false;
    // The script that threw is still the one running while its exception is reported, so the error's listeners run with
    // no checkpoint between them, and its cleanup comes after them (html/#clean-up-after-running-script).
    ++engine->reporting;
    reportException(engine, realm, prJsExceptionTake(heap), terminates);
    --engine->reporting;
    if (!terminates)
        checkpoint(engine);
    return !terminates;
}

bool htmlJsSerialize(PrJsRealm* realm, PrJsValue value, const PrJsValue* PR_NULLABLE transfer, uint32_t transferCount,
        PrRawString* out) {
    PrJsSerializeStatus status = prJsSerialize(realm, value, transfer, transferCount, out);
    if (status == PrJsSerializeStatus_NotSerializable)
        return prWebIdlJsThrow(realm, "DataCloneError", "The value cannot be cloned");
    return status == PrJsSerializeStatus_Ok;
}

HtmlJsRealm* PR_NULLABLE htmlJsRealmOf(const PrJsRealm* realm) {
    return static_cast<HtmlJsRealm*>(prJsRealmHostContext(realm));
}

HtmlJsRealm* htmlJsThisRealm(PrJsCall* call) {
    HtmlJsRealm* realm = htmlJsRealmOf(prJsWrapperRealm(prJsCallThisWrapper(call)));
    PR_ASSERT(realm != nullptr);
    return realm;
}

PrHtmlWindow* PR_NULLABLE htmlJsRealmWindow(HtmlJsRealm* realm) {
    PrJsValue global = prJsObjectValue(prJsRealmGlobal(realm->realm));
    void* handle = prJsValueHandle(global, &realm->engine->classes[HtmlJsClass_Window]);
    return handle != nullptr ? prHtmlWindowQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

PrHtmlWindow* PR_NULLABLE htmlJsThisWindow(HtmlJsRealm* realm, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &realm->engine->classes[HtmlJsClass_Window]);
    return handle != nullptr ? prHtmlWindowQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

HtmlJsRealm* PR_NULLABLE htmlJsThisWindowRealm(HtmlJsRealm* realm, PrJsCall* call) {
    if (htmlJsThisWindow(realm, call) == nullptr)
        return nullptr;
    PrJsRealm* own = prJsWrapperRealm(prJsCallThisWrapper(call));
    HtmlJsRealm* found = own != nullptr ? htmlJsRealmOf(own) : nullptr;
    return found != nullptr ? found : realm;
}

bool htmlJsWindowIsCrossOrigin(HtmlJsRealm* realm, PrHtmlWindow* window) {
    PrHtmlWindow* viewer = htmlJsRealmWindow(realm);
    return viewer != nullptr && viewer != window && !prHtmlWindowIsSameOriginDomain(viewer, window);
}

bool htmlJsWindowClose(HtmlJsRealm* realm, PrJsCall* call, PrHtmlWindow* window) {
    if (PrHtmlWindow* incumbent = htmlJsIncumbentWindow(realm->engine, call))
        prHtmlWindowClose(window, incumbent);
    return prJsCallReturn(call, prJsUndefined());
}

bool htmlJsWindowFocus(PrJsCall* call, PrHtmlWindow* window) {
    prHtmlWindowFocus(window);
    return prJsCallReturn(call, prJsUndefined());
}

PrHtmlWindow* PR_NULLABLE htmlJsIncumbentWindow(HtmlJsEngine* engine, PrJsCall* call) {
    return globalWindow(engine, prJsCallIncumbentRealm(call));
}

PrHtmlWindow* PR_NULLABLE htmlJsEntryWindow(HtmlJsEngine* engine, PrJsCall* call) {
    return globalWindow(engine, prJsCallEntryRealm(call));
}

PrJsValue htmlJsWindowValue(HtmlJsRealm* realm, PrHtmlWindow* window) {
    return htmlJsBrowsingContextValue(realm, prHtmlWindowBrowsingContext(window));
}

PrJsValue htmlJsBrowsingContextValue(HtmlJsRealm* realm, PrHtmlBrowsingContext* PR_NULLABLE context) {
    return context != nullptr ? prJsObjectValue(prJsWrap(realm->realm, &kWindowProxyClass, context)) : prJsNull();
}

bool htmlJsOpenWindow(HtmlJsRealm* realm, PrJsCall* call, PrHtmlWindow* window) {
    PrJsRealm* jsRealm = prJsCallRealm(call);
    // url is a USVString, and target and features DOMStrings, each with its default when undefined.
    PrStringView arguments[3] = {"", "_blank", ""};
    PrRawString url = prRawStringNull();
    for (uint32_t i = 0; i < 3 && i < prJsCallArgCount(call); ++i) {
        PrJsValue value = prJsCallArg(call, i);
        if (prJsValueIsUndefined(value))
            continue;
        if (i == 0) {
            PrStringView text = {};
            if (!webIdlJsToUsvString(jsRealm, value, &text))
                return false;
            url = prRawStringCopy(text);
            arguments[0] = prRawStringView(&url);
        } else if (!prJsValueToString(jsRealm, value, &arguments[i])) {
            prRawStringReset(&url);
            return false;
        }
    }
    PrHtmlWindow* source = htmlJsEntryWindow(realm->engine, call);
    PrHtmlWindow* opened = nullptr;
    PrStatus status = PrStatus_Ok;
    if (source != nullptr)
        status = prHtmlWindowOpen(window, source, arguments[0], arguments[1], arguments[2], &opened);
    prRawStringReset(&url);
    if (status != PrStatus_Ok)
        return prWebIdlJsThrow(jsRealm, "SyntaxError", "The URL does not parse");
    return prJsCallReturn(call, opened != nullptr ? htmlJsWindowValue(realm, opened) : prJsNull());
}

PrJsValue htmlJsWindowGlobal(HtmlJsRealm* realm, PrHtmlWindow* window) {
    // Each window's wrapper is its own realm's global, which the heap finds by the window.
    return prJsObjectValue(prDomJsWrap(realm->dom, prHtmlWindowAsEventTarget(window)));
}

} // namespace pr_impl

using namespace pr_impl;

struct PrHtmlJsEngine : HtmlJsEngine {};

PrHtmlJsEngine* prHtmlJsEngineCreate(const PrHtmlJsEngineDesc* desc) {
    PrHtmlJsEngine* engine = allocZeroed<PrHtmlJsEngine>();
    engine->desc = *desc;
    engine->heap = prJsHeapCreate(desc->clock);
    prJsHeapSetRejectionTracker(engine->heap, trackRejection, engine);
    prJsHeapSetEnqueueJobFn(engine->heap, enqueueJob, engine);
    // Each callback that the user agent runs, a listener's or an observer's, ends in a checkpoint
    // (html/#clean-up-after-running-a-callback).
    prJsHeapSetScriptEndFn(engine->heap, checkpointHook, engine);
    prJsHeapSetHostClearsKeptObjects(engine->heap, true);
    prJsHeapSetTimeoutFn(engine->heap, scheduleTimeout, engine);
    const PrJsHostClass* eventTarget = &kDomJsEventTargetClass;
    engine->classes[HtmlJsClass_Window] = {
        .name = "Window",
        .parent = eventTarget,
        .retainFn = eventTarget->retainFn,
        .releaseFn = eventTarget->releaseFn,
        .traceFn = eventTarget->traceFn,
        .wrapperSlotFn = eventTarget->wrapperSlotFn,
        .indexFn = windowIndex,
        .thisCheckFn = windowThisCheck,
    };
    // Each other class is its DOM class's, by another name.
    struct Derived {
        HtmlJsClass kind;
        PrStringView name;
        const PrJsHostClass* base;
    };
    constexpr Derived kDerived[] = {
        {HtmlJsClass_Element, "HTMLElement", &kDomJsElementClass},
        {HtmlJsClass_Performance, "Performance", &kDomJsEventTargetClass},
        {HtmlJsClass_ScreenOrientation, "ScreenOrientation", &kDomJsEventTargetClass},
        {HtmlJsClass_PreferenceObject, "PreferenceObject", &kDomJsEventTargetClass},
        {HtmlJsClass_MessagePort, "MessagePort", &kDomJsEventTargetClass},
        {HtmlJsClass_ErrorEvent, "ErrorEvent", &kDomJsEventClass},
        {HtmlJsClass_PopStateEvent, "PopStateEvent", &kDomJsEventClass},
        {HtmlJsClass_HashChangeEvent, "HashChangeEvent", &kDomJsEventClass},
        {HtmlJsClass_PageTransitionEvent, "PageTransitionEvent", &kDomJsEventClass},
        {HtmlJsClass_BeforeUnloadEvent, "BeforeUnloadEvent", &kDomJsEventClass},
        {HtmlJsClass_SubmitEvent, "SubmitEvent", &kDomJsEventClass},
        {HtmlJsClass_FormDataEvent, "FormDataEvent", &kDomJsEventClass},
        {HtmlJsClass_ToggleEvent, "ToggleEvent", &kDomJsEventClass},
        {HtmlJsClass_CommandEvent, "CommandEvent", &kDomJsEventClass},
        {HtmlJsClass_MessageEvent, "MessageEvent", &kDomJsEventClass},
        {HtmlJsClass_PromiseRejectionEvent, "PromiseRejectionEvent", &kDomJsEventClass},
        {HtmlJsClass_PageRevealEvent, "PageRevealEvent", &kDomJsEventClass},
        {HtmlJsClass_FormControlsCollection, "HTMLFormControlsCollection", &kDomJsHtmlCollectionClass},
        {HtmlJsClass_OptionsCollection, "HTMLOptionsCollection", &kDomJsHtmlCollectionClass},
        {HtmlJsClass_RadioNodeList, "RadioNodeList", &kDomJsNodeListClass},
    };
    for (const Derived& derived : kDerived) {
        engine->classes[derived.kind] = jsDerivedClass(*derived.base, derived.base, derived.name);
    }
    htmlJsElementClasses(engine);
    htmlJsFormClasses(engine);
    htmlJsMediaClasses(engine);
    htmlJsMessageClasses(engine);
    engine->liveness = allocZeroed<HtmlJsLiveness>();
    *engine->liveness = {.references = 1, .alive = true};
    uint32_t scope = prJsScopeBegin(engine->heap);
    engine->own = realmCreate(engine, true);
    prJsScopeEnd(engine->heap, scope);
    if (desc->realmOpened != nullptr)
        desc->realmOpened(desc->context, engine->own->realm, nullptr, nullptr);
    return engine;
}

void prHtmlJsEngineDestroy(PrHtmlJsEngine* PR_NULLABLE engine) {
    if (engine == nullptr)
        return;
    engine->liveness->alive = false;
    prJsHeapSetScriptEndFn(engine->heap, nullptr, nullptr);
    for (uint32_t i = engine->jobsHead; i < engine->jobs.count; ++i)
        prJsJobDrop(engine->jobs.data[i]);
    engine->jobs.reset();
    for (uint32_t i = 0; i < engine->agents.count; ++i)
        prDomAgentRemoveScript(engine->agents.data[i].agent, engine);
    engine->agents.reset();
    // A fetch that has not been answered lets its promise go with the heap, and is freed once its client answers.
    for (uint32_t i = 0; i < engine->fetches.count; ++i) {
        HtmlJsFetch* fetch = engine->fetches.data[i];
        prJsRootDestroy(fetch->promise);
        fetch->promise = nullptr;
        fetch->engine = nullptr;
        prDomAbortSignalRemove(fetch->signal, fetch->abort);
        fetch->abort = 0;
    }
    engine->fetches.reset();
    // An element's promise that it has not released lets its promise go with the heap, and is freed once the element
    // releases it.
    for (uint32_t i = 0; i < engine->promises.count; ++i) {
        HtmlJsElementPromise* element = engine->promises.data[i];
        prJsRootDestroy(element->promise);
        element->promise = nullptr;
        element->engine = nullptr;
    }
    engine->promises.reset();
    // A window that outlives the heap keeps its registry, without the host whose values the heap held.
    for (uint32_t i = 0; i < engine->contexts.count; ++i) {
        HtmlJsContext* browsing = engine->contexts.data[i];
        for (uint32_t j = 0; j < browsing->realms.count; ++j) {
            if (PrHtmlWindow* window = htmlJsRealmWindow(browsing->realms.data[j]))
                prHtmlWindowSetCustomElementHost(window, nullptr);
        }
    }
    prJsHeapDestroy(engine->heap);
    realmFree(engine->own);
    // A browsing context that has closed goes now, and the others go as they close.
    for (uint32_t i = 0; i < engine->contexts.count; ++i) {
        HtmlJsContext* browsing = engine->contexts.data[i];
        browsing->engine = nullptr;
        if (browsing->closed)
            contextFree(browsing);
    }
    engine->contexts.reset();
    livenessRelease(engine->liveness);
    prMemoryFree(engine);
}

PrJsHeap* prHtmlJsEngineHeap(PrHtmlJsEngine* engine) {
    return engine->heap;
}

void prHtmlJsEngineSetLanguages(PrHtmlJsEngine* engine, PrStringView languages) {
    prIntlJsSetLanguages(engine->heap, languages);
}

void prHtmlJsEngineSetTimeZone(PrHtmlJsEngine* engine, PrTimeZone zone) {
    prJsHeapSetLocalTimeZone(engine->heap, zone);
}

PrJsRealm* prHtmlJsEngineRealm(PrHtmlJsEngine* engine) {
    return engine->own->realm;
}

PrHtmlHost prHtmlJsEngineHost(PrHtmlJsEngine* engine, const PrHtmlHost* host, bool scripting) {
    return engineHost(engine, host, scripting);
}

bool prHtmlJsEngineCheckpoint(PrHtmlJsEngine* engine) {
    checkpoint(engine);
    bool ok = !engine->stopped;
    engine->stopped = false;
    return ok;
}

bool prHtmlJsEngineRun(PrHtmlJsEngine* engine, PrJsRealm* realm, PrStringView source, PrStringView url) {
    return run(engine, realm, source, url);
}

bool prHtmlJsEngineMessageJson(PrHtmlJsEngine* engine, PrStringView serialized, PrRawString* out) {
    *out = prRawStringNull();
    PrJsRealm* realm = engine->own->realm;
    PrJsHeap* heap = prJsRealmHeap(realm);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsValue value = prJsUndefined();
    PrJsValue json = prJsUndefined();
    PrStringView text = {};
    bool ok = prJsDeserialize(realm, serialized, nullptr, 0, &value) && prJsJsonStringify(realm, value, &json) &&
        prJsValueIsString(json) && prJsValueToString(realm, json, &text);
    if (ok)
        *out = prRawStringCopy(text);
    else if (prJsExceptionPending(heap))
        prJsExceptionTake(heap);
    prJsScopeEnd(heap, scope);
    return ok;
}
