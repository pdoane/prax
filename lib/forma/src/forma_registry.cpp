#include "pr/forma_registry.h"

#include "pr/forma_command.h"
#include "pr/forma_menu.h"
#include "pr/forma_tooltip.h"
#include "pr/hash.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"

#include "forma/src/forma.h"
#include "forma/src/forma_menu.h"
#include "forma/src/forma_toggle.h"

namespace pr_impl {

namespace {

// What a node provides to the entry points created under it: the registry and the keymap, and the generations of what
// they show, which a kept build that reads them holds.
PR_NO_PADDING_BEGIN
struct Provided {
    PrCommandRegistry* registry;
    const PrAppKeymap* PR_NULLABLE keymap;
    uint64_t state;
    uint64_t bindings;
};
PR_NO_PADDING_END

// Returns what `node` or the nearest node above it provides, asserting that one does.
const Provided& providedAt(UiBuilder& ui, PrLayoutNode node) {
    const Provided* provided = ui.context<Provided>(node);
    PR_ASSERT(provided != nullptr);
    return *provided;
}

// Returns the text of the chord that `keymap` binds first to `commandId`, or the null string if it binds none.
PrRawString shortcutOf(const PrAppKeymap* PR_NULLABLE keymap, PrStringView commandId) {
    PrAppChord chord{};
    if (keymap == nullptr || !prAppKeymapChord(keymap, commandId, &chord))
        return prRawStringNull();
    return prAppChordText(chord);
}

// A command as an entry point shows it: its registry, its description, whether it cannot run, whether it is checked,
// and the text of its chord, which the entry point resets.
struct Shown {
    PrCommandRegistry* registry = nullptr;
    PrCommandDesc desc{};
    bool disabled = false;
    bool checked = false;
    PrRawString shortcut = prRawStringNull();

    // Runs the command, as an entry point that passes no arguments does.
    void run() const { prCommandRegistryRunDirect(registry, desc.id); }
};

// Writes to `out` the command `commandId` of the registry that `node` or the nearest node above it provides. Returns
// false if the registry has no such command.
bool shownAt(UiBuilder& ui, PrLayoutNode node, PrStringView commandId, Shown& out) {
    const Provided& provided = providedAt(ui, node);
    PrCommandIndex index = prCommandRegistryFind(provided.registry, commandId);
    if (index == kPrCommandMissing)
        return false;
    PrCommandStateFlags state = prCommandRegistryState(provided.registry, index);
    out.registry = provided.registry;
    out.desc = prCommandRegistryCommand(provided.registry, index);
    out.disabled = (state & PrCommandStateFlag_Disabled) != 0 || !prCommandRegistryIsDirect(provided.registry, index);
    out.checked = (state & PrCommandStateFlag_Checked) != 0;
    out.shortcut = shortcutOf(provided.keymap, commandId);
    return true;
}

// Returns the words that `entry` shows for `command`: its label, or else the command's title.
PrStringView wordsOf(const PrFormaRegistryEntry& entry, const Shown& command) {
    return entry.label.isNull() ? command.desc.title : entry.label;
}

// Returns true if the palette lists the command at `index`: it is not hidden, takes no required parameter, and matches
// `query`.
bool listed(const PrCommandRegistry* registry, PrCommandIndex index, PrStringView query) {
    PrCommandDesc desc = prCommandRegistryCommand(registry, index);
    return (desc.flags & PrCommandFlag_Hidden) == 0 && prCommandRegistryIsDirect(registry, index) &&
        prCommandMatches(query, desc.title, desc.category);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prFormaProvideRegistry(PrUiBuilder* builder, PrLayoutNode node, PrCommandRegistry* registry,
        const PrAppKeymap* PR_NULLABLE keymap) {
    UiBuilder ui(builder);
    ui.provide<Provided>(node) = Provided{
        .registry = registry,
        .keymap = keymap,
        .state = prCommandRegistryStateGeneration(registry),
        .bindings = keymap != nullptr ? prAppKeymapGeneration(keymap) : 0,
    };
}

PrLayoutNode prFormaRegistryMenuItem(PrUiBuilder* builder, PrLayoutNode menu, PrFormaRegistryEntry entry) {
    UiBuilder ui(builder);
    Shown command;
    if (!shownAt(ui, menu, entry.command, command))
        return kPrLayoutNodeNone;
    PrStringView shortcut = prRawStringView(&command.shortcut);
    if ((command.desc.flags & PrCommandFlag_Checkable) != 0) {
        bool on = command.checked;
        PrFormaMenuCheck check{
            .key = entry.key,
            .label = wordsOf(entry, command),
            .shortcut = shortcut,
            .value = &on,
            .disabled = command.disabled,
        };
        PrLayoutNode node = formaMenuCheck(ui, menu, check, false).node();
        prRawStringReset(&command.shortcut);
        if (on != command.checked)
            command.run();
        return node;
    }
    PrFormaMenuItem item{
        .key = entry.key,
        .label = wordsOf(entry, command),
        .shortcut = shortcut,
        .icon = entry.icon,
        .danger = (command.desc.flags & PrCommandFlag_Danger) != 0,
        .disabled = command.disabled,
    };
    PrLayoutNode node = prFormaMenuItem(builder, menu, item);
    prRawStringReset(&command.shortcut);
    if (!command.disabled && prFormaActivated(builder, node))
        command.run();
    return node;
}

PrLayoutNode prFormaRegistryButton(PrUiBuilder* builder, PrLayoutNode parent, PrFormaRegistryEntry entry,
        PrFormaButtonStyle style) {
    UiBuilder ui(builder);
    Shown command;
    if (!shownAt(ui, parent, entry.command, command))
        return kPrLayoutNodeNone;
    PrFormaButton button{
        .key = entry.key,
        .label = wordsOf(entry, command),
        .icon = entry.icon,
        .iconOnly = entry.iconOnly,
        .disabled = command.disabled,
    };
    PrLayoutNode node = prFormaButton(builder, parent, button, style);
    prFormaTooltip(builder, node, {.text = command.desc.title, .shortcut = prRawStringView(&command.shortcut)});
    prRawStringReset(&command.shortcut);
    if (!command.disabled && prFormaActivated(builder, node))
        command.run();
    return node;
}

PrLayoutNode prFormaRegistryToggle(PrUiBuilder* builder, PrLayoutNode parent, PrFormaRegistryEntry entry,
        PrFormaToggleStyle style) {
    UiBuilder ui(builder);
    Shown command;
    if (!shownAt(ui, parent, entry.command, command))
        return kPrLayoutNodeNone;
    PR_ASSERT((command.desc.flags & PrCommandFlag_Checkable) != 0);
    bool on = command.checked;
    PrFormaToggle toggle{
        .key = entry.key,
        .pressed = &on,
        .label = wordsOf(entry, command),
        .icon = entry.icon,
        .iconOnly = entry.iconOnly,
        .disabled = command.disabled,
    };
    PrLayoutNode node = formaToggle(ui, parent, toggle, style, false).node();
    prFormaTooltip(builder, node, {.text = command.desc.title, .shortcut = prRawStringView(&command.shortcut)});
    prRawStringReset(&command.shortcut);
    if (on != command.checked)
        command.run();
    return node;
}

PrLayoutNode prFormaRegistryPalette(PrUiBuilder* builder, PrLayoutNode parent, PrFormaRegistryPalette palette,
        PrFormaTextChange* PR_NULLABLE change) {
    UiBuilder ui(builder);
    const Provided& provided = providedAt(ui, parent);
    PrCommandRegistry* registry = provided.registry;
    PrFormaCommandDialog dialog{
        .open = palette.open,
        .command = {.key = palette.key, .text = palette.text, .placeholder = palette.placeholder, .name = palette.name},
    };
    PrFormaTextChange made{};
    PrLayoutNode list = prFormaCommandDialog(builder, parent, dialog, &made);
    if (change != nullptr)
        *change = made;
    if (list == kPrLayoutNodeNone)
        return list;
    PrStringView query = made.changed ? made.text : palette.text;
    RawArray<PrCommandIndex> shown;
    for (PrCommandIndex i = 0; i < prCommandRegistryCount(registry); ++i) {
        if (listed(registry, i, query))
            shown.push(i);
    }
    if (shown.count == 0) {
        prFormaCommandEmpty(builder, list, palette.empty);
        return list;
    }
    // The command that the palette runs. It runs once the list is built, so that it changes nothing that the list
    // reads.
    PrCommandIndex chosen = kPrCommandMissing;
    for (uint32_t i = 0; i < shown.count; ++i) {
        PrStringView category = prCommandRegistryCommand(registry, shown.data[i]).category;
        bool grouped = false;
        for (uint32_t j = 0; j < i && !grouped; ++j)
            grouped = prCommandRegistryCommand(registry, shown.data[j]).category == category;
        if (grouped)
            continue;
        PrLayoutNode group = prFormaCommandGroup(builder, list, category);
        for (uint32_t j = i; j < shown.count; ++j) {
            PrCommandDesc desc = prCommandRegistryCommand(registry, shown.data[j]);
            if (desc.category != category)
                continue;
            PrCommandStateFlags state = prCommandRegistryState(registry, shown.data[j]);
            PrRawString shortcut = shortcutOf(provided.keymap, desc.id);
            PrFormaCommandItem item{
                .key = prHashString(desc.id, 0),
                .label = desc.title,
                .shortcut = prRawStringView(&shortcut),
                .disabled = (state & PrCommandStateFlag_Disabled) != 0,
            };
            if (prFormaActivated(builder, prFormaCommandItem(builder, group, item)) && !item.disabled)
                chosen = shown.data[j];
            prRawStringReset(&shortcut);
        }
    }
    shown.reset();
    if (chosen != kPrCommandMissing)
        prCommandRegistryRunDirect(registry, prCommandRegistryCommand(registry, chosen).id);
    return list;
}
