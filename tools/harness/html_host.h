// The host of the tests' pages that need nothing of their host but its clock.

#pragma once

#include "pr/html_page.h"

#include "tools/harness/harness_clock.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

// The default host (prHtmlHostDefault) on the system's clock, which runs no scripts.
inline const PrHtmlHost* defaultHost() {
    static const PrHtmlHost host = prHtmlHostDefault(systemClock());
    return &host;
}

} // namespace harness

PR_ASSUME_NONNULL_END
