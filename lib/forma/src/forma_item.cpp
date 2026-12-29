#include "pr/forma_item.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// What a group provides to its items, whose presence says that they are its list's.
struct ItemGroup {
    PrLayoutNode node;
};

// What an item provides to its parts: its size.
struct Item {
    PrFormaSize size;
};

// Returns what `item`, an item, provides to its parts.
const Item& itemOf(UiBuilder& ui, PrLayoutNode item) {
    PrLayoutNode provider = kPrLayoutNodeNone;
    const Item* found = ui.context<Item>(item, 0, &provider);
    PR_ASSERT(found != nullptr && provider == item);
    return *found;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaItemGroup(PrUiBuilder* builder, PrLayoutNode parent, PrFormaItemGroup group) {
    UiBuilder ui(builder);
    UiElement e = ui.div(parent, group.key).flexCol().w(uiFull());
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_List, .name = group.name});
    ui.provide<ItemGroup>(e.node()) = ItemGroup{.node = e.node()};
    return e.node();
}

PrLayoutNode prFormaItem(PrUiBuilder* builder, PrLayoutNode parent, PrFormaItem item) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    // An item in a group is one of its list, and a link there is in an item of the list.
    PrLayoutNode provider = kPrLayoutNodeNone;
    bool listed = ui.context<ItemGroup>(parent, 0, &provider) != nullptr && provider == parent;
    PrLayoutNode at = parent;
    if (listed && item.link) {
        UiElement entry = ui.div(parent, item.key).flex();
        entry.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_ListItem});
        at = entry.node();
    }
    bool small = item.size == PrFormaSize_Small;
    float padding = small ? s.padding : s.padding * 1.25f;
    UiElement e = ui.div(at, at == parent ? item.key : 0).flex().itemsCenter().flexWrap()
        .gap(small ? s.gap * 1.25f : s.gap * 2).w(uiFull()).px(padding).py(small ? s.padding * 0.75f : padding)
        .rounded(s.radius).border(1).borderColor(PrColor{}).transitionColors();
    if (item.variant == PrFormaItemVariant_Outlined)
        e.borderColor(c.border);
    else if (item.variant == PrFormaItemVariant_Muted)
        e.bg(formaFade(c.sunken, 0.5f));
    if (item.link) {
        e.pressable().focusable().cursorPointer();
        if (e.hovered())
            e.bg(c.sunken);
        formaFocusRing(e, t, e.focusVisible());
        e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Link, .actions = PrSemanticActionFlag_Press});
    } else if (listed) {
        e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_ListItem});
    }
    ui.provide<Item>(e.node()) = Item{.size = item.size};
    return e.node();
}

PrLayoutNode prFormaItemMedia(PrUiBuilder* builder, PrLayoutNode item, PrFormaItemMedia media) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, item);
    const PrFormaSizes& s = t.sizes;
    UiElement e = ui.div(item, media.key).flex().shrink0().itemsCenter().justifyCenter().selfStart();
    // An icon sits in a soft square, which sets it apart as a picture of what the item shows.
    if (media.icon != PrIconKind_None) {
        e.size(s.icon * 2).rounded(s.radius).border(1).borderColor(t.colors.border).bg(t.colors.sunken);
        formaIcon(ui, e, media.icon, s.icon);
    }
    return e.node();
}

PrLayoutNode prFormaItemText(PrUiBuilder* builder, PrLayoutNode item, PrFormaItemText text) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, item);
    const PrFormaSizes& s = t.sizes;
    bool small = itemOf(ui, item).size == PrFormaSize_Small;
    UiElement e = ui.div(item, text.key).flex1().minW(0).flexCol().gap(s.gap * 0.25f);
    if (text.title.size > 0)
        ui.div(e).medium().leadingSnug().textColor(t.colors.text).text(text.title);
    if (text.description.size > 0) {
        ui.div(e).textSize(small ? s.textSmall : s.textSize).leadingNormal().lineClamp(2).textColor(t.colors.textMuted)
            .text(text.description);
    }
    return e.node();
}

PrLayoutNode prFormaItemActions(PrUiBuilder* builder, PrLayoutNode item, PrUiKey key) {
    UiBuilder ui(builder);
    const PrFormaSizes& s = formaTokens(ui, item).sizes;
    return ui.div(item, key).flex().shrink0().itemsCenter().gap(s.gap).node();
}
