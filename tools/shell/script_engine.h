// The JavaScript engine that runs the page host's scripts, on lib/js with the bindings that lib/html/js runs pages
// with. It gives every realm the shell's functions: print(...), readFile(path), counters(), stopRun() and
// sendInput(events), the last two of a page's realm, and a page's realm the TestUtils namespace
// (testutils/#the-testutils-namespace).

#pragma once

#include "pr/html_js.h"
#include "pr/html_page.h"
#include "pr/time_zone.h"

#include "tools/shell/page_host.h"

#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

PR_ASSUME_NONNULL_BEGIN

namespace page_host {

// What the engine asks of the page host.
class ScriptShell {
public:
    // A realm opened, with the shell's functions: a window's of `page`, which `htmlPage` presents, or with both null
    // the engine's realm outside any page.
    virtual void realmOpened(Page* PR_NULLABLE page, PrJsRealm* realm, PrHtmlPage* PR_NULLABLE htmlPage) = 0;

    // The page said that it is done (stopRun()).
    virtual void stopPage(Page* page) = 0;

    // The page sent input (sendInput), a list of events as JSON. Returns false, with `error` saying why, if the list is
    // not one; the engine then throws a TypeError with it. Otherwise the engine resolves the promise that it returned
    // when the shell has dispatched the input (ScriptEngine::resolveInput).
    virtual bool sendInput(Page* page, PrStringView events, std::string* error) = 0;

    // Returns true once the run is past its deadline, which stops the running script.
    virtual bool pastDeadline() = 0;

    // Waits for what a module waits on, `delay` milliseconds or the network. Returns false if the run must stop
    // waiting.
    virtual bool waitForModule(double delay) = 0;

protected:
    ~ScriptShell() = default;
};

// What a realm's functions are called with: the engine, and the page whose window the realm has, if any.
struct ScriptBinding;

// A collection that TestUtils.gc() asked for, which a task of its page's agent performs.
struct ScriptCollection;

// The engine that runs the pages' scripts, with the shell's functions in every realm.
class ScriptEngine {
public:
    // Creates an engine that asks `shell`, whose realms that have no page run on `clock`, which outlives the engine.
    ScriptEngine(ScriptShell* shell, const PrClock* clock);
    ~ScriptEngine();
    ScriptEngine(const ScriptEngine&) = delete;
    ScriptEngine& operator=(const ScriptEngine&) = delete;

    // Returns `host` with the engine running its browsing context's scripts, or none if `scripting` is false.
    PrHtmlHost host(const PrHtmlHost& host, bool scripting);

    // Performs a microtask checkpoint. Returns false if a job stopped script, as the deadline does, or threw outside
    // any window.
    bool checkpoint();

    // Runs `source`, named `name`, as a classic script in `realm`, or in the engine's realm outside any page if it is
    // null, and reports an exception that it throws. Returns false if it threw.
    bool run(PrJsRealm* PR_NULLABLE realm, PrStringView source, PrStringView name);

    // Resolves the promise of the page's oldest sendInput that the shell has not dispatched.
    void resolveInput(Page* page);

    // Drops the promises of the page's sendInputs that the shell has not dispatched, and of its TestUtils.gc() calls
    // whose collections have not run, unresolved, as the window that made them closes.
    void dropPromises(Page* page);

    // Makes the engine collect at every safepoint, which finds a value that nothing roots and, in a build with
    // assertions, a missing write barrier.
    void collectAlways();

    // What the realms' functions and the engine's callbacks reach.
    ScriptShell* shell;

    PrHtmlJsEngine* engine = nullptr;
    std::vector<std::unique_ptr<ScriptBinding>> bindings;
    std::map<Page*, std::deque<PrJsRoot*>> inputs;  // the promises of each page's pending sendInputs, oldest first
    std::vector<ScriptCollection*> collections;     // the collections whose tasks have not run
};

} // namespace page_host

PR_ASSUME_NONNULL_END
