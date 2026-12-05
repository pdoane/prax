// The performance timeline in lib/js: Performance, its entries and observers, and the obsolete PerformanceTiming and
// PerformanceNavigation.
//
// hr-time-3 - https://w3c.github.io/hr-time/
// performance-timeline - https://w3c.github.io/performance-timeline/
// user-timing - https://w3c.github.io/user-timing/
// resource-timing - https://w3c.github.io/resource-timing/
// navigation-timing - https://w3c.github.io/navigation-timing/

#pragma once

#include "html/js/src/html_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines the timeline's interfaces in a window's realm, and the window's performance.
void htmlJsDefinePerformance(HtmlJsRealm* realm);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
