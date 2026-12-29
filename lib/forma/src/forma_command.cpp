#include "pr/forma_command.h"

#include "pr/format.h"
#include "pr/span.h"

#include "forma/src/forma.h"
#include "forma/src/forma_text_input.h"

namespace pr_impl {

namespace {

// The greatest height of a command menu's list, in px, past which it scrolls, unless its caller gives one.
constexpr float kListHeight = 300;

// The width of a command palette, and how far below the top of the window it sits, in px.
constexpr float kPaletteWidth = 512;
constexpr float kPaletteTop = 96;

// The width of a command menu that an element opens, in px, unless its caller gives one.
constexpr float kPopoverWidth = 320;
constexpr float kDot = 6;               // the diameter of the dot that marks an item

// What a command menu's list provides to its groups and items: the search, which keeps their state.
struct CommandList {
    PrLayoutNode search;
};

// Creates the search and the list of a command menu in `frame`, and returns the list.
PrLayoutNode commandMenu(UiBuilder& ui, UiElement& frame, const PrFormaTokens& t, PrFormaCommand command,
        PrFormaTextChange* PR_NULLABLE change) {
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    PrUi* context = ui.ui();
    frame.flexCol().overflowHidden().bg(c.surface);
    UiElement bar = ui.div(frame).flex().itemsCenter().ps(s.padding).borderB(1).borderColor(c.border);
    formaIcon(ui, bar.node(), PrIconKind_Search, s.icon).textColor(c.textMuted);
    FormaTextInput input{
        .semantics = {
            .role = PrSemanticRole_Combobox,
            .popup = PrSemanticPopup_Listbox,
            .states = PrSemanticStateFlag_Expanded,
            .name = command.name,
        },
        .key = command.key,
        .text = command.text,
        .placeholder = command.placeholder,
        .size = PrFormaSize_Large,
        .bare = true,
    };
    PrFormaTextChange made{};
    UiElement search = formaTextInput(ui, bar.node(), input, &made);
    if (change != nullptr)
        *change = made;
    PrLayoutNode field = search.node();
    FormaActiveList& state = ui.state<FormaActiveList>(field);
    state.virtualized = command.virtualized;
    formaActiveKeep(ui, state);
    if (made.changed || !formaActiveAny(state))
        state.takesFirst = true;
    if (prUiKeyPressed(context, field, PrAppKey_Down, 0))
        formaActiveStep(ui, state, PrUiStep_Next);
    if (prUiKeyPressed(context, field, PrAppKey_Up, 0))
        formaActiveStep(ui, state, PrUiStep_Previous);
    if (prUiKeyPressed(context, field, PrAppKey_Enter, 0))
        state.chosen = formaActiveAny(state);

    // A press in the list leaves focus in the search.
    float height = command.height > 0 ? command.height : kListHeight;
    UiElement list = ui.div(frame).flexCol().p(4).maxH(height).overflowYAuto().scrollP(4).keepsFocus();
    list.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Listbox, .name = command.name});
    prUiControls(context, field, list.node());
    ui.provide<CommandList>(list.node()) = CommandList{.search = field};
    PrUiVirtualList* rows = nullptr;
    if (command.virtualized) {
        float size = command.rowSize > 0 ? command.rowSize : s.controlSmall;
        rows = formaProvideRows(ui, {.container = list.node(), .size = size});
    }
    formaActiveList(ui, state, list.node(), rows);
    return list.node();
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaCommand(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCommand command,
        PrFormaTextChange* PR_NULLABLE change) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    UiElement frame =
        ui.div(parent).w(uiFull()).rounded(t.sizes.radiusLarge).border(1).borderColor(t.colors.border).shadowXs();
    return commandMenu(ui, frame, t, command, change);
}

PrLayoutNode prFormaCommandDialog(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCommandDialog dialog,
        PrFormaTextChange* PR_NULLABLE change) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    if (!*dialog.open)
        return kPrLayoutNodeNone;
    const PrFormaTokens& t = formaTokens(ui, parent);
    PrColor scrim{0, 0, 0, t.dark ? 0.6f : 0.4f};
    PrUiKey key = formaPortalKey(ui, parent, FormaFloatKind_CommandDialog, dialog.command.key);
    UiElement e = ui.dialog(parent, key, scrim, {.top = kPaletteTop});
    PrClockTime shownAt = formaShownAt(ui, ui.state<FormaFloat>(e.node()), true);
    formaFloatText(e, t);
    e.w(kPaletteWidth).maxW(uiFull()).rounded(t.sizes.radiusLarge * 1.5f).border(1).borderColor(t.colors.border)
        .shadow2xl(PrColor{0, 0, 0, t.dark ? 0.6f : 0.25f});
    formaEnter(e, shownAt, UiAway{.opacity = 0, .scale = 0.96f});
    PrLayoutNode list = commandMenu(ui, e, t, dialog.command, change);
    e.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_Dialog,
        .states = PrSemanticStateFlag_Modal,
        .name = dialog.command.name,
    });
    // The round that chooses an item or dismisses the palette still shows it, and the next removes it.
    bool close = prUiKeyPressed(context, e.node(), PrAppKey_Escape, 0) || prUiPressedOutside(context, e.node(), 0);
    if (close || prUiActivatedWithin(context, list))
        *dialog.open = false;
    return list;
}

PrLayoutNode prFormaCommandPopover(PrUiBuilder* builder, PrLayoutNode trigger, PrFormaCommandPopover popover,
        PrFormaTextChange* PR_NULLABLE change) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    FormaFloat& kept = ui.state<FormaFloat>(trigger, FormaFloatKind_Popover);
    if (prUiActivated(context, trigger))
        *popover.open = !*popover.open;
    prUiOpens(context, trigger, PrSemanticPopup_Dialog, *popover.open);
    PrClockTime shownAt = formaShownAt(ui, kept, *popover.open);
    if (!*popover.open)
        return kPrLayoutNodeNone;
    const PrFormaTokens& t = formaTokens(ui, trigger);
    UiElement content = ui.popup({
        .from = trigger,
        .key = formaPortalKey(ui, trigger, FormaFloatKind_Popover, popover.command.key),
        .anchor = trigger,
        .placement = formaPlacement(ui, trigger, popover.side, popover.align, 6),
    });
    formaPanel(content, t);
    formaEnter(content, shownAt, kFormaPanelAway);
    content.flexCol().w(popover.width > 0 ? popover.width : kPopoverWidth);
    PrLayoutNode list = commandMenu(ui, content, t, popover.command, change);
    content.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Dialog, .name = popover.command.name});
    prUiControls(context, trigger, content.node());
    // The round that chooses an item or dismisses the menu still shows it, and the next closes it.
    if (content.dismissed(trigger) || prUiActivatedWithin(context, list))
        *popover.open = false;
    return list;
}

PrLayoutNode prFormaCommandGroup(PrUiBuilder* builder, PrLayoutNode list, PrStringView heading) {
    UiBuilder ui(builder);
    PR_ASSERT(formaRowsOf(ui, list) == nullptr);
    const PrFormaTokens& t = formaTokens(ui, list);
    const PrFormaSizes& s = t.sizes;
    UiElement group = ui.div(list).flexCol().shrink0();
    if (heading.size > 0) {
        ui.div(group).px(s.padding * 0.6f).py(s.gap * 0.75f).textSize(s.textSmall).medium()
            .textColor(t.colors.textMuted).text(heading);
    }
    group.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Group, .name = heading});
    return group.node();
}

PrLayoutNode prFormaCommandItem(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCommandItem item) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    const CommandList* command = ui.context<CommandList>(parent);
    PR_ASSERT(command != nullptr);
    FormaActiveList& state = ui.state<FormaActiveList>(command->search);
    UiElement row = UiElement(&ui, formaRow(ui, parent, item.key, item.index)).flex().itemsCenter().gap(s.gap)
        .shrink0().minH(s.controlSmall).px(s.padding * 0.6f).rounded(s.radius * 0.75f).whitespaceNowrap()
        .cursorDefault().scrollM(4).pressable().disabled(item.disabled);
    bool off = row.isDisabled();
    if (formaActiveOption(ui, state, command->search, row, item.index))
        row.bg(formaOver(c.hover, c.surface));
    row.textColor(off ? c.textDisabled : c.text);
    if (item.icon != PrIconKind_None)
        formaIcon(ui, row.node(), item.icon, s.icon).textColor(off ? c.textDisabled : c.textMuted);
    // The label gives way last, as the detail only tells it from others.
    if (item.detail.isEmpty()) {
        ui.div(row).flex1().truncate().text(item.label);
    } else {
        ui.div(row).minW(0).truncate().text(item.label);
        ui.div(row).flex1().minW(0).truncate().textEnd().textSize(s.textSmall)
            .textColor(c.textMuted).text(item.detail);
    }
    if (item.dot)
        ui.div(row).shrink0().size(kDot).rounded(kDot / 2).bg(c.success);
    if (item.badge.size > 0)
        ui.div(row).shrink0().textSize(s.textSmall).tabularNums().textColor(c.textMuted).text(item.badge);
    if (item.shortcut.size > 0)
        ui.div(row).ps(s.gap * 2).textSize(s.textSmall).textColor(c.textMuted).tracking(0.5f).text(item.shortcut);
    char joined[256];
    PrStringView description = item.detail.isEmpty() ? item.shortcut : item.detail;
    if (!item.description.isEmpty() && !item.detail.isEmpty())
        description = formatToBuffer(Span<char>(joined), "{}, {}", item.detail, item.description);
    else if (!item.description.isEmpty())
        description = item.description;
    row.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_Option,
        .actions = PrSemanticActionFlag_Press,
        .name = item.label,
        .description = description,
    });
    return row.node();
}

PrLayoutNode prFormaCommandSeparator(PrUiBuilder* builder, PrLayoutNode list) {
    UiBuilder ui(builder);
    PR_ASSERT(formaRowsOf(ui, list) == nullptr);
    const PrFormaTokens& t = formaTokens(ui, list);
    return ui.div(list).shrink0().h(1).mx(-4).my(4).bg(t.colors.border).node();
}

PrLayoutNode prFormaCommandEmpty(PrUiBuilder* builder, PrLayoutNode list, PrStringView text) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, list);
    return ui.div(list).flex().itemsCenter().justifyCenter().py(t.sizes.padding * 1.5f).textColor(t.colors.textMuted)
        .text(text).node();
}
