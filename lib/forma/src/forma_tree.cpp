#include "pr/forma_tree.h"

#include "pr/forma_tooltip.h"
#include "pr/format.h"
#include "pr/span.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// The signal that an item marks on itself as its first action is activated. Those of the others follow it.
constexpr uint32_t kActedSignal = 1u << 0;

// What a tree, or an item of it, provides to the items created in it: the item, or none for the tree, the group of its
// children, which the first of them creates, and their depth.
struct TreeLevel {
    PrLayoutNode item;
    PrLayoutNode group;
    uint8_t depth;
};

// Returns the level that `parent`, a tree or an item of one, provides.
TreeLevel& levelOf(UiBuilder& ui, PrLayoutNode parent) {
    PrLayoutNode provider = kPrLayoutNodeNone;
    TreeLevel* level = ui.context<TreeLevel>(parent, 0, &provider);
    PR_ASSERT(level != nullptr && provider == parent);
    return *level;
}

// An item of either kind of tree, as its element shows it.
struct TreeShown {
    PrStringView label;
    PrIconKind icon;
    PrStringView detail;
    PrIconKind mark;
    PrStringView badge;
    PrFormaTone badgeTone;
    bool* PR_NULLABLE open;
    bool selected;
    bool current;
    bool heading;
    uint32_t depth;
    Span<const PrFormaTreeAction> actions;
};

// The keys that a tree's item took in the round: toward the start of the line, to close it or move to its parent.
enum {
    TreeMove_None,
    TreeMove_Parent,
};
typedef uint8_t TreeMove;

// Styles `e`, the open element of a tree's item, as `shown` says, and creates its row, indented by its depth, which
// leads with a chevron for an item with children, or the room of one. Opens and closes the item by its chevron and its
// keys: the arrow toward the end of the line opens it, and the arrow toward the start closes it. Returns
// TreeMove_Parent if that arrow would rather move to the item's parent, as for an item that is closed.
TreeMove buildItem(UiBuilder& ui, UiElement& e, const TreeShown& shown, bool disabled) {
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, e.node());
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    e.flexCol().minW(0).pressable().focusable().disabled(disabled).focusDefault(shown.selected && !disabled);
    PrLayoutNode node = e.node();
    bool off = e.isDisabled();
    float pad = s.padding * 0.6f;
    UiElement row = ui.div(e).flex().itemsCenter().gap(pad * 0.75f).h(s.controlSmall)
        .ps(pad + s.icon * float(shown.depth)).pe(pad).rounded(s.radius).whitespaceNowrap().cursorPointer()
        .scrollM(kFormaFocusReach).transitionColors();
    if (shown.selected)
        row.bg(formaFade(c.accent, t.dark ? 0.24f : 0.12f)).textColor(c.text).medium();
    else if (!off && row.hovered())
        row.bg(c.hover).textColor(c.text);
    if (shown.heading)
        row.textSize(s.textSmall).textColor(c.textMuted).medium();
    if (off)
        row.opacity(0.5f).cursorNotAllowed();
    formaFocusRing(row, t, e.focusVisible());
    UiElement chevron = ui.div(row).flex().shrink0().itemsCenter().justifyCenter().size(s.icon).textColor(c.textMuted);
    bool open = shown.open != nullptr && *shown.open;
    if (shown.open != nullptr) {
        chevron.pressable();
        formaChevron(ui, chevron.node(), FormaChevron(open ? FormaChevron_Down : FormaChevron_End), s.icon * 0.85f);
    }
    if (shown.icon != PrIconKind_None)
        formaIcon(ui, row.node(), shown.icon, s.icon).shrink0().textColor(c.textMuted);
    // The current item shows by its label's weight, apart from its detail and its badge.
    UiElement label = ui.div(row).minW(0).truncate();
    if (shown.current)
        label.bold();
    if (shown.detail.size == 0) {
        label.flex1().text(shown.label);
    } else {
        label.shrink(1).text(shown.label);
        // The detail's share of what does not fit is far larger, so that the label is cut only once it is all gone.
        ui.div(row).grow(1).shrink(1000).basisAuto().minW(0).truncate().textSize(s.textSmall).textColor(c.textMuted)
            .text(shown.detail);
    }
    PR_ASSERT(shown.actions.count() <= kPrFormaMaxTreeActions);
    for (uint32_t i = 0; i < shown.actions.count() && !off; ++i) {
        // Their room is kept while they do not show, so that the label does not move as the pointer passes.
        UiElement action = ui.div(row).flex().shrink0().itemsCenter().justifyCenter().size(s.icon * 1.25f)
            .rounded(s.radius * 0.5f).textColor(c.textMuted).pressable()
            .opacity(row.hovered() || e.focusVisible() ? 1.0f : 0.0f);
        if (action.hovered())
            action.bg(c.hover).textColor(c.text);
        formaIcon(ui, action.node(), shown.actions[i].icon, s.icon);
        action.semantics(PrSemanticNodeDesc{
            .role = PrSemanticRole_Button,
            .actions = PrSemanticActionFlag_Press,
            .name = shown.actions[i].name,
        });
        prFormaTooltip(ui.handle(), action, {.text = shown.actions[i].name});
        if (prUiActivated(context, action.node()))
            prUiSignal(context, node, &kFormaOwner, kActedSignal << i);
    }
    if (shown.mark != PrIconKind_None)
        formaIcon(ui, row.node(), shown.mark, s.icon * 0.85f).shrink0().textColor(c.textMuted);
    if (shown.badge.size != 0) {
        ui.div(row).shrink0().textSize(s.textSmall).tabularNums().textColor(formaTone(t, shown.badgeTone).softText)
            .text(shown.badge);
    }

    // Each key is claimed in every round, so that the claims do not change with the keys pressed.
    bool rtl = ui.nodeDirection(node) == PrTextDirection_Rtl;
    bool inward = prUiKeyPressed(context, node, PrAppKey(rtl ? PrAppKey_Left : PrAppKey_Right), 0);
    bool outward = prUiKeyPressed(context, node, PrAppKey(rtl ? PrAppKey_Right : PrAppKey_Left), 0);
    bool expand = prUiKeyPressed(context, node, PrAppKey_Down, PrAppModifierFlag_Alt);
    bool collapse = prUiKeyPressed(context, node, PrAppKey_Up, PrAppModifierFlag_Alt);
    bool toggled = shown.open != nullptr && prUiActivated(context, chevron.node());
    if (!off && shown.open != nullptr && (toggled || ((inward || expand) && !open) || ((outward || collapse) && open)))
        *shown.open = !open;

    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_TreeItem,
        .level = uint8_t(shown.depth + 1),
        .current = PrSemanticCurrent(shown.current ? PrSemanticCurrent_True : PrSemanticCurrent_None),
        .states = PrSemanticStateFlag_Selectable,
        .actions = PrSemanticActionFlag_Press,
        .name = shown.label,
    };
    char description[512];
    if (shown.detail.size != 0 && shown.badge.size != 0)
        semantics.description = formatToBuffer(Span<char>(description), "{} {}", shown.detail, shown.badge);
    else
        semantics.description = shown.detail.size != 0 ? shown.detail : shown.badge;
    if (shown.selected)
        semantics.states |= PrSemanticStateFlag_Selected;
    if (shown.open != nullptr) {
        semantics.states |= PrSemanticStateFlag_Expandable;
        semantics.states |= open ? PrSemanticStateFlag_Expanded : 0;
        semantics.actions |= open ? PrSemanticActionFlag_Collapse : PrSemanticActionFlag_Expand;
    }
    e.semantics(semantics);
    return !off && outward && !open ? TreeMove_Parent : TreeMove_None;
}

// What a flattened tree that does not virtualize provides: the item that the round created last.
struct FlatTrail {
    PrLayoutNode last;
};

// What an item of a flattened tree that does not virtualize provides: its parent, or none, and its depth.
struct FlatLink {
    PrLayoutNode parent;
    uint32_t depth;
};

// Returns the item of the round that is the parent of an item of `depth` created after `last`, the item created before
// it, or none: the nearest item before it that is shallower.
PrLayoutNode flatParent(UiBuilder& ui, PrLayoutNode last, uint32_t depth) {
    PrLayoutNode at = last;
    while (at != kPrLayoutNodeNone) {
        PrLayoutNode provider = kPrLayoutNodeNone;
        const FlatLink* link = ui.context<FlatLink>(at, 0, &provider);
        PR_ASSERT(link != nullptr && provider == at);
        if (link->depth < depth)
            break;
        at = link->parent;
    }
    return at;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaTree(PrUiBuilder* builder, PrLayoutNode parent, PrFormaTree tree) {
    UiBuilder ui(builder);
    UiElement e = ui.div(parent, tree.key).flexCol().gap(1).minW(0).focusGroup(PrUiFlag_FocusGroupY);
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Tree, .name = tree.name});
    ui.provide<TreeLevel>(e.node()) = TreeLevel{.item = kPrLayoutNodeNone, .group = e.node()};
    return e.node();
}

PrLayoutNode prFormaTreeItem(PrUiBuilder* builder, PrLayoutNode parent, PrFormaTreeItem item) {
    UiBuilder ui(builder);
    TreeLevel& level = levelOf(ui, parent);
    // The children of an item are in a group of it, after its row.
    if (level.group == kPrLayoutNodeNone) {
        UiElement group = ui.div(parent).flexCol().gap(1);
        group.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Group});
        level.group = group.node();
    }
    UiElement e = ui.div(level.group, item.key);
    TreeShown shown{
        .label = item.label,
        .icon = item.icon,
        .detail = item.detail,
        .mark = item.mark,
        .badge = item.badge,
        .badgeTone = item.badgeTone,
        .open = item.open,
        .selected = item.selected,
        .current = item.current,
        .heading = item.heading,
        .depth = level.depth,
        .actions = Span<const PrFormaTreeAction>(item.actions, item.actionCount),
    };
    if (buildItem(ui, e, shown, item.disabled) == TreeMove_Parent && level.item != kPrLayoutNodeNone)
        prUiSetFocus(ui.ui(), level.item);
    ui.provide<TreeLevel>(e.node()) = TreeLevel{
        .item = e.node(),
        .group = kPrLayoutNodeNone,
        .depth = uint8_t(level.depth + 1),
    };
    return e.node();
}

uint32_t prFormaTreeItemActed(PrUiBuilder* builder, PrLayoutNode item) {
    for (uint32_t i = 0; i < kPrFormaMaxTreeActions; ++i) {
        if (prUiSignaled(prUiBuilderUi(builder), item, &kFormaOwner, kActedSignal << i))
            return i;
    }
    return kPrFormaTreeActionNone;
}

PrLayoutNode prFormaFlatTree(PrUiBuilder* builder, PrLayoutNode parent, PrFormaFlatTree tree) {
    UiBuilder ui(builder);
    const PrFormaSizes& s = formaTokens(ui, parent).sizes;
    // The items are a focus group, which Tab enters once, and whose arrows the virtual list's keys take. An item that
    // the keys reveal shows its focus ring whole.
    UiElement e = ui.div(parent, tree.key).flexCol().w(uiFull()).minW(0).overflowYAuto().p(kFormaFocusReach)
        .scrollP(kFormaFocusReach).focusGroup(PrUiFlag_FocusGroupY);
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Tree, .name = tree.name});
    if (!tree.virtualized) {
        e.maxH(uiFull());
        ui.provide<FlatTrail>(e.node()) = FlatTrail{.last = kPrLayoutNodeNone};
        return e.node();
    }
    e.h(uiFull());
    formaProvideRows(ui, {.container = e.node(), .size = tree.rowSize > 0 ? tree.rowSize : s.controlSmall, .keys = true});
    return e.node();
}

PrLayoutNode prFormaFlatTreeItem(PrUiBuilder* builder, PrLayoutNode tree, PrFormaFlatTreeItem item) {
    UiBuilder ui(builder);
    UiElement e = UiElement(&ui, formaRow(ui, tree, item.key, item.index));
    TreeShown shown{
        .label = item.label,
        .icon = item.icon,
        .detail = item.detail,
        .mark = item.mark,
        .badge = item.badge,
        .badgeTone = item.badgeTone,
        .open = item.open,
        .selected = item.selected,
        .current = item.current,
        .heading = item.heading,
        .depth = item.depth,
        .actions = Span<const PrFormaTreeAction>(item.actions, item.actionCount),
    };
    TreeMove move = buildItem(ui, e, shown, item.disabled);
    PrUiVirtualList* list = formaRowsOf(ui, tree);
    if (list != nullptr) {
        // The parent may lie far from the window, where the list has not created it.
        if (move == TreeMove_Parent && item.parent != kPrUiVirtualListNone)
            prUiVirtualListFocus(ui.ui(), list, item.parent);
        return e.node();
    }
    PrLayoutNode provider = kPrLayoutNodeNone;
    FlatTrail* trail = ui.context<FlatTrail>(tree, 0, &provider);
    PR_ASSERT(trail != nullptr && provider == tree);
    PrLayoutNode up = flatParent(ui, trail->last, item.depth);
    if (move == TreeMove_Parent && up != kPrLayoutNodeNone)
        prUiSetFocus(ui.ui(), up);
    ui.provide<FlatLink>(e.node()) = FlatLink{.parent = up, .depth = item.depth};
    trail->last = e.node();
    return e.node();
}
