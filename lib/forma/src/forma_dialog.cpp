#include "pr/forma_dialog.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// A dialog's width in px, unless its caller gives one.
constexpr float kWidth = 448;

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaDialog(PrUiBuilder* builder, PrLayoutNode parent, PrFormaDialog dialog) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    if (!*dialog.open) {
        formaDialogTrigger(ui, dialog.trigger, kPrLayoutNodeNone);
        return kPrLayoutNodeNone;
    }
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    PrColor scrim{0, 0, 0, t.dark ? 0.6f : 0.4f};
    UiElement e = ui.dialog(parent, formaPortalKey(ui, parent, FormaFloatKind_Dialog, dialog.key), scrim);
    formaDialogTrigger(ui, dialog.trigger, e.node());
    PrClockTime shownAt = formaShownAt(ui, ui.state<FormaFloat>(e.node()), true);
    float padding = s.padding * 1.7f;
    formaFloatText(e, t);
    e.relative().flexCol().gap(s.gap * 2).w(dialog.width > 0 ? dialog.width : kWidth).p(padding).bg(c.surface)
        .border(1).borderColor(c.border).rounded(s.radiusLarge * 1.5f) .shadow2xl(PrColor{0, 0, 0, t.dark ? 0.6f : 0.25f});
    formaEnter(e, shownAt, UiAway{.opacity = 0, .scale = 0.96f});
    formaDialogHeader(ui, e, t, dialog.title, dialog.description, !dialog.alert);
    UiElement body = ui.div(e).flexCol().gap(s.gap * 2);

    bool close = prUiKeyPressed(context, e.node(), PrAppKey_Escape, 0);
    if (!dialog.alert) {
        close = close || prUiPressedOutside(context, e.node(), 0);
        close = formaDialogCloser(ui, e, t, padding * 0.6f) || close;
    }
    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole(dialog.alert ? PrSemanticRole_AlertDialog : PrSemanticRole_Dialog),
        .states = PrSemanticStateFlag_Modal,
        .name = dialog.title,
        .description = dialog.description,
    };
    e.semantics(semantics);
    // The round that closes the dialog still shows it, and the next removes it.
    if (close)
        *dialog.open = false;
    return body.node();
}

PrLayoutNode prFormaDialogFooter(PrUiBuilder* builder, PrLayoutNode body) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, body);
    // In a sheet, whose body fills it, the row goes to its bottom.
    return ui.div(body).flex().flexWrap().justifyEnd().gap(t.sizes.gap).pt(t.sizes.gap).mtAuto().node();
}
