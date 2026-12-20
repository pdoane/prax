// The text input that Forma's text field and text area share.

#pragma once

#include "pr/forma_text_field.h"

#include "forma/src/forma.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A text input that a text field, a text area, a combobox's field or a command menu's search is: what it declares,
// which its text, validity and field add to, its key, its text and placeholder, its kind, its size, the lines that it
// is tall, or zero for a single line, whether its text is invalid and whether it is disabled, and whether it is bare,
// without the frame, the fill and the ring of its own, as a part of a control that draws them. An input created in an
// input group is bare, and takes the group's size and states.
struct FormaTextInput {
    PrSemanticNodeDesc semantics;
    PrUiKey key;
    PrStringView text;
    PrStringView placeholder;
    PrAppTextInputKind kind;
    PrFormaSize size;
    uint32_t rows;
    bool invalid;
    bool disabled;
    bool bare;
};

// The share of a control's padding (formaPadding) that a text input keeps from its text.
constexpr float kFormaInputPadding = 0.85f;

// What an input group (prFormaInputGroup) provides to the text input that it frames, and to its addons: the group, the
// padding of its text and its addons, the size of its text, and whether its text is invalid.
struct FormaInputFrame {
    PrLayoutNode node;
    float padding;
    PrFormaSize size;
    bool invalid;
};

// Returns the input group that `parent` is, or null if it is none.
const FormaInputFrame* PR_NULLABLE formaInputFrameOf(UiBuilder& ui, PrLayoutNode parent);

// Creates a text input, and writes what the user did to its text to `change`, if it is not null.
UiElement formaTextInput(UiBuilder& ui, PrLayoutNode parent, FormaTextInput input, PrFormaTextChange* PR_NULLABLE change);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
