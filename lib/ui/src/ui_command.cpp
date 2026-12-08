// Commands in an interface of lib/ui: scopes of key bindings.

#include "pr/ui_command.h"

namespace pr_impl {

namespace {

// Returns true if an entry point may offer the command. The command must exist and take no required parameter.
bool isOffered(const PrCommandRegistry* registry, PrCommandIndex index) {
    return index != kPrCommandMissing && prCommandRegistryIsDirect(registry, index);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prUiCommandScope(PrUi* ui, PrLayoutNode node, PrCommandRegistry* registry, const PrAppKeymap* keymap, PrStringView context) {
    // A press within the scope focuses the scope's node, unless the press lands on something focusable inside it. The
    // scope's bindings then take the keys while the user works in that region.
    prUiAddFlags(ui, node, PrUiFlag_PressFocus);
    for (uint32_t i = 0; i < prAppKeymapCount(keymap); ++i) {
        PrAppKeyBinding binding = prAppKeymapBinding(keymap, i);
        if (binding.context != context)
            continue;
        PrCommandIndex index = prCommandRegistryFind(registry, binding.commandId);
        if (!isOffered(registry, index))
            continue;
        bool pressed;
        if (binding.kind == PrAppKeyBindingKind_Override)
            pressed = prUiKeyCaptured(ui, node, binding.chord.key, binding.chord.modifiers);
        else
            pressed = prUiKeyPressed(ui, node, binding.chord.key, binding.chord.modifiers);
        // A command that runs once for each press takes the repeats of its held chord, and does nothing with them.
        bool once = (prCommandRegistryCommand(registry, index).flags & PrCommandFlag_Once) != 0;
        if (pressed && !(once && prUiKeyRepeated(ui)))
            prCommandRegistryRunDirect(registry, prCommandRegistryCommand(registry, index).id);
    }
}
