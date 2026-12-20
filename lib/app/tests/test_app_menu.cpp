#include "pr/app_event.h"
#include "pr/app_keymap.h"
#include "pr/app_menu.h"
#include "pr/command.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// What the commands of a menu's test did.
struct Menu {
    uint32_t saves = 0;
    bool wrap = true;
};

const PrCommandField kName = {.name = "name", .kind = PrCommandValueKind_String, .required = true};

PrCommandRegistry* registryOf(Menu& menu) {
    PrCommandRegistry* registry = prCommandRegistryCreate();
    PrCommandDesc save{
        .id = "file.save",
        .title = "Save",
        .run = [](void* PR_NULLABLE context, PrCommandCall*) { ++static_cast<Menu*>(context)->saves; },
        .context = &menu,
    };
    prCommandRegistryAdd(registry, &save);
    PrCommandDesc wrap{
        .id = "view.wrap",
        .title = "Wrap Lines",
        .flags = PrCommandFlag_Checkable,
        .run = [](void* PR_NULLABLE context, PrCommandCall*) {
            Menu* menu = static_cast<Menu*>(context);
            menu->wrap = !menu->wrap;
        },
        .state = [](void* PR_NULLABLE context) {
            return PrCommandStateFlags(static_cast<Menu*>(context)->wrap ? PrCommandStateFlag_Checked : 0);
        },
        .context = &menu,
    };
    prCommandRegistryAdd(registry, &wrap);
    PrCommandDesc rename{
        .id = "file.rename",
        .title = "Rename",
        .params = &kName,
        .paramCount = 1,
        .run = [](void* PR_NULLABLE, PrCommandCall*) {},
    };
    prCommandRegistryAdd(registry, &rename);
    return registry;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a menu item of a command shows its title, state and chord, and is tagged with the command") {
    Menu menu;
    PrCommandRegistry* registry = registryOf(menu);
    PrAppKeymap* keymap = prAppKeymapCreate();
    PrAppChord chord{};
    REQUIRE(prAppChordParse("Cmd S", &chord));
    REQUIRE(prAppKeymapBind(keymap, "Cmd S", "file.save", "", PrAppKeyBindingKind_Normal));

    PrAppMenuItem save = prAppMenuItemForCommand(registry, keymap, "file.save");
    CHECK(save.title == "Save");
    CHECK(save.tag == prCommandTag("file.save"));
    CHECK(save.flags == 0);
    CHECK(save.key == 'S');
    CHECK(save.modifiers == chord.modifiers);
    CHECK(prAppMenuItemForCommand(registry, nullptr, "view.wrap").flags == PrAppMenuItemFlag_Checked);
    CHECK(prAppMenuItemForCommand(registry, nullptr, "view.wrap").key == PrAppKey_Unknown);
    CHECK(prAppMenuItemForCommand(registry, keymap, "file.rename").flags == PrAppMenuItemFlag_Disabled);
    PrAppMenuItem missing = prAppMenuItemForCommand(registry, keymap, "file.gone");
    CHECK(missing.title == "file.gone");
    CHECK(missing.flags == PrAppMenuItemFlag_Disabled);

    PrAppEvent chosen{.kind = PrAppEventKind_MenuItem, .tag = save.tag};
    CHECK(prAppMenuRunCommand(registry, &chosen));
    chosen.tag = prCommandTag("view.wrap");
    CHECK(prAppMenuRunCommand(registry, &chosen));
    chosen.tag = 7;
    CHECK_FALSE(prAppMenuRunCommand(registry, &chosen));
    PrAppEvent other{.kind = PrAppEventKind_Timer, .tag = save.tag};
    CHECK_FALSE(prAppMenuRunCommand(registry, &other));
    CHECK(menu.saves == 1);
    CHECK_FALSE(menu.wrap);
    prAppKeymapDestroy(keymap);
    prCommandRegistryDestroy(registry);
}
