#include "pr/forma_attachment.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// What a group of attachments provides to them: that they are the items of its list.
struct AttachmentGroup {
    PrLayoutNode node;
};

// What an attachment provides: the trigger that opens it, or none.
struct Attachment {
    PrLayoutNode trigger;
};

// The key of an attachment's actions under it.
constexpr PrUiKey kActionsKey = 1;

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaAttachment(PrUiBuilder* builder, PrLayoutNode parent, PrFormaAttachment attachment) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    PrLayoutNode provider = kPrLayoutNodeNone;
    bool listed = ui.context<AttachmentGroup>(parent, 0, &provider) != nullptr && provider == parent;
    bool failed = attachment.state == PrFormaAttachmentState_Error;
    bool busy = attachment.state == PrFormaAttachmentState_Uploading ||
        attachment.state == PrFormaAttachmentState_Processing;
    bool small = attachment.size == PrFormaSize_Small;
    float media = formaHeight(s, attachment.size) + (small ? 0 : s.gap);
    float padding = small ? s.padding * 0.5f : s.padding * 0.75f;
    UiElement e = ui.div(parent, attachment.key).relative().flex().gap(s.gap * 1.5f).p(padding).minW(0).shrink0()
        .rounded(s.radiusLarge).border(1).borderColor(failed ? formaFade(c.danger, 0.5f) : c.border).bg(c.surface)
        .transitionColors();
    if (attachment.vertical)
        e.flexCol().w(media * 4);
    else
        e.itemsCenter().maxW(uiFull());
    PrSemanticRole role = listed ? PrSemanticRole_ListItem : PrSemanticRole_Group;
    PrSemanticStateFlags states = busy ? PrSemanticStateFlag_Busy : 0;
    PrSemanticNodeDesc semantics{.role = role, .states = states, .name = attachment.title};
    e.semantics(semantics);

    // The trigger lies behind what the attachment shows, which lets a press through to it, and its actions over it.
    if (attachment.open.size > 0) {
        UiElement trigger = ui.div(e).absolute().inset(0).rounded(s.radiusLarge).pressable().focusable()
            .cursorPointer();
        if (trigger.hovered())
            e.bg(formaOver(formaFade(c.text, 0.04f), c.surface));
        formaFocusRing(trigger, t, trigger.focusVisible());
        trigger.semantics(PrSemanticNodeDesc{
            .role = PrSemanticRole_Button,
            .actions = PrSemanticActionFlag_Press,
            .name = attachment.open,
        });
        ui.provide<Attachment>(e.node()) = Attachment{.trigger = trigger.node()};
    } else {
        ui.provide<Attachment>(e.node()) = Attachment{.trigger = kPrLayoutNodeNone};
    }

    // Its image or its icon, on a tile.
    UiElement tile = ui.div(e).relative().flex().itemsCenter().justifyCenter().shrink0().rounded(s.radius)
        .overflowHidden().pointerEventsNone();
    if (attachment.vertical)
        tile.w(uiFull()).aspectRatio(4.0f / 3.0f);
    else
        tile.size(media);
    if (attachment.image != nullptr) {
        tile.bgImage(attachment.image).bgCover().bgCenter().bg(c.sunken);
    } else {
        PrIconKind icon = attachment.icon != PrIconKind_None ? attachment.icon : PrIconKind_File;
        if (failed)
            icon = PrIconKind_Alert;
        tile.bg(failed ? formaFade(c.danger, 0.12f) : formaOver(formaFade(c.text, 0.06f), c.surface))
            .textColor(failed ? c.danger : c.textMuted);
        float side = small ? s.icon * 0.85f : s.icon;
        formaIcon(ui, tile.node(), icon, attachment.vertical ? side * 1.75f : side);
    }

    UiElement text = ui.div(e).flexCol().flex1().minW(0).gap(s.gap * 0.25f).pointerEventsNone();
    UiElement title = ui.div(text).truncate().textSize(small ? s.textSmall : s.textSize).medium().textColor(c.text)
        .text(attachment.title);
    if (busy)
        title.animatePulse(kFormaPulseRate);
    if (attachment.description.size > 0) {
        ui.div(text).truncate().textSize(s.textSmall).textColor(failed ? c.danger : c.textMuted)
            .text(attachment.description);
    }
    return e.node();
}

bool prFormaAttachmentOpened(PrUiBuilder* builder, PrLayoutNode attachment) {
    UiBuilder ui(builder);
    PrLayoutNode provider = kPrLayoutNodeNone;
    const Attachment* found = ui.context<Attachment>(attachment, 0, &provider);
    PR_ASSERT(found != nullptr && provider == attachment);
    return found->trigger != kPrLayoutNodeNone && prUiActivated(ui.ui(), found->trigger);
}

PrLayoutNode prFormaAttachmentActions(PrUiBuilder* builder, PrLayoutNode attachment) {
    UiBuilder ui(builder);
    const PrFormaSizes& s = formaTokens(ui, attachment).sizes;
    PrLayoutNode provider = kPrLayoutNodeNone;
    PR_ASSERT(ui.context<Attachment>(attachment, 0, &provider) != nullptr && provider == attachment);
    return ui.div(attachment, kActionsKey).relative().flex().shrink0().itemsCenter().gap(s.gap * 0.5f).node();
}

PrLayoutNode prFormaAttachmentGroup(PrUiBuilder* builder, PrLayoutNode parent, PrFormaAttachmentGroup group) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement e = ui.div(parent, group.key).flex().itemsStart().gap(s.gap * 1.5f).w(uiFull()).minW(0).overflowXAuto()
        .snapX().scrollbarWidth(PrLayoutScrollbarWidth_Thin).scrollbarColor(c.borderStrong, formaFade(c.borderStrong, 0))
        .pb(s.gap);
    formaScrollFocus(ui, e, t, PrUiAxisFlag_X);
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_List, .name = group.name});
    ui.provide<AttachmentGroup>(e.node()) = AttachmentGroup{.node = e.node()};
    return e.node();
}
