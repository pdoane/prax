// Studio Kit's profile chooser: what an application shows at its start to ask which of the user's profiles to open, or
// the name of a new one. What a profile is, and which names can name one, is the application's.

#pragma once

#include "pr/base.h"
#include "pr/kit.h"
#include "pr/layout_tree.h"
#include "pr/string_view.h"
#include "pr/ui.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Returns true if `name` can name a profile.
typedef bool (*PrKitProfileNameFn)(PrStringView name);

// The profiles to choose from, the text of the field that names a new one, which the caller keeps and updates from
// prKitTextChanged on the chooser, which names can name a profile, or any that is not empty if null, the hint that says
// so under the field, and why the profile chosen last did not open, if it did not.
typedef struct PrKitProfileChooser {
    PrUiKey key;
    const PrStringView* PR_NULLABLE names;
    uint32_t nameCount;
    PrStringView newName;
    PrKitProfileNameFn PR_NULLABLE nameValid;
    PrStringView nameHint;
    PrStringView problem;
} PrKitProfileChooser;

// Creates a profile chooser, which fills its parent with a card centered in it: a row for each profile, which a click
// or Enter chooses, and a field that names a new one, with a button that creates it. Without profiles, the card asks
// only for the first one's name. The button, and Enter in the field, create the profile only while the field holds a
// name that can name one (PrKitProfileChooser::nameValid), around which spaces are ignored. Below the field, the
// chooser shows the hint, as a warning while the field holds a name that cannot. A problem shows as a warning under the
// heading.
PrLayoutNode prKitProfileChooser(PrKit* kit, PrLayoutNode parent, PrKitProfileChooser chooser);

// Returns true if a profile was chosen in the chooser in the current round, and writes its name to `name`, without the
// spaces around it: one of the chooser's names, or the new name as the user left it in this round, valid until the end
// of the round, whatever the caller then does with its own copy. A new name may name a profile that exists, as under
// another case, which the application opens as it names profiles.
bool prKitProfileChosen(const PrKit* kit, PrLayoutNode chooser, PrStringView* name);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
