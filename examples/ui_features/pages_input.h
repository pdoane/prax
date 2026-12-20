// The pages of input, memos and time: what an element reads of the pointer and the keys, focus, text that the user
// edits, parts of a build that a round keeps, state kept on nodes, and values that follow the round's time.

#pragma once

#include "examples/ui_features/features.h"

PR_ASSUME_NONNULL_BEGIN

namespace ui_features {

// Clicks, presses, the pointer over an element, drags, the wheel, and where the pointer and the element are.
void pagePointer(Features& f, UiBuilder& ui, PrLayoutNode page);

// Keys that an element claims or captures, focus and the elements that give or keep it, and focus groups.
void pageKeys(Features& f, UiBuilder& ui, PrLayoutNode page);

// Text inputs of one line and of several, and of each kind of text.
void pageEditing(Features& f, UiBuilder& ui, PrLayoutNode page);

// Memos, a memo whose build returns what happened, state kept on a node, and values that a node provides.
void pageMemos(Features& f, UiBuilder& ui, PrLayoutNode page);

// The round's time, and progress along an animation that a build follows.
void pageTime(Features& f, UiBuilder& ui, PrLayoutNode page);

} // namespace ui_features

PR_ASSUME_NONNULL_END
