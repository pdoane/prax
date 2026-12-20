// The scripts of HTML documents, run by lib/js: a realm for each window, whose global object is the window.
//
// html - https://html.spec.whatwg.org/multipage/webappapis.html

#pragma once

#include "pr/html_page.h"
#include "pr/js.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The level of a console message (console/#loglevel-severity).
enum {
    PrHtmlJsConsoleLevel_Log,
    PrHtmlJsConsoleLevel_Info,
    PrHtmlJsConsoleLevel_Warn,
    PrHtmlJsConsoleLevel_Error,
    PrHtmlJsConsoleLevel_Debug,
};
typedef uint8_t PrHtmlJsConsoleLevel;

// What an engine runs scripts with. The callbacks receive `context`.
typedef struct PrHtmlJsEngineDesc {
    void* PR_NULLABLE context;

    // The clock that the engine's heap times its collections on, and that its own realm and the realms of closed
    // windows read. A window's realm reads its window's clock. It must outlive the engine.
    const PrClock* clock;

    // Called once for each realm, with its bindings defined, to add what the application gives scripts. A window's
    // realm has the window as its global, and is opened before the window's document loads; `page` is its browsing
    // context's, and `hostContext` is the context of the host that the browsing context was created with
    // (prHtmlJsEngineHost). The engine's own realm (prHtmlJsEngineRealm) has neither.
    void (*PR_NULLABLE realmOpened)(void* PR_NULLABLE context, PrJsRealm* realm, PrHtmlPage* PR_NULLABLE page,
        void* PR_NULLABLE hostContext);

    // Called with an exception that no script caught, as text (html/#report-an-exception): its stack, which names where
    // script came to it, or for a value without one, the value as a string. Null reports nothing.
    void (*PR_NULLABLE report)(void* PR_NULLABLE context, PrJsRealm* realm, PrStringView text);

    // Called with each message of a realm's console, formatted (console/#printer), with its level and the depth of the
    // console's group stack. Null prints nothing.
    void (*PR_NULLABLE console)(void* PR_NULLABLE context, PrJsRealm* realm, PrHtmlJsConsoleLevel level, uint32_t depth,
        PrStringView text);

    // Waits for what a module's evaluation waits on before its document can finish loading: `delay` milliseconds for a
    // timer, or, while the browsing context fetches, until a task is posted to the agent (prDomAgentPost). The delay is
    // negative if no timer is due. Returns false if the host stops waiting, as one that has passed its deadline does,
    // which leaves the evaluation pending and its document unfinished. Null sleeps for a timer, and polls for a fetch
    // every millisecond.
    bool (*PR_NULLABLE wait)(void* PR_NULLABLE context, double delay);
} PrHtmlJsEngineDesc;

// One heap, with a realm for each window that it runs scripts for, and one of its own outside any window.
typedef struct PrHtmlJsEngine PrHtmlJsEngine;

// Creates an engine, which runs the browsing contexts of one agent.
PrHtmlJsEngine* prHtmlJsEngineCreate(const PrHtmlJsEngineDesc* desc);

// Destroys the engine's heap. The browsing contexts that it runs scripts for are destroyed after it; their hosts run no
// scripts once the engine is gone.
void prHtmlJsEngineDestroy(PrHtmlJsEngine* PR_NULLABLE engine);

// The engine's heap, whose interrupt the host may set (prJsHeapSetInterrupt).
PrJsHeap* prHtmlJsEngineHeap(PrHtmlJsEngine* engine);

// Sets the user's preferred languages, which give the default locale of Intl in every realm of the engine
// (prIntlJsSetLanguages), as the host's languages change: canonical locale identifiers, most preferred first, joined by
// commas, as prLocaleIdListCanonicalize gives them. A window's navigator reads its page's own (prHtmlPageSetLanguages).
void prHtmlJsEngineSetLanguages(PrHtmlJsEngine* engine, PrStringView languages);

// Sets the local time zone of the engine's dates, and Intl's default time zone (prJsHeapSetLocalTimeZone), as the
// system's zone changes: UTC until the host sets one.
void prHtmlJsEngineSetTimeZone(PrHtmlJsEngine* engine, PrTimeZone zone);

// The engine's realm outside any window, which runs the application's own scripts.
PrJsRealm* prHtmlJsEngineRealm(PrHtmlJsEngine* engine);

// Returns `host` with the engine running its browsing context's scripts, in a realm for each window. The result's
// execute, parseModule, compile, evaluate, windowOpened, closed, frame and settle are the engine's: settle waits for
// the evaluations of the window's module scripts before the load event, and windowOpened, closed, frame and settle then
// call `host`'s own, if it has one. The frame calls `host`'s frame before the engine wraps the iframe's host, so every
// iframe has realms of its own, and `host`'s frame must not give the iframe's host to the engine itself. Its other
// members pass on to `host`'s. If `scripting` is false, the result runs no scripts.
PrHtmlHost prHtmlJsEngineHost(PrHtmlJsEngine* engine, const PrHtmlHost* host, bool scripting);

// Performs a microtask checkpoint (html/#perform-a-microtask-checkpoint) of each agent that the engine's windows run
// on, and runs the jobs of the realms on none, as the engine's own: reports what each job throws. Returns false if a
// job stopped script, as an interrupt does, since the last call, wherever the job ran.
bool prHtmlJsEngineCheckpoint(PrHtmlJsEngine* engine);

// Runs `source` in `realm`, one of the engine's, as a classic script from `url`, and reports an exception it throws.
// Returns false if it threw.
bool prHtmlJsEngineRun(PrHtmlJsEngine* engine, PrJsRealm* realm, PrStringView source, PrStringView url);

// Reads `serialized`, a message's data as a script of the engine's serialized it (prHtmlMessageEventSerializedData),
// and writes the value as JSON to `out` (JSON.stringify), which the caller releases with prRawStringReset. This is how
// a host that runs no script of its own reads what a document's scripts post to it. Returns false, and writes the null
// string, if the bytes do not deserialize without the ports that a message may transfer, the value has no JSON (as
// undefined has none), or the serialization throws.
bool prHtmlJsEngineMessageJson(PrHtmlJsEngine* engine, PrStringView serialized, PrRawString* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
