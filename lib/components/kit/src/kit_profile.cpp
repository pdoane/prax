// Studio Kit's profile chooser.

#include "pr/kit_profile.h"

#include "pr/hash.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_icon.h"
#include "pr/kit_input.h"
#include "pr/kit_panel.h"
#include "pr/kit_text.h"
#include "pr/string_ops.h"

#include "components/kit/src/kit.h"

namespace pr_impl {

namespace {

// The keys of the chooser's own parts. A profile's button is keyed by its name's hash with the top bit set, which no
// part's key equals.
enum : PrUiKey {
    ProfilePart_Card = 1,
    ProfilePart_Heading,
    ProfilePart_Problem,
    ProfilePart_List,
    ProfilePart_New,
    ProfilePart_NewRow,
    ProfilePart_NewField,
    ProfilePart_Create,
};
typedef PrUiKey ProfilePart;

// The bit that a profile's row sets in its key.
constexpr PrUiKey kProfileKeyBit = 1ull << 63;

// The width of the chooser's card, in px, which a narrower parent shrinks.
constexpr float kCardWidth = 380;

// The profile chosen in the round, which prKitProfileChosen reads.
struct ProfileChoice {
    PrStringView name;
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prKitProfileChooser(PrKit* kit, PrLayoutNode parent, PrKitProfileChooser chooser) {
    // A card of a fixed width, centered in the room that the chooser fills.
    PrLayoutNode node = prKitBox(kit, parent, {.key = chooser.key}, {
        .direction = PrKitDirection_Column,
        .justify = PrKitJustify_Center,
        .align = PrKitAlign_Center,
        .padding = prKitEdgesXY(kPrKitSpace8, kPrKitSpace8),
        .place = {.flex = PrKitFlex_Fill},
    });
    PrLayoutNode card = prKitPanel(kit, node, {.key = ProfilePart_Card}, {
        .box = {
            .direction = PrKitDirection_Column,
            .gap = kPrKitSpace10,
            .padding = prKitEdgesXY(kPrKitSpace12, kPrKitSpace12),
            .place = {.width = prKitPx(kCardWidth), .maxWidth = prKitPercent(100)},
        },
        .background = PrKitBackground_Panel,
        .rules = PrKitRuleFlag_All,
    });
    PrKitTextStyle quiet{.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted, .wrap = PrKitWrap_Wrap};
    PrLayoutNode heading = prKitBox(kit, card, {.key = ProfilePart_Heading}, {.gap = kPrKitSpace2});
    // With no profiles yet, the card makes the first.
    PrStringView title = chooser.nameCount == 0 ? "Create a profile" : "Choose a profile";
    prKitLabel(kit, heading, {.text = title}, {.role = PrKitTextRole_Heading});
    prKitLabel(kit, heading, {.text = "Each profile keeps its own settings and data."}, quiet);
    if (chooser.problem.size != 0) {
        PrKitTextStyle warning = quiet;
        warning.tone = PrKitTone_Danger;
        prKitLabel(kit, card, {.key = ProfilePart_Problem, .text = chooser.problem}, warning);
    }

    // The profiles, a row each.
    PrStringView chosen{};
    bool any = false;
    if (chooser.nameCount != 0) {
        PrLayoutNode list = prKitPanel(kit, card, {.key = ProfilePart_List}, {
            .box = {.direction = PrKitDirection_Column, .padding = prKitEdgesXY(kPrKitSpace2, kPrKitSpace2)},
            .background = PrKitBackground_App,
            .rules = PrKitRuleFlag_All,
        });
        for (uint32_t i = 0; i < chooser.nameCount; ++i) {
            PrStringView name = chooser.names[i];
            PrLayoutNode row = prKitSelectable(kit, list, {.key = prHashString(name, 0) | kProfileKeyBit}, {
                .direction = PrKitDirection_Row,
                .align = PrKitAlign_Center,
                .gap = kPrKitSpace4,
                .padding = prKitEdgesXY(kPrKitSpace5, kPrKitSpace4),
            });
            prKitIcon(kit, row, {.icon = PrIconKind_Folder}, {.size = 14, .tone = PrKitTone_Muted});
            PrLayoutNode label = prKitLabel(kit, row, {.text = name}, {.role = PrKitTextRole_Body});
            prKitPlace(kit, label, {.flex = PrKitFlex_Fill});
            prKitIcon(kit, row, {.icon = PrIconKind_ChevronRight}, {.size = 12, .tone = PrKitTone_Faint});
            if (prKitActivated(kit, row)) {
                chosen = name;
                any = true;
            }
        }
    }

    // A new profile: its name, and the button that creates it.
    PrLayoutNode create = prKitBox(kit, card, {.key = ProfilePart_New}, {.gap = kPrKitSpace3});
    prKitLabel(kit, create, {.text = "New profile"}, {.role = PrKitTextRole_Strong});
    PrLayoutNode row = prKitBox(kit, create, {.key = ProfilePart_NewRow}, {
        .direction = PrKitDirection_Row,
        .align = PrKitAlign_Center,
        .gap = kPrKitSpace4,
    });
    PrKitTextField fieldDesc{.key = ProfilePart_NewField, .text = chooser.newName, .placeholder = "Name"};
    PrLayoutNode field = prKitTextField(kit, row, fieldDesc, {});
    // A name typed in this round is the one that Enter or Create chooses, and the kit keeps it to the round's end,
    // while the caller may replace its own as it takes the change.
    PrStringView text{};
    bool changed = prKitTextChanged(kit, field, &text);
    if (changed)
        kitReportText(*kit, node, text);
    PrStringView newName = prStringTrim(changed ? text : chooser.newName);
    bool valid = newName.size != 0 && (chooser.nameValid == nullptr || chooser.nameValid(newName));
    PrKitButton button{.key = ProfilePart_Create, .text = "Create", .disabled = !valid};
    bool created = prKitActivated(kit, prKitButton(kit, row, button, {.variant = PrKitButtonVariant_Primary}));
    if (valid && (created || prUiKeyPressed(kit->ui, field, PrAppKey_Enter, 0)) && !any) {
        chosen = newName;
        any = true;
    }
    PrKitTextStyle hintStyle = quiet;
    if (newName.size != 0 && !valid)
        hintStyle.tone = PrKitTone_Danger;
    if (chooser.nameHint.size != 0)
        prKitLabel(kit, create, {.text = chooser.nameHint}, hintStyle);
    if (any)
        kitProvide<ProfileChoice>(*kit, node, KitContext_ProfileChoice).name = chosen;
    return node;
}

bool prKitProfileChosen(const PrKit* kit, PrLayoutNode chooser, PrStringView* name) {
    PrLayoutNode provider = kPrLayoutNodeNone;
    const ProfileChoice* choice = kitContext<ProfileChoice>(*kit, chooser, KitContext_ProfileChoice, &provider);
    if (choice == nullptr || provider != chooser)
        return false;
    *name = choice->name;
    return true;
}
