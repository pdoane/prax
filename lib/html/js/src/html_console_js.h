// The console namespace in lib/js (console/#console-namespace), which prints through its realm's engine.
//
// console - https://console.spec.whatwg.org/

#pragma once

#include "pr/html_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The state of a realm's console: its count map (console/#count-map), its timer table (console/#timer-table), and the
// depth of its group stack (console/#group-stack).
struct HtmlJsConsole;

// Where a console's messages go (console/#printer): `print` receives each with its level and the group depth.
struct HtmlJsConsolePrinter {
    void (*PR_NULLABLE print)(void* PR_NULLABLE context, PrJsRealm* realm, PrHtmlJsConsoleLevel level, uint32_t depth,
        PrStringView text);
    void* PR_NULLABLE context;
};

// Defines console on the realm's global, and returns its state, which the realm's owner destroys after the realm.
HtmlJsConsole* htmlJsConsoleDefine(PrJsRealm* realm, HtmlJsConsolePrinter printer);
void htmlJsConsoleDestroy(HtmlJsConsole* PR_NULLABLE console);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
