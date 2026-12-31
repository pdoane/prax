#include "pr/forma_resizable.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// The share, in percent, that an arrow moves a handle by.
constexpr float kStep = 5;

// The px either side of a handle's rule that a press on it reaches.
constexpr float kReach = 3;

// A pane that resizable panes provide to the queries after them, under its index.
struct ResizablePane {
    PrLayoutNode node;
};

// What a handle keeps while it is dragged: whether a drag runs, and the shares of the panes either side of it as the
// drag began, which a cancelled drag puts back.
struct HandleState {
    bool live;
    float before;
    float after;
};

// Moves `by` percent from the pane after handle `index` to the pane before it, or back for a negative `by`, as far as
// the smallest share allows either. Returns true if the shares changed.
bool moveShare(const PrFormaResizable& r, uint32_t index, float by, float least) {
    float& before = r.sizes[index];
    float& after = r.sizes[index + 1];
    float total = before + after;
    float to = before + by;
    to = to < least ? least : to;
    to = to > total - least ? total - least : to;
    if (to == before)
        return false;
    before = to;
    after = total - to;
    return true;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaResizable(PrUiBuilder* builder, PrLayoutNode parent, PrFormaResizable resizable) {
    PR_ASSERT(resizable.count >= 2);
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaColors& c = t.colors;
    bool across = !resizable.vertical;
    float least = resizable.minSize > 0 ? resizable.minSize : 10;
    UiElement e = ui.div(parent, resizable.key).flex().sizeFull().minW(0).minH(0);
    if (resizable.vertical)
        e.flexCol();
    PrVec2 extent{};
    prUiExtent(context, e.node(), PrUiAxisFlag_Both, &extent);
    float length = across ? extent.x : extent.y;
    bool rtl = ui.nodeDirection(parent) == PrTextDirection_Rtl;

    for (uint32_t i = 0; i < resizable.count; ++i) {
        UiElement pane = ui.div(e, i + 1).flexCol().basis(0).grow(resizable.sizes[i]).minW(0).minH(0).overflowHidden();
        // A pane declares, so that its handle names it as what it controls, though one without a name only groups.
        PrStringView name = resizable.names != nullptr ? resizable.names[i] : PrStringView{};
        PrSemanticRole role = name.size != 0 ? PrSemanticRole_Group : PrSemanticRole_Generic;
        pane.semantics(PrSemanticNodeDesc{.role = role, .name = name});
        ui.provide<ResizablePane>(e.node(), i) = ResizablePane{.node = pane.node()};
        if (i + 1 == resizable.count)
            break;

        // The handle takes one px of the panes' length, and a press reaches a few px either side of its rule.
        UiElement handle = ui.div(e, 0x10000 + i).relative().flex().itemsCenter().justifyCenter().shrink0().z(1)
            .cursor(across ? PrAppCursor_ResizeX : PrAppCursor_ResizeY).pressable().focusable()
            .touchDrags(across ? PrUiFlag_TouchDragX : PrUiFlag_TouchDragY);
        if (across)
            handle.w(1 + 2 * kReach).mx(-kReach);
        else
            handle.h(1 + 2 * kReach).my(-kReach);
        PrLayoutNode node = handle.node();
        HandleState& held = ui.state<HandleState>(node);
        // Escape cancels a drag, which puts the panes back.
        if (held.live && prUiKeyPressed(context, node, PrAppKey_Escape, 0))
            prUiCancelDrag(context, node);
        PrUiDrag drag{};
        if (prUiDrag(context, node, 0, 0, &drag) && !drag.cancelled && length > 0) {
            float moved = across ? (rtl ? -drag.delta.x : drag.delta.x) : drag.delta.y;
            if (!held.live) {
                prUiEdit(context, node, PrUiEditPhase_Begin);
                held = HandleState{.live = true, .before = resizable.sizes[i], .after = resizable.sizes[i + 1]};
            }
            if (moved != 0 && moveShare(resizable, i, moved / length * 100, least))
                prUiEdit(context, node, PrUiEditPhase_Change);
        }
        if (held.live && (!drag.active || drag.released || drag.cancelled)) {
            if (drag.cancelled) {
                resizable.sizes[i] = held.before;
                resizable.sizes[i + 1] = held.after;
                prUiEdit(context, node, PrUiEditPhase_Change);
            }
            prUiEdit(context, node, PrUiEditPhase_Commit);
            held.live = false;
        }

        // Each key is claimed in every round, so that the claims do not change with the keys pressed.
        struct Step {
            PrAppKey key;
            float by;
        };
        const Step steps[] = {
            {PrAppKey(across ? (rtl ? PrAppKey_Left : PrAppKey_Right) : PrAppKey_Down), kStep},
            {PrAppKey(across ? (rtl ? PrAppKey_Right : PrAppKey_Left) : PrAppKey_Up), -kStep},
            {PrAppKey_Home, -100},
            {PrAppKey_End, 100},
        };
        for (const Step& step : steps) {
            if (prUiKeyPressed(context, node, step.key, 0))
                formaEditOnce(context, node, [&] { moveShare(resizable, i, step.by, least); });
        }
        // The pane before takes its share as the handle leaves it, and the pane after is created with its own.
        pane.grow(resizable.sizes[i]);

        // The rule, which the accent lights while the handle is dragged, hovered or has focus that the keys moved.
        bool lit = held.live || handle.hovered() || handle.focusVisible();
        UiElement rule = ui.div(handle).absolute().bg(lit ? c.accent : c.border).pointerEventsNone();
        float thick = lit ? 2 : 1;
        if (across)
            rule.insetY(0).start(kReach + 0.5f - thick / 2).w(thick);
        else
            rule.insetX(0).top(kReach + 0.5f - thick / 2).h(thick);
        if (resizable.grip) {
            UiElement grip = ui.div(handle).relative().flex().itemsCenter().justifyCenter().rounded(3).border(1)
                .borderColor(c.border).bg(c.surface).textColor(c.textMuted).pointerEventsNone();
            if (across)
                grip.w(12).h(18);
            else
                grip.w(18).h(12);
            formaIcon(ui, grip.node(), across ? PrIconKind_DotsV : PrIconKind_More, 12);
        }
        handle.semantics(PrSemanticNodeDesc{
            .role = PrSemanticRole_Separator,
            .states = PrSemanticStateFlag_Ranged | PrSemanticStateFlags(across ? PrSemanticStateFlag_Vertical : 0),
            .actions = PrSemanticActionFlag_Increment | PrSemanticActionFlag_Decrement,
            .name = name,
            .range = PrSemanticRange{
                .now = double(resizable.sizes[i]),
                .min = double(least),
                .max = double(resizable.sizes[i] + resizable.sizes[i + 1] - least),
            },
        });
        prUiControls(context, node, pane.node());
    }
    return e.node();
}

PrLayoutNode prFormaResizablePane(PrUiBuilder* builder, PrLayoutNode resizable, uint32_t index) {
    UiBuilder ui(builder);
    PrLayoutNode provider = kPrLayoutNodeNone;
    const ResizablePane* pane = ui.context<ResizablePane>(resizable, index, &provider);
    PR_ASSERT(pane != nullptr && provider == resizable);
    return pane->node;
}
