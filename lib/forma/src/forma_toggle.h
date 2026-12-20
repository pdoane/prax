// What Forma's toggles share with the toggles of commands.

#pragma once

#include "pr/forma_toggle.h"

#include "forma/src/forma.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Creates a toggle that flips its state as it is activated: as an edit gesture if `edits` (prFormaToggle), or else
// plainly, for a state that the caller changes on its own.
UiElement formaToggle(UiBuilder& ui, PrLayoutNode parent, PrFormaToggle toggle, PrFormaToggleStyle style, bool edits);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
