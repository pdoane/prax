// Forma's entry points for commands: the menu items, buttons, toggles and command palette that run the commands of a
// registry (pr/command.h), and show the chords that a keymap binds to them (pr/app_keymap.h).
//
// A node provides a registry and its keymap to the entry points created under it (prFormaProvideRegistry). An entry
// point shows its command's title, the chord of the command's first binding, and whether the command is disabled or
// checked, and runs the command by its id through the registry, as a scope of key bindings does (pr/ui_command.h). It
// runs only a command that takes no required parameter (prCommandRegistryIsDirect), and shows one that takes one as
// disabled. A command runs during the build of the round whose input asked for it.
//
// What a node provides holds the registry's state generation and the keymap's generation, so that a kept build that
// shows entry points builds again as either changes. An application whose model changes what its commands' state
// functions report says so (prCommandRegistryStateChanged).

#pragma once

#include "pr/app_keymap.h"
#include "pr/command.h"
#include "pr/forma.h"
#include "pr/forma_button.h"
#include "pr/forma_text_field.h"
#include "pr/forma_toggle.h"
#include "pr/icon.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Makes `node`, an element that `builder` created in the current round, provide `registry`, and `keymap`, or no chords
// if it is null, to the entry points created under it, and to the content of what floats from them. The registry and
// the keymap must outlive the round.
void prFormaProvideRegistry(PrUiBuilder* builder, PrLayoutNode node, PrCommandRegistry* registry,
    const PrAppKeymap* PR_NULLABLE keymap);

// An entry point: its key, the id of the command that it runs, what it says in place of the command's title, or the
// null view for the title, the icon before that, or none, and for a button or a toggle, whether it shows only its icon,
// a square that those words name. A command's title stands alone, as in a palette. An entry point's place may say the
// rest, so that a shorter name does, and its words may say what the command would do now.
typedef struct PrFormaRegistryEntry {
    PrUiKey key;
    PrStringView command;
    PrStringView label;
    PrIconKind icon;
    bool iconOnly;
} PrFormaRegistryEntry;

// Creates an item in `menu` that runs the command, and closes the menu as it does (prFormaMenuItem). A checkable
// command (PrCommandFlag_Checkable) is a choice that is on or off, marked while the command is checked
// (prFormaMenuCheck), and a command that harms what the user has (PrCommandFlag_Danger) shows in the danger color.
// Returns the item, or creates nothing and returns kPrLayoutNodeNone if the registry has no such command.
PrLayoutNode prFormaRegistryMenuItem(PrUiBuilder* builder, PrLayoutNode menu, PrFormaRegistryEntry entry);

// Creates a button that runs the command (prFormaButton), whose tooltip shows the command's title and chord. Returns
// the button, or creates nothing and returns kPrLayoutNodeNone if the registry has no such command.
PrLayoutNode prFormaRegistryButton(PrUiBuilder* builder, PrLayoutNode parent, PrFormaRegistryEntry entry,
    PrFormaButtonStyle style);

// Creates a toggle that runs a checkable command, pressed while the command is checked (prFormaToggle), whose tooltip
// shows the command's title and chord. Returns the toggle, or creates nothing and returns kPrLayoutNodeNone if the
// registry has no such command.
PrLayoutNode prFormaRegistryToggle(PrUiBuilder* builder, PrLayoutNode parent, PrFormaRegistryEntry entry,
    PrFormaToggleStyle style);

// A command palette of the registry's commands: its key, whether it is open, bound to the caller's state, its text,
// which the caller holds and passes in each round, the text shown faint while its text is empty, its name, and the text
// that its list shows while no command matches.
typedef struct PrFormaRegistryPalette {
    PrUiKey key;
    bool* open;
    PrStringView text;
    PrStringView placeholder;
    PrStringView name;
    PrStringView empty;
} PrFormaRegistryPalette;

// Creates a command palette over the window that shows `parent` (prFormaCommandDialog), whose list has the commands
// that match its text (prCommandMatches), in a group for each category, in the order of the category's first command,
// and in the registry's order within it. It leaves out hidden commands and commands that take a required parameter.
// Choosing an item runs its command. Returns the list, or none while the palette is closed, and writes what the user
// did to its text to `change`, if it is not null.
PrLayoutNode prFormaRegistryPalette(PrUiBuilder* builder, PrLayoutNode parent, PrFormaRegistryPalette palette,
    PrFormaTextChange* PR_NULLABLE change);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
