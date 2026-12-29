#include "pr/forma_text_area.h"

#include "forma/src/forma_text_input.h"

using namespace pr_impl;

PrLayoutNode prFormaTextArea(PrUiBuilder* builder, PrLayoutNode parent, PrFormaTextArea area,
        PrFormaTextChange* PR_NULLABLE change) {
    UiBuilder ui(builder);
    FormaTextInput input{
        .semantics = {.role = PrSemanticRole_Textbox, .name = area.name},
        .key = area.key,
        .text = area.text,
        .placeholder = area.placeholder,
        .rows = area.rows != 0 ? area.rows : 3,
        .invalid = area.invalid,
        .disabled = area.disabled,
    };
    return formaTextInput(ui, parent, input, change).node();
}
