#include "pr/forma_sidebar.h"

#include "pr/forma_button.h"
#include "pr/forma_tooltip.h"
#include "pr/format.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

constexpr float kWidthEm = 18;          // a sidebar's width while it is open, in its text's size
constexpr double kMotion = 200;         // the milliseconds that a sidebar takes to open or collapse
constexpr float kStatus = 14;           // the side of the icon that says how an item stands
constexpr float kDot = 6;               // the diameter of the dot that marks an item
constexpr float kFloatingMargin = 8;    // around a floating sidebar

// The owner of a sidebar's tween (prUiTween).
constexpr char kTweenOwner = 0;

// What a sidebar keeps on itself: whether it is open, unless the caller binds that, and whether a round has set that.
struct SidebarState {
    bool open;
    bool made;
};

// What a sidebar provides to what it holds: whether it is open, how far it is through opening, from 0 as collapsed to 1
// as open, how it collapses, and whether it is at the end of its parent.
struct SidebarContext {
    bool* open;
    float openness;
    PrFormaSidebarCollapse collapse;
    bool end;
};

// What a submenu provides to its items: the item that shows and hides it.
struct SubmenuContext {
    PrLayoutNode item;
};

const SidebarContext& sidebarOf(UiBuilder& ui, PrLayoutNode node) {
    const SidebarContext* sidebar = ui.context<SidebarContext>(node);
    PR_ASSERT(sidebar != nullptr);
    return *sidebar;
}

// Returns true if the sidebar shows its items' icons alone: it is collapsed to them, and done moving there.
bool iconsOnly(const SidebarContext& sidebar) {
    return sidebar.collapse == PrFormaSidebarCollapse_Icons && sidebar.openness == 0;
}

// Returns the space before and after an item's icon, which centers the icon in the rail of a sidebar collapsed to its
// icons, and is the sidebar's padding.
float itemPad(const PrFormaSizes& sizes) {
    return (sizes.controlSmall - sizes.icon) / 2;
}

// Creates the row of an item of a sidebar, or of a submenu's item: its icon, then its label, unless the sidebar shows
// its icons alone. The current item is lit.
UiElement itemRow(UiBuilder& ui, PrLayoutNode parent, PrUiKey key, const SidebarContext& sidebar, PrIconKind icon,
        PrStringView label, bool current, bool disabled, bool sub) {
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    float pad = itemPad(s);
    UiElement row = ui.div(parent, key).flex().itemsCenter().gap(pad).h(sub ? s.controlSmall - 4 : s.controlSmall)
        .shrink0().px(pad).rounded(s.radius).whitespaceNowrap().overflowHidden().cursorPointer().pressable()
        .focusable().disabled(disabled).scrollM(kFormaFocusReach).transitionColors();
    if (current)
        row.bg(c.surface).textColor(c.text).medium().shadowXs();
    else
        row.textColor(c.textMuted);
    if (row.isDisabled())
        row.opacity(0.5f).cursorNotAllowed();
    else if (!current)
        row.hoverBg(c.hover).hoverText(c.text);
    formaFocusRing(row, t, row.focusVisible());
    if (icon != PrIconKind_None)
        formaIcon(ui, row.node(), icon, s.icon).shrink0();
    if (!iconsOnly(sidebar))
        ui.div(row).flex1().minW(0).truncate().text(label);
    return row;
}

// Shows `label` as the tooltip of `row` while the sidebar shows its items' icons alone.
void iconTooltip(UiBuilder& ui, PrLayoutNode row, const SidebarContext& sidebar, PrStringView label) {
    if (iconsOnly(sidebar))
        prFormaTooltip(ui.handle(), row,
            {.text = label, .side = PrFormaSide(sidebar.end ? PrFormaSide_Start : PrFormaSide_End)});
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaSidebar(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSidebar sidebar) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;

    // The room that the sidebar takes in its parent, which clips the sidebar as it narrows.
    UiElement e = ui.div(parent, sidebar.key).flex().shrink0().overflowHidden();
    if (sidebar.end)
        e.justifyEnd();
    SidebarState& kept = ui.state<SidebarState>(e.node());
    if (!kept.made)
        kept = SidebarState{.open = true, .made = true};
    bool* open = sidebar.open != nullptr ? sidebar.open : &kept.open;
    bool offcanvas = sidebar.collapse == PrFormaSidebarCollapse_Offcanvas;
    bool shows = sidebar.collapse == PrFormaSidebarCollapse_None || *open;
    PrLayoutEasing easing = uiCubicBezier(0, 0, 0.2, 1);
    float openness = prUiTween(context, e.node(), &kTweenOwner, 0, shows ? 1.0f : 0.0f, kMotion, 0, &easing);

    float pad = itemPad(s);
    float margin = sidebar.floating ? kFloatingMargin : 0;
    float width = sidebar.width > 0 ? sidebar.width : kWidthEm * s.textSize;
    // Collapsed to its icons, the sidebar is as wide as an item's icon and padding, its own padding, and its borders.
    float borders = sidebar.floating ? 2 : 1;
    float collapsed = sidebar.collapse == PrFormaSidebarCollapse_Icons ? s.controlSmall + 2 * pad + 2 * margin + borders : 0;
    e.w(collapsed + (width - collapsed) * openness).p(margin);
    if (offcanvas && !shows) {
        if (openness == 0)
            return kPrLayoutNodeNone;
        // What moves off takes no input, and is no longer there to a reader.
        prUiAddFlags(context, e.node(), PrUiFlag_Inert);
        e.hideSemantics();
    }

    // The sidebar keeps its width as it moves off, and narrows to its rail as it collapses to its icons.
    UiElement panel = ui.div(e).relative().flexCol().gap(pad).py(pad * 2).px(pad).bg(c.sunken);
    if (offcanvas)
        panel.w(width - 2 * margin).shrink0();
    else
        panel.flex1().minW(0);
    if (sidebar.floating)
        panel.rounded(s.radiusLarge).border(1).borderColor(c.border).shadowSm();
    else if (sidebar.end)
        panel.borderS(1).borderColor(c.border);
    else
        panel.borderE(1).borderColor(c.border);
    panel.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Navigation, .name = sidebar.name});
    ui.provide<SidebarContext>(panel.node()) = SidebarContext{
        .open = open,
        .openness = openness,
        .collapse = sidebar.collapse,
        .end = sidebar.end,
    };

    // The rail along the inner edge, which the trigger stands for to the keyboard and a reader.
    if (sidebar.collapse != PrFormaSidebarCollapse_None) {
        UiElement rail = ui.div(panel).absolute().insetY(0).w(pad).cursorEwResize().pressable().hideSemantics();
        if (sidebar.end)
            rail.start(0);
        else
            rail.end(0);
        if (rail.hovered()) {
            UiElement line = ui.div(rail).absolute().insetY(0).w(2).bg(c.borderStrong);
            if (sidebar.end)
                line.start(0);
            else
                line.end(0);
        }
        if (prUiActivated(context, rail.node()))
            *open = !*open;
    }
    return panel.node();
}

PrLayoutNode prFormaSidebarContent(PrUiBuilder* builder, PrLayoutNode sidebar) {
    UiBuilder ui(builder);
    PrLayoutNode provider = kPrLayoutNodeNone;
    PR_ASSERT(ui.context<SidebarContext>(sidebar, 0, &provider) != nullptr && provider == sidebar);
    float pad = itemPad(formaTokens(ui, sidebar).sizes);
    // The content reaches the sidebar's sides, so that it clips the items' focus rings no closer than the padding.
    UiElement e = ui.div(sidebar).flex1().minH(0).flexCol().gap(pad * 2).mx(-pad).px(pad).overflowYScroll()
        .focusGroup(PrUiFlag_FocusGroupY);
    return e.node();
}

PrLayoutNode prFormaSidebarGroup(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSidebarGroup group) {
    UiBuilder ui(builder);
    const SidebarContext& sidebar = sidebarOf(ui, parent);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    UiElement e = ui.div(parent, group.key).flexCol();
    if (!group.scrolls)
        e.shrink0();
    else if (group.maxHeight > 0)
        e.shrink0().maxH(uiPct(group.maxHeight));
    else
        e.minH(0);
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Group, .name = group.label});
    // The label names the group, and folds away as the sidebar collapses to its icons.
    float shown = sidebar.collapse == PrFormaSidebarCollapse_Icons ? sidebar.openness : 1;
    ui.div(e).flex().itemsCenter().h(s.controlSmall * shown).px(itemPad(s)).textSize(s.textSmall).medium()
        .textColor(t.colors.textMuted).truncate().opacity(shown).shrink0().hideSemantics().text(group.label);
    UiElement items = ui.div(e).flexCol().gap(2);
    // As the content does, the items reach the sides, so that the focus rings are not clipped.
    if (group.scrolls)
        items.minH(0).mx(-itemPad(s)).px(itemPad(s)).py(kFormaFocusReach).overflowYAuto();
    return items.node();
}

PrLayoutNode prFormaSidebarItem(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSidebarItem item) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const SidebarContext& sidebar = sidebarOf(ui, parent);
    const SubmenuContext* submenu = ui.context<SubmenuContext>(parent);
    UiElement row = itemRow(ui, parent, item.key, sidebar, item.icon, item.label, item.current, item.disabled,
        submenu != nullptr);
    row.focusDefault(item.current && !row.isDisabled());
    const PrFormaTokens& t = formaTokens(ui, parent);
    if (item.status != PrIconKind_None && !iconsOnly(sidebar)) {
        bool muted = item.statusTone == PrFormaTone_Neutral;
        UiElement status = ui.div(row).shrink0()
            .textColor(muted ? t.colors.textMuted : formaTone(t, item.statusTone).softText);
        formaIcon(ui, status, item.status, kStatus);
    }
    if (item.dot && !iconsOnly(sidebar))
        ui.div(row).shrink0().size(kDot).rounded(kDot / 2).bg(t.colors.success);
    if (item.badge.size > 0 && !iconsOnly(sidebar)) {
        ui.div(row).shrink0().textSize(t.sizes.textSmall).tabularNums().textColor(t.colors.textMuted).text(item.badge);
    }
    char tip[256];
    if (item.description.size > 0) {
        PrStringView text = formatToBuffer(Span<char>(tip), "{}: {}", item.label, item.description);
        PrFormaSide side = PrFormaSide(sidebar.end ? PrFormaSide_Start : PrFormaSide_End);
        prFormaTooltip(ui.handle(), row, {.text = text, .side = side});
    } else {
        iconTooltip(ui, row.node(), sidebar, item.label);
    }

    // An item of a submenu goes back to the submenu's item by the arrow toward the start.
    if (submenu != nullptr) {
        PrAppKey back = ui.nodeDirection(row.node()) == PrTextDirection_Rtl ? PrAppKey_Right : PrAppKey_Left;
        if (prUiKeyPressed(context, row.node(), back, 0))
            prUiSetFocus(context, submenu->item);
    }

    // The link is named by its label and its badge, as its content would name it, which the rail hides, unless its
    // tooltip says in words what the badge does.
    char joined[256];
    PrStringView name = item.label;
    if (item.badge.size > 0 && item.description.size == 0)
        name = formatToBuffer(Span<char>(joined), "{} {}", item.label, item.badge);
    row.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_Link,
        .current = PrSemanticCurrent(item.current ? PrSemanticCurrent_Page : PrSemanticCurrent_None),
        .actions = PrSemanticActionFlag_Press,
        .name = name,
    });
    return row.node();
}

PrLayoutNode prFormaSidebarSubmenu(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSidebarSubmenu submenu) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const SidebarContext& sidebar = sidebarOf(ui, parent);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    UiElement row = itemRow(ui, parent, submenu.key, sidebar, submenu.icon, submenu.label, false, submenu.disabled, false);
    bool* open = submenu.open != nullptr ? submenu.open : &ui.state<FormaFloat>(row.node()).open;
    // A sidebar collapsed to its icons has no room for a submenu, and opens to show it.
    bool folded = sidebar.collapse == PrFormaSidebarCollapse_Icons && !*sidebar.open;
    if (!row.isDisabled()) {
        bool rtl = ui.nodeDirection(row.node()) == PrTextDirection_Rtl;
        PrAppKey forward = rtl ? PrAppKey_Left : PrAppKey_Right;
        PrAppKey back = rtl ? PrAppKey_Right : PrAppKey_Left;
        if (prUiActivated(context, row.node())) {
            if (folded)
                *sidebar.open = *open = true;
            else
                *open = !*open;
        }
        if (!*open && prUiKeyPressed(context, row.node(), forward, 0))
            *sidebar.open = *open = true;
        if (*open && prUiKeyPressed(context, row.node(), back, 0))
            *open = false;
    }
    if (!iconsOnly(sidebar))
        formaChevron(ui, row.node(), *open ? FormaChevron_Down : FormaChevron_End, s.icon).shrink0();
    iconTooltip(ui, row.node(), sidebar, submenu.label);
    PrSemanticStateFlags expanded = *open ? PrSemanticStateFlag_Expanded : PrSemanticStateFlags(0);
    row.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_Button,
        .states = PrSemanticStateFlag_Expandable | expanded,
        .actions = PrSemanticActionFlag_Press,
        .name = submenu.label,
    });
    if (!*open || folded)
        return kPrLayoutNodeNone;

    // The submenu hangs from a line below the item's icon.
    float pad = itemPad(s);
    UiElement list = ui.div(parent).flexCol().gap(2).shrink0().ms(pad + s.icon / 2).ps(pad).borderS(1)
        .borderColor(t.colors.border);
    list.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Group, .name = submenu.label});
    ui.provide<SubmenuContext>(list.node()) = SubmenuContext{.item = row.node()};
    prUiControls(context, row.node(), list.node());
    return list.node();
}

PrLayoutNode prFormaSidebarTrigger(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSidebarTrigger trigger) {
    PrLayoutNode button = prFormaButton(builder, parent, {
        .key = trigger.key,
        .label = trigger.label.size > 0 ? trigger.label : PrStringView("Sidebar"),
        .icon = PrIconKind_Sidebar,
        .iconOnly = true,
    }, {.variant = PrFormaButtonVariant_Ghost, .size = PrFormaSize_Small});
    if (prFormaActivated(builder, button))
        *trigger.open = !*trigger.open;
    PrUi* context = prUiBuilderUi(builder);
    prUiOpens(context, button, PrSemanticPopup_None, *trigger.open);
    if (trigger.sidebar != kPrLayoutNodeNone)
        prUiControls(context, button, trigger.sidebar);
    return button;
}
