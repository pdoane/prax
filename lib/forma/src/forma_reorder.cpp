// Rows that the user drags into another order (pr/forma_reorder.h).

#include "pr/forma_reorder.h"

#include "pr/hash.h"
#include "pr/ui.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// How far the pointer moves before a press is a drag, and how thick the line is that shows the place, in px.
constexpr float kDragThreshold = 4;
constexpr float kLineSize = 2;

} // namespace

} // namespace pr_impl

using namespace pr_impl;

uint32_t prFormaReorder(PrUiBuilder* builder, PrLayoutNode row, PrFormaReorder place) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    UiElement e(&ui, row);
    e.relative().pressable();
    if (prUiIsPressed(context, row, 0))
        prUiDragStart(context, row, kDragThreshold, place.list, place.index, 0);
    const PrUiPayload* dragged = prUiDragging(context);
    bool ours = dragged != nullptr && dragged->kind == place.list;
    if (ours && dragged->source == row)
        e.opacity(0.5f);
    if (prUiIsDropTarget(context, row, place.list) && ours && dragged->value != place.index) {
        // The rows between the two make room on the side that the dragged one comes from.
        UiElement line = ui.div(row, prHashString("reorder", 0)).absolute().left(0).right(0).h(kLineSize)
            .bg(formaTokens(ui, row).colors.accent).pointerEventsNone();
        if (dragged->value < place.index)
            line.bottom(0);
        else
            line.top(0);
    }
    const PrUiPayload* dropped = prUiDropped(context, row);
    if (dropped == nullptr || dropped->kind != place.list || dropped->value == place.index)
        return kPrFormaReorderNone;
    return uint32_t(dropped->value);
}
