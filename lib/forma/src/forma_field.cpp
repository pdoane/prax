#include "pr/forma_field.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaField(PrUiBuilder* builder, PrLayoutNode parent, PrFormaField field) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement e = ui.div(parent, field.key).flexCol().gap(s.gap * 0.75f).w(uiFull()).disabled(field.disabled);
    bool disabled = e.isDisabled();

    // The label passes a click to the control, which takes it in the same round.
    UiElement label = ui.div(e).flexRow().itemsBaseline().gap(4).selfStart().medium().textColor(c.text).pressable();
    if (disabled)
        label.opacity(0.6f);
    ui.div(label).text(field.label);
    if (field.required)
        ui.div(label).textColor(c.danger).text("*");

    // The control's place, which provides the field to the control created in it.
    UiElement place = ui.div(e).flexCol().w(uiFull());
    FormaFieldContext& provided = ui.provide<FormaFieldContext>(place.node());
    bool invalid = field.error.size > 0;
    provided = FormaFieldContext{
        .label = field.label,
        .message = invalid ? field.error : field.description,
        .labelNode = label.node(),
        .invalid = invalid,
        .required = field.required,
    };
    if (provided.message.size > 0) {
        ui.div(e).textSize(s.textSmall).leadingSnug().textColor(invalid ? c.danger : c.textMuted)
            .text(provided.message);
    }
    return place.node();
}
