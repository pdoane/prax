// The parts of a window's custom element registry that the window uses (pr/html_custom_elements.h).

#pragma once

#include "pr/html_custom_elements.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Frees a registry, with its definitions, as its window is freed.
void htmlCustomElementRegistryDestroy(PrHtmlCustomElementRegistry* PR_NULLABLE registry);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
