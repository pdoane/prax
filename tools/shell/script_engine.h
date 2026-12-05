// The JavaScript engine that runs the page host's scripts, behind one interface, so that the host runs pages on QuickJS
// (lib/html/quickjs) or on lib/js (lib/html/js). Each engine gives every realm the shell's functions: print(...),
// readFile(path), counters(), stopRun() and sendInput(events), the last two of a page's realm.

#pragma once

#include "pr/html_page.h"

#include "tools/shell/page_host.h"

#include <memory>

PR_ASSUME_NONNULL_BEGIN

namespace page_host {

// A realm of an engine: a JSContext of QuickJS, or a PrJsRealm of lib/js.
typedef void* ScriptRealm;

// What an engine asks of the page host.
class ScriptShell {
public:
    // A realm opened, with the shell's functions: a window's of `page`, which `htmlPage` presents, or with both null
    // the engine's realm outside any page.
    virtual void realmOpened(Page* PR_NULLABLE page, ScriptRealm realm, PrHtmlPage* PR_NULLABLE htmlPage) = 0;

    // The page said that it is done (stopRun()).
    virtual void stopPage(Page* page) = 0;

    // The page sent input (sendInput), a list of events as JSON. Returns false, with `error` saying why, if the list is
    // not one; the engine then throws a TypeError with it. Otherwise the engine resolves the promise that it returned
    // when the shell has dispatched the input (ScriptEngine::resolveInput).
    virtual bool sendInput(Page* page, PrStringView events, std::string* error) = 0;

    // Returns true once the run is past its deadline, which stops the running script.
    virtual bool pastDeadline() = 0;

    // Waits for what a module waits on, `delay` milliseconds or the network. Returns false if the run must stop
    // waiting. Only an engine that evaluates modules asks.
    virtual bool waitForModule(double delay) = 0;

protected:
    ~ScriptShell() = default;
};

// An engine that runs the pages' scripts, with the shell's functions in every realm.
class ScriptEngine {
public:
    virtual ~ScriptEngine() = default;

    // Returns `host` with the engine running its browsing context's scripts, or none if `scripting` is false.
    virtual PrHtmlHost host(const PrHtmlHost& host, bool scripting) = 0;

    // Performs a microtask checkpoint. Returns false if a job stopped script, as the deadline does, or threw outside
    // any window.
    virtual bool checkpoint() = 0;

    // Runs `source`, named `name`, as a classic script in `realm`, or in the engine's realm outside any page if it is
    // null, and reports an exception that it throws. Returns false if it threw.
    virtual bool run(ScriptRealm PR_NULLABLE realm, PrStringView source, PrStringView name) = 0;

    // Resolves the promise of the page's oldest sendInput that the shell has not dispatched.
    virtual void resolveInput(Page* page) = 0;

    // Drops the promises of the page's sendInputs that the shell has not dispatched, unresolved, as the window that
    // made them closes.
    virtual void dropInput(Page* page) = 0;

    // Makes the engine collect at every safepoint, which finds a value that nothing roots and, in a build with
    // assertions, a missing write barrier. QuickJS has no such mode and ignores it.
    virtual void collectAlways() = 0;
};

} // namespace page_host

PR_ASSUME_NONNULL_END
