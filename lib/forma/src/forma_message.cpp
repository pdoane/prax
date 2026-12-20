#include "pr/forma_message.h"

#include "pr/forma_avatar.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// What a message provides to its content: the message, whether it sits at the end of the line, and the room that its
// avatar takes, which its footer is indented by.
struct MessageFrame {
    PrLayoutNode node;
    bool end;
    float indent;
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaMessage(PrUiBuilder* builder, PrLayoutNode parent, PrFormaMessage message) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    UiElement e = ui.div(parent, message.key).flexCol().gap(s.gap * 0.5f).w(uiFull()).minW(0);
    // A message is a unit of the conversation that a reader of the screen hears by its sender.
    PrStringView sender = message.header.size > 0 ? message.header : message.avatar;
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Article, .name = sender});
    // The avatar is level with the bottom of the content, and at the message's side.
    UiElement row = ui.div(e).flex().itemsEnd().gap(s.gap * 1.5f).minW(0);
    if (message.end)
        row.flexRowReverse();
    float side = formaHeight(s, PrFormaSize_Small);
    float indent = 0;
    if (message.avatar.size > 0 || message.avatarRoom) {
        UiElement slot = ui.div(row).shrink0().size(side);
        if (message.avatar.size > 0)
            prFormaAvatar(builder, slot.node(), {.name = message.avatar, .size = PrFormaSize_Small});
        indent = side + s.gap * 1.5f;
    }
    UiElement content = ui.div(row).flex1().minW(0).flexCol().gap(s.gap * 0.5f);
    if (message.header.size > 0) {
        ui.div(content).textSize(s.textSmall).medium().textColor(t.colors.textMuted).textStart().text(message.header);
    }
    ui.provide<MessageFrame>(content.node()) = MessageFrame{.node = e.node(), .end = message.end, .indent = indent};
    return content.node();
}

PrLayoutNode prFormaMessageFooter(PrUiBuilder* builder, PrLayoutNode content) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, content);
    const PrFormaSizes& s = t.sizes;
    PrLayoutNode provider = kPrLayoutNodeNone;
    const MessageFrame* frame = ui.context<MessageFrame>(content, 0, &provider);
    PR_ASSERT(frame != nullptr && provider == content);
    UiElement footer = ui.div(frame->node).flex().flexWrap().itemsCenter().gap(s.gap).minW(0).textSize(s.textSmall)
        .textColor(t.colors.textMuted);
    if (frame->end)
        footer.justifyEnd().pe(frame->indent);
    else
        footer.ps(frame->indent);
    return footer.node();
}

PrLayoutNode prFormaMessageGroup(PrUiBuilder* builder, PrLayoutNode parent, PrUiKey key) {
    UiBuilder ui(builder);
    const PrFormaSizes& s = formaTokens(ui, parent).sizes;
    return ui.div(parent, key).flexCol().gap(s.gap * 0.5f).w(uiFull()).minW(0).node();
}
