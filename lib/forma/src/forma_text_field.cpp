#include "pr/forma_text_field.h"

#include "forma/src/forma_text_input.h"

using namespace pr_impl;

PrLayoutNode prFormaTextField(PrUiBuilder* builder, PrLayoutNode parent, PrFormaTextField field,
        PrFormaTextChange* PR_NULLABLE change) {
    UiBuilder ui(builder);
    FormaTextInput input{
        .semantics = {.role = PrSemanticRole_Textbox, .name = field.name},
        .key = field.key,
        .text = field.text,
        .placeholder = field.placeholder,
        .kind = field.kind,
        .size = field.size,
        .invalid = field.invalid,
        .disabled = field.disabled,
    };
    return formaTextInput(ui, parent, input, change).node();
}

