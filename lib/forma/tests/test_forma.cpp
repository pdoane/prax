// Forma: its tokens, the formas that nodes provide, and its widgets' input.

#include "pr/ascii.h"
#include "pr/count_of.h"
#include "pr/date_time.h"
#include "pr/forma.h"
#include "pr/forma_accordion.h"
#include "pr/forma_attachment.h"
#include "pr/forma_breadcrumb.h"
#include "pr/forma_bubble.h"
#include "pr/forma_button.h"
#include "pr/forma_button_group.h"
#include "pr/forma_calendar.h"
#include "pr/forma_carousel.h"
#include "pr/forma_chart.h"
#include "pr/forma_checkbox.h"
#include "pr/forma_code_field.h"
#include "pr/forma_collapsible.h"
#include "pr/forma_combobox.h"
#include "pr/forma_command.h"
#include "pr/forma_context_menu.h"
#include "pr/forma_date_picker.h"
#include "pr/forma_dialog.h"
#include "pr/forma_empty.h"
#include "pr/forma_field.h"
#include "pr/forma_hover_card.h"
#include "pr/forma_icon.h"
#include "pr/forma_input_group.h"
#include "pr/forma_item.h"
#include "pr/forma_list.h"
#include "pr/forma_marker.h"
#include "pr/forma_menu.h"
#include "pr/forma_menubar.h"
#include "pr/forma_message.h"
#include "pr/forma_message_scroller.h"
#include "pr/forma_navigation_menu.h"
#include "pr/forma_number_field.h"
#include "pr/forma_pagination.h"
#include "pr/forma_popover.h"
#include "pr/forma_progress.h"
#include "pr/forma_questionnaire.h"
#include "pr/forma_radio_group.h"
#include "pr/forma_registry.h"
#include "pr/forma_reorder.h"
#include "pr/forma_resizable.h"
#include "pr/forma_scroll_area.h"
#include "pr/forma_segmented.h"
#include "pr/forma_select.h"
#include "pr/forma_separator.h"
#include "pr/forma_sheet.h"
#include "pr/forma_sidebar.h"
#include "pr/forma_slider.h"
#include "pr/forma_switch.h"
#include "pr/forma_table.h"
#include "pr/forma_tabs.h"
#include "pr/forma_text.h"
#include "pr/forma_text_field.h"
#include "pr/forma_title_bar.h"
#include "pr/forma_toast.h"
#include "pr/forma_toggle_group.h"
#include "pr/forma_tooltip.h"
#include "pr/forma_trace.h"
#include "pr/forma_tree.h"
#include "pr/layout_query.h"
#include "pr/layout_scroller.h"
#include "pr/semantic.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/time_zone.h"
#include "pr/time_zones.h"
#include "pr/ui_element.h"

#include "tools/harness/arimo_font.h"
#include "tools/harness/ui_fixture.h"

#include "tools/harness/test.h"

extern "C" int prTestFormaCApi(void);

using namespace harness;

namespace pr_impl {

namespace {

// Returns the luminance-free lightness of an sRGB color, as the mean of its channels, enough to order grays.
float lightness(PrColor color) {
    return (color.r + color.g + color.b) / 3;
}

// A context whose page provides Forma's default theme, in a light scheme, to what each test builds under it. Its
// resources keep the paths of the icons, and set text in the tree's default font.
struct FormaFixture : UiFixture {
    UiResources resources{nullptr};
    UiBuilder builder{{.ui = ui, .resources = &resources}};
    PrForma* forma;
    PrLayoutNode page = kPrLayoutNodeNone;
    Function<void(PrUiBuilder*, PrLayoutNode)> content;

    FormaFixture() : FormaFixture(PrLayoutTreeDesc{.targetPixelRatio = 1}) {}

    // A context for a tree of `desc`, as one with a font and a shaper that lays out text.
    explicit FormaFixture(const PrLayoutTreeDesc& desc) : UiFixture(desc) {
        PrFormaTheme theme = prFormaThemeDefault();
        theme.scheme = PrFormaScheme_Light;
        forma = prFormaCreate(theme);
        build = [this] {
            page = builder.div(root).w(800).h(600).flexCol().itemsStart().gap(10).node();
            prFormaProvide(builder.handle(), page, forma);
            if (content)
                content(builder.handle(), page);
        };
    }
    ~FormaFixture() { prFormaDestroy(forma); }

    PrRect bounds(PrLayoutNode node) {
        return prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport));
    }

    // Clicks the middle of `node` as the last frame laid it out, and runs a frame.
    void click(PrLayoutNode node) {
        PrRect r = bounds(node);
        press((r.left + r.right) / 2, (r.top + r.bottom) / 2);
        frame();
    }

    // Calls `create` with the index of each of the `count` rows of `list` that the round creates: all of them, or the
    // window of a list that virtualizes and the row that it holds.
    void eachRow(PrUiBuilder* b, PrLayoutNode list, bool virtualized, uint32_t count, const Function<void(uint32_t)>& create) {
        if (!virtualized) {
            for (uint32_t i = 0; i < count; ++i)
                create(i);
            return;
        }
        PrUiVirtualListWindow window = prUiVirtualListWindow(ui, prFormaVirtualList(b, list), count);
        if (window.held < window.first)
            create(window.held);
        for (uint32_t i = window.first; i < window.end; ++i)
            create(i);
        if (window.held != kPrUiVirtualListNone && window.held >= window.end)
            create(window.held);
    }
};

// Returns what the committed round declares of the node whose id is `id` (prUiSemanticId), or a desc of no role if it
// declares nothing. The strings are valid while `tree` is.
PrSemanticNodeDesc declared(PrSemanticTree* tree, PrSemanticNode at, uint64_t id) {
    for (uint32_t i = 0; i < prSemanticTreeItemCount(tree, at); ++i) {
        PrSemanticItem item = prSemanticTreeItem(tree, at, i);
        if (item.node == kPrSemanticNodeNone)
            continue;
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(tree, item.node);
        if (desc.key == id)
            return desc;
        desc = declared(tree, item.node, id);
        if (desc.key == id)
            return desc;
    }
    return PrSemanticNodeDesc{};
}

// The semantics of the committed round, which a test reads a node's declaration from (declared).
struct Declared {
    PrUi* ui;
    PrSemanticTree* tree;

    explicit Declared(UiFixture& f) : ui(f.ui), tree(prSemanticTreeCreate(nullptr)) {
        prUiSemanticAppend(f.ui, kPrUiViewportMain, tree, kPrSemanticRoot);
    }
    ~Declared() { prSemanticTreeDestroy(tree); }
    PrSemanticNodeDesc operator()(PrLayoutNode node) const {
        return declared(tree, kPrSemanticRoot, prUiSemanticId(ui, node));
    }
};

// The commands of a test of a registry's entry points, bound to chords: what ran, and what their state functions read.
struct Commands {
    PrCommandRegistry* registry = prCommandRegistryCreate();
    PrAppKeymap* keymap = prAppKeymapCreate();
    Array<String> runs;
    bool wrap = false;
    bool pastes = false;

    Commands() {
        auto run = [](void* PR_NULLABLE context, PrCommandCall* call) {
            Commands* commands = static_cast<Commands*>(context);
            commands->runs.push(prCommandCallId(call));
            if (prCommandCallId(call) == "view.wrap")
                commands->wrap = !commands->wrap;
        };
        static const PrCommandField kName = {.name = "name", .kind = PrCommandValueKind_String, .required = true};
        PrCommandDesc descs[] = {
            {.id = "edit.copy", .title = "Copy", .category = "Edit", .run = run, .context = this},
            {
                .id = "view.wrap",
                .title = "Word Wrap",
                .category = "View",
                .flags = PrCommandFlag_Checkable,
                .run = run,
                .state = [](void* PR_NULLABLE context) {
                    return PrCommandStateFlags(static_cast<Commands*>(context)->wrap ? PrCommandStateFlag_Checked : 0);
                },
                .context = this,
            },
            {
                .id = "edit.paste",
                .title = "Paste",
                .category = "Edit",
                .run = run,
                .state = [](void* PR_NULLABLE context) {
                    bool pastes = static_cast<Commands*>(context)->pastes;
                    return PrCommandStateFlags(pastes ? 0 : PrCommandStateFlag_Disabled);
                },
                .context = this,
            },
            {
                .id = "file.delete",
                .title = "Delete",
                .category = "File",
                .flags = PrCommandFlag_Danger,
                .run = run,
                .context = this,
            },
            {.id = "app.debug", .title = "Debug", .flags = PrCommandFlag_Hidden, .run = run, .context = this},
            {
                .id = "file.rename",
                .title = "Rename",
                .category = "File",
                .params = &kName,
                .paramCount = 1,
                .run = run,
                .context = this,
            },
        };
        for (const PrCommandDesc& desc : descs)
            prCommandRegistryAdd(registry, &desc);
        prAppKeymapBind(keymap, "Cmd C", "edit.copy", "", PrAppKeyBindingKind_Normal);
        prAppKeymapBind(keymap, "Alt Z", "view.wrap", "", PrAppKeyBindingKind_Normal);
    }
    ~Commands() {
        prAppKeymapDestroy(keymap);
        prCommandRegistryDestroy(registry);
    }

    // Returns the text that an entry point shows for the chord that `chord` spells.
    static String shortcut(PrStringView chord) {
        PrAppChord parsed{};
        REQUIRE(prAppChordParse(chord, &parsed));
        PrRawString text = prAppChordText(parsed);
        String shown = prRawStringView(&text);
        prRawStringReset(&text);
        return shown;
    }
};

// The radii of a button's corners from the top left clockwise, and the width of its left border.
struct Corners {
    float radii[4];
    float left;
};

Corners cornersOf(FormaFixture& f, PrLayoutNode node) {
    PrLayoutStyle style = prLayoutStyleRecord(f.tree, prLayoutNodeStyle(f.tree, node));
    PrLayoutDecorationStyle d = prLayoutDecorationStyleRecord(f.tree, style.groups[PrLayoutGroup_Decoration]);
    PrLayoutBoxStyle box = prLayoutBoxStyleRecord(f.tree, style.groups[PrLayoutGroup_Box]);
    Corners c{.left = prLayoutUnitToPx(box.border[PrRectSide_Left])};
    for (uint32_t i = 0; i < 4; ++i)
        c.radii[i] = prLayoutUnitToPx(prLayoutWordPxValue(d.radii[2 * i].bits));
    return c;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public headers compile as C") {
    CHECK(prTestFormaCApi() == 0);
}

TEST_CASE("a forma resolves its theme into tokens for each scheme, at its density") {
    PrFormaTheme theme = prFormaThemeDefault();
    PrForma* forma = prFormaCreate(theme);
    const PrFormaTokens* light = prFormaTokens(forma, false);
    const PrFormaTokens* dark = prFormaTokens(forma, true);
    CHECK(!light->dark);
    CHECK(dark->dark);
    CHECK(lightness(light->colors.text) < lightness(light->colors.canvas));
    CHECK(lightness(dark->colors.text) > lightness(dark->colors.canvas));
    CHECK(lightness(dark->colors.surface) > lightness(dark->colors.canvas));
    CHECK(light->colors.accent.b > light->colors.accent.g);

    // The palette that a view beside the widgets takes is the tokens' colors.
    PrUiPalette palette = prFormaPalette(forma, true);
    CHECK(palette.canvas == dark->colors.canvas);
    CHECK(palette.accent == dark->colors.accent);

    // Each density is denser than the next, and setting the theme resolves its tokens again.
    float regular = light->sizes.control;
    theme.density = PrFormaDensity_Compact;
    prFormaSetTheme(forma, theme);
    float compact = prFormaTokens(forma, false)->sizes.control;
    theme.density = PrFormaDensity_Spacious;
    prFormaSetTheme(forma, theme);
    float spacious = prFormaTokens(forma, false)->sizes.control;
    CHECK(compact < regular);
    CHECK(regular < spacious);
    CHECK(prFormaTheme(forma).density == PrFormaDensity_Spacious);
    prFormaDestroy(forma);
}

TEST_CASE("widgets look as the forma that the nearest node above them provides") {
    FormaFixture f;
    PrFormaTheme theme = prFormaThemeDefault();
    theme.density = PrFormaDensity_Compact;
    theme.scheme = PrFormaScheme_Dark;
    PrForma* compact = prFormaCreate(theme);
    PrLayoutNode outer = kPrLayoutNodeNone;
    PrLayoutNode inner = kPrLayoutNodeNone;
    bool outerDark = true;
    bool innerDark = false;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        outer = prFormaButton(b, page, {.label = "Outer"}, {});
        PrLayoutNode region = prUiBuilderDiv(b, page, 0);
        prFormaProvide(b, region, compact);
        inner = prFormaButton(b, region, {.label = "Inner"}, {});
        outerDark = prFormaTokensAt(b, page)->dark;
        innerDark = prFormaTokensAt(b, region)->dark;
    };
    f.frame();
    CHECK(f.bounds(outer).bottom - f.bounds(outer).top == doctest::Approx(36));
    CHECK(f.bounds(inner).bottom - f.bounds(inner).top == doctest::Approx(28));
    CHECK(!outerDark);
    CHECK(innerDark);
    prFormaDestroy(compact);
}

TEST_CASE("a separator says which way it runs") {
    FormaFixture f;
    PrLayoutNode across = kPrLayoutNodeNone;
    PrLayoutNode down = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        across = prFormaSeparator(b, page, PrFormaOrientation_Horizontal);
        PrLayoutNode row = UiBuilder(b).div(page).flex().h(20).node();
        down = prFormaSeparator(b, row, PrFormaOrientation_Vertical);
    };
    f.frame();
    Declared declared(f);
    CHECK(declared(across).role == PrSemanticRole_Separator);
    CHECK((declared(across).states & PrSemanticStateFlag_Vertical) == 0);
    CHECK((declared(down).states & PrSemanticStateFlag_Vertical) != 0);
}

TEST_CASE("a button reports its activation, and a disabled one does not") {
    FormaFixture f;
    PrLayoutNode save = kPrLayoutNodeNone;
    PrLayoutNode locked = kPrLayoutNodeNone;
    uint32_t saved = 0;
    uint32_t unlocked = 0;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        save = prFormaButton(b, page, {.label = "Save"}, {.variant = PrFormaButtonVariant_Primary});
        locked = prFormaButton(b, page, {.label = "Locked", .disabled = true}, {});
        saved += prFormaActivated(b, save) ? 1 : 0;
        unlocked += prFormaActivated(b, locked) ? 1 : 0;
    };
    f.frame();
    f.click(save);
    f.click(locked);
    CHECK(saved == 1);
    CHECK(unlocked == 0);
}

TEST_CASE("an icon with a label is an image that it names, and an icon-only button is named by its label") {
    FormaFixture f;
    PrLayoutNode named = kPrLayoutNodeNone;
    PrLayoutNode plain = kPrLayoutNodeNone;
    PrLayoutNode square = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        named = prFormaIcon(b, page, {.icon = PrIconKind_Alert, .label = "Warning"});
        plain = prFormaIcon(b, page, {.icon = PrIconKind_Star, .size = 24});
        square = prFormaButton(b, page, {.label = "Settings", .icon = PrIconKind_Settings, .iconOnly = true}, {});
    };
    f.frame();
    CHECK(f.bounds(plain).right - f.bounds(plain).left == 24);
    PrRect r = f.bounds(square);
    CHECK(r.right - r.left == r.bottom - r.top);
    Declared declared(f);
    CHECK(declared(named).role == PrSemanticRole_Image);
    CHECK(declared(named).name == "Warning");
    CHECK(declared(plain).key == 0);
    CHECK(declared(square).role == PrSemanticRole_Button);
    CHECK(declared(square).name == "Settings");
}

TEST_CASE("a checkbox and a switch flip their flags when clicked, and report each flip as one edit gesture") {
    FormaFixture f;
    bool checked = false;
    bool on = true;
    PrLayoutNode checkbox = kPrLayoutNodeNone;
    PrLayoutNode toggle = kPrLayoutNodeNone;
    uint32_t phases[3] = {};
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        prUiSetEditSink(f.ui, page, [](void* context, PrLayoutNode, PrUiEditPhase phase) {
            ++static_cast<uint32_t*>(context)[phase];
        }, phases);
        checkbox = prFormaCheckbox(b, page, {.value = &checked, .label = "Remember me"});
        toggle = prFormaSwitch(b, page, {.value = &on, .label = "Notifications"});
    };
    f.frame();
    f.click(checkbox);
    CHECK(checked);
    f.click(toggle);
    CHECK(!on);
    f.click(checkbox);
    CHECK(!checked);
    CHECK(phases[PrUiEditPhase_Begin] == 3);
    CHECK(phases[PrUiEditPhase_Change] == 3);
    CHECK(phases[PrUiEditPhase_Commit] == 3);
}

TEST_CASE("a button group rounds only the corners at its ends, and its buttons share the borders between them") {
    FormaFixture f;
    PrLayoutNode group = kPrLayoutNodeNone;
    PrLayoutNode buttons[3] = {};
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        group = prFormaButtonGroup(b, page, {.name = "Text alignment"});
        static const PrStringView kLabels[] = {"Left", "Center", "Right"};
        for (uint32_t i = 0; i < 3; ++i)
            buttons[i] = prFormaButton(b, group, {.key = i + 1, .label = kLabels[i]}, {});
    };
    f.frame();
    Corners first = cornersOf(f, buttons[0]);
    Corners middle = cornersOf(f, buttons[1]);
    Corners last = cornersOf(f, buttons[2]);
    CHECK(first.radii[0] > 0);
    CHECK(first.radii[1] == 0);
    CHECK(first.radii[2] == 0);
    CHECK(first.radii[3] > 0);
    for (float radius : middle.radii)
        CHECK(radius == 0);
    CHECK(last.radii[0] == 0);
    CHECK(last.radii[1] > 0);
    CHECK(last.radii[2] > 0);
    CHECK(last.radii[3] == 0);
    CHECK(first.left == 1);
    CHECK(middle.left == 0);
    CHECK(last.left == 0);
    // The buttons touch, and the group names them.
    CHECK(f.bounds(buttons[0]).right == f.bounds(buttons[1]).left);
    Declared declared(f);
    CHECK(declared(group).role == PrSemanticRole_Group);
    CHECK(declared(group).name == "Text alignment");
}

TEST_CASE("a button group in a kept memo stays joined as its buttons' colors move with the pointer") {
    FormaFixture f;
    PrLayoutNode buttons[3] = {};
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        struct Group {
            PrLayoutNode* buttons;
            bool operator==(const Group&) const = default;

            void build(UiBuilder& ui, UiElement root) const {
                PrLayoutNode group = prFormaButtonGroup(ui.handle(), root, {.name = "Text alignment"});
                static const PrStringView kLabels[] = {"Left", "Center", "Right"};
                for (uint32_t i = 0; i < 3; ++i)
                    buttons[i] = prFormaButton(ui.handle(), group, {.key = i + 1, .label = kLabels[i]}, {});
            }
        };
        UiBuilder(b).memo(page, Group{.buttons = buttons});
    };
    f.frame();
    f.frame();
    PrRect r = f.bounds(buttons[1]);
    f.move((r.left + r.right) / 2, (r.top + r.bottom) / 2);
    f.frame();
    f.move(700, 500);
    for (uint32_t i = 0; i < 4; ++i)
        f.frame(40);
    Corners middle = cornersOf(f, buttons[1]);
    for (float radius : middle.radii)
        CHECK(radius == 0);
    CHECK(middle.left == 0);
    Corners last = cornersOf(f, buttons[2]);
    CHECK(last.radii[0] == 0);
    CHECK(last.radii[3] == 0);
}

TEST_CASE("an input group frames its text, which takes its field's label, and a press on an addon focuses the text") {
    FormaFixture f;
    PrLayoutNode group = kPrLayoutNodeNone;
    PrLayoutNode scheme = kPrLayoutNodeNone;
    PrLayoutNode text = kPrLayoutNodeNone;
    PrLayoutNode domain = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        PrLayoutNode field = prFormaField(b, page, {.label = "Website"});
        group = prFormaInputGroup(b, field, {});
        scheme = prFormaInputAddon(b, group, {.side = PrFormaSide_Start});
        prUiBuilderText(b, scheme, "https://");
        text = prFormaTextField(b, group, {.key = 1, .text = "example"}, nullptr);
        domain = prFormaInputAddon(b, group, {.key = 2, .side = PrFormaSide_End});
        prUiBuilderText(b, domain, ".com");
    };
    f.frame();
    // The text lies between its addons, in one line of the group's height, and draws no frame of its own.
    PrRect g = f.bounds(group);
    PrRect t = f.bounds(text);
    CHECK(f.bounds(scheme).right == t.left);
    CHECK(t.right == f.bounds(domain).left);
    CHECK(t.top == g.top + 1);
    CHECK(t.bottom == g.bottom - 1);
    PrLayoutStyle record = prLayoutStyleRecord(f.tree, prLayoutNodeStyle(f.tree, text));
    PrLayoutBoxStyle box = prLayoutBoxStyleRecord(f.tree, record.groups[PrLayoutGroup_Box]);
    CHECK(box.border[PrRectSide_Left] == prLayoutUnitFromPx(0));
    {
        Declared declared(f);
        CHECK(declared(text).name == "Website");
    }
    CHECK_FALSE(prUiIsFocused(f.ui, text));
    f.click(scheme);
    f.frame();
    CHECK(prUiIsFocused(f.ui, text));
}

TEST_CASE("an empty state centers its icon, title and description, and below them what the caller creates") {
    FormaFixture f;
    PrLayoutNode empty = kPrLayoutNodeNone;
    PrLayoutNode action = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        empty = prFormaEmpty(b, page, {
            .icon = PrIconKind_Folder,
            .title = "No projects",
            .description = "None yet.",
            .outlined = true,
        });
        action = prFormaButton(b, empty, {.label = "Create"}, {});
    };
    f.frame();
    PrRect content = f.bounds(empty);
    PrRect button = f.bounds(action);
    CHECK((button.left + button.right) / 2 == doctest::Approx(double(content.left + content.right) / 2));
    // The action comes after the title and the description, in reading order as on the screen.
    Declared declared(f);
    PrSemanticNodeDesc pressed = declared(action);
    CHECK(pressed.role == PrSemanticRole_Button);
    CHECK(pressed.name == "Create");
}

TEST_CASE("items in a group are its list's, a link among them is in an item of it, and actions end the row") {
    FormaFixture f;
    PrLayoutNode group = kPrLayoutNodeNone;
    PrLayoutNode plain = kPrLayoutNodeNone;
    PrLayoutNode link = kPrLayoutNodeNone;
    PrLayoutNode text = kPrLayoutNodeNone;
    PrLayoutNode actions = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        group = prFormaItemGroup(b, page, {.name = "People"});
        plain = prFormaItem(b, group, {.key = 1, .variant = PrFormaItemVariant_Outlined});
        text = prFormaItemText(b, plain, {.title = "Ada Lovelace", .description = "ada@example.com"});
        actions = prFormaItemActions(b, plain, 1);
        prFormaButton(b, actions, {.label = "Invite"}, {});
        link = prFormaItem(b, group, {.key = 2, .link = true});
        prFormaItemText(b, link, {.title = "Grace Hopper"});
    };
    f.frame();
    Declared declared(f);
    CHECK(declared(group).role == PrSemanticRole_List);
    CHECK(declared(group).name == "People");
    CHECK(declared(plain).role == PrSemanticRole_ListItem);
    CHECK(declared(link).role == PrSemanticRole_Link);
    PrLayoutNode entry = prLayoutNodeParent(f.tree, link);
    CHECK(entry != group);
    CHECK(declared(entry).role == PrSemanticRole_ListItem);
    // The text takes the room that the actions leave, which end the row.
    CHECK(f.bounds(text).right <= f.bounds(actions).left);
    CHECK(f.bounds(actions).right < f.bounds(plain).right);
    // A link takes focus.
    CHECK((prUiFlags(f.ui, link) & PrUiFlag_Focusable) != 0);
}

TEST_CASE("a number field steps by its keys and buttons, and reads what is typed in its range as Enter is pressed") {
    FormaFixture f;
    double value = 1;
    PrLayoutNode input = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        input = prFormaNumberField(b, page, {.value = &value, .min = 0, .max = 10, .name = "Quantity"});
    };
    f.frame();
    f.key(PrAppKey_Tab);
    f.frame();
    REQUIRE(prUiFocus(f.ui) == input);
    {
        Declared declared(f);
        PrSemanticNodeDesc spin = declared(input);
        CHECK(spin.role == PrSemanticRole_SpinButton);
        CHECK(spin.name == "Quantity");
        CHECK(spin.value == "1");
        CHECK(spin.range.now == 1);
        CHECK(spin.range.max == 10);
    }

    // Up and Down step, Page Up and Page Down by ten steps within the range, and Home and End go to its ends.
    f.key(PrAppKey_Up);
    f.frame();
    CHECK(value == 2);
    f.key(PrAppKey_PageUp);
    f.frame();
    CHECK(value == 10);
    f.key(PrAppKey_Home);
    f.frame();
    CHECK(value == 0);

    // What is typed is read as Enter is pressed, within the range, and text that is no number goes back to the number.
    f.key(PrAppKey_Backspace);
    f.text("25");
    f.frame();
    CHECK(value == 0);
    f.key(PrAppKey_Enter);
    f.frame();
    f.frame();
    CHECK(value == 10);
    f.key(PrAppKey_Backspace);
    f.key(PrAppKey_Backspace);
    f.text("ab");
    f.frame();
    f.key(PrAppKey_Enter);
    f.frame();
    f.frame();
    CHECK(value == 10);
    CHECK(Declared(f)(input).value == "10");

    // A press on the button at the end steps up at once, and again as it repeats, and leaves focus in the text. At the
    // end of the range, the button is disabled.
    value = 4;
    f.frame();
    PrLayoutNode increase = prLayoutNodeFirstChild(f.tree, prLayoutNodeNextSibling(f.tree, input));
    PrRect r = f.bounds(increase);
    float x = (r.left + r.right) / 2;
    float y = (r.top + r.bottom) / 2;
    f.down(x, y);
    f.frame();
    CHECK(value == 5);
    f.frame(500);
    CHECK(value == 7);
    f.up(x, y);
    f.frame();
    CHECK(value == 7);
    CHECK(prUiFocus(f.ui) == input);
    value = 10;
    f.frame();
    CHECK((Declared(f)(increase).states & PrSemanticStateFlag_Disabled) != 0);
}

TEST_CASE("a tree's item keeps its badge, and cuts its detail before its label, as its room runs out") {
    ArimoFont font;
    FormaFixture f(font.treeDesc());
    float width = 400;
    PrLayoutNode item = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        UiBuilder ui(b);
        PrLayoutNode tree = prFormaTree(b, ui.div(page).w(width), {.name = "Changes"});
        item = prFormaTreeItem(b, tree, {.key = 1, .label = "main.cpp", .detail = "apps/grove/tests", .badge = "M"});
    };
    // The width of a part of the item's row: its chevron, its label, its detail and its badge.
    auto widthOf = [&](uint32_t part) {
        PrLayoutNode at = prLayoutNodeFirstChild(f.tree, prLayoutNodeFirstChild(f.tree, item));
        for (uint32_t i = 0; i < part; ++i)
            at = prLayoutNodeNextSibling(f.tree, at);
        PrRect r = f.bounds(at);
        return r.right - r.left;
    };
    f.frame();
    float label = widthOf(1);
    float detail = widthOf(2);
    float badge = widthOf(3);
    CHECK(label > 30);
    CHECK(badge > 5);
    CHECK(Declared(f)(item).description == "apps/grove/tests M");

    // Half of the detail's own room is left, and the label keeps nearly all of its own.
    width = 60 + label + badge + 40;
    f.frame();
    CHECK(widthOf(1) > label - 1);
    CHECK(widthOf(2) < detail);
    CHECK(widthOf(2) > 0);
    CHECK(widthOf(3) == doctest::Approx(badge));

    // The detail is all gone before the label is cut.
    width = 40 + badge + label / 2;
    f.frame();
    CHECK(widthOf(1) < label);
    CHECK(widthOf(2) < 1);
    CHECK(widthOf(3) == doctest::Approx(badge));
}

TEST_CASE("a tree's item has actions, which a press on one takes without choosing the item") {
    FormaFixture f;
    bool open = true;
    PrLayoutNode item = kPrLayoutNodeNone;
    constexpr PrFormaTreeAction actions[] = {{PrIconKind_Undo, "Discard src"}, {PrIconKind_Plus, "Stage src"}};
    Array<uint32_t> acted;
    uint32_t chosen = 0;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        UiBuilder ui(b);
        PrLayoutNode tree = prFormaTree(b, ui.div(page).w(300), {.name = "Changes"});
        item = prFormaTreeItem(b, tree, {
            .key = 1,
            .label = "src",
            .badge = "M",
            .open = &open,
            .actions = actions,
            .actionCount = 2,
        });
        uint32_t action = prFormaTreeItemActed(b, item);
        if (action != kPrFormaTreeActionNone)
            acted.push(action);
        chosen += prFormaActivated(b, item) ? 1u : 0u;
    };
    f.frame();
    f.frame();
    // The parts of the row are its chevron, its label, its actions and its badge.
    PrLayoutNode at = prLayoutNodeFirstChild(f.tree, prLayoutNodeFirstChild(f.tree, item));
    PrLayoutNode label = prLayoutNodeNextSibling(f.tree, at);
    PrLayoutNode action = prLayoutNodeNextSibling(f.tree, label);
    PrLayoutNode second = prLayoutNodeNextSibling(f.tree, action);
    CHECK(Declared(f)(action).name == "Discard src");
    CHECK(Declared(f)(second).name == "Stage src");
    auto press = [&](PrLayoutNode node) {
        PrRect r = f.bounds(node);
        f.press((r.left + r.right) / 2, (r.top + r.bottom) / 2);
        f.frame();
        f.frame();
    };
    press(second);
    REQUIRE(acted.count() == 1);
    CHECK(acted[0] == 1);
    press(action);
    REQUIRE(acted.count() == 2);
    CHECK(acted[1] == 0);
    CHECK(chosen == 0);
    CHECK(open);
    press(label);
    CHECK(acted.count() == 2);
    CHECK(chosen == 1);
}

TEST_CASE("a tree's arrows move between its items, open and close them, and step into and out of them") {
    FormaFixture f;
    bool open = true;
    uint32_t chosen = 0;
    PrLayoutNode tree = kPrLayoutNodeNone;
    PrLayoutNode folder = kPrLayoutNodeNone;
    PrLayoutNode files[2] = {};
    PrLayoutNode readme = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        tree = prFormaTree(b, page, {.name = "Project"});
        folder = prFormaTreeItem(b, tree, {.key = 1, .label = "src", .open = &open, .heading = true});
        files[0] = files[1] = kPrLayoutNodeNone;
        if (open) {
            files[0] = prFormaTreeItem(b, folder, {.key = 1, .label = "main.cpp", .selected = true});
            files[1] = prFormaTreeItem(b, folder,
                {.key = 2, .label = "app.h", .mark = PrIconKind_Lock, .badge = "M", .current = true});
        }
        readme = prFormaTreeItem(b, tree, {.key = 2, .label = "README.md"});
        if (prFormaActivated(b, readme))
            chosen = 2;
    };
    f.frame();
    {
        Declared declared(f);
        CHECK(declared(tree).role == PrSemanticRole_Tree);
        CHECK(declared(folder).role == PrSemanticRole_TreeItem);
        CHECK(declared(folder).level == 1);
        CHECK((declared(folder).states & PrSemanticStateFlag_Expanded) != 0);
        CHECK(declared(files[0]).level == 2);
        CHECK((declared(files[0]).states & PrSemanticStateFlag_Selected) != 0);
        CHECK(declared(files[0]).current == PrSemanticCurrent_None);
        CHECK(declared(files[1]).current == PrSemanticCurrent_True);
    }

    // Tab enters at the selected item, Up and Down move between the items that show, and the arrow toward the start
    // moves to the parent and closes it, and toward the end opens it, and moves nowhere once it is open.
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == files[0]);
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(prUiFocus(f.ui) == files[1]);
    f.key(PrAppKey_Left);
    f.frame();
    CHECK(prUiFocus(f.ui) == folder);
    f.key(PrAppKey_Left);
    f.frame();
    CHECK_FALSE(open);
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(prUiFocus(f.ui) == readme);
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(chosen == 2);
    f.key(PrAppKey_Up);
    f.frame();
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(open);
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(prUiFocus(f.ui) == folder);

    // A press on the chevron closes the item, and activates nothing.
    PrLayoutNode row = prLayoutNodeFirstChild(f.tree, folder);
    f.click(prLayoutNodeFirstChild(f.tree, row));
    f.frame();
    CHECK_FALSE(open);
    CHECK(prUiFocus(f.ui) == folder);
}

TEST_CASE("an attachment opens by a press of all of it but its actions, which keep their own presses") {
    FormaFixture f;
    PrLayoutNode report = kPrLayoutNodeNone;
    PrLayoutNode upload = kPrLayoutNodeNone;
    PrLayoutNode remove = kPrLayoutNodeNone;
    PrLayoutNode group = kPrLayoutNodeNone;
    PrLayoutNode listed = kPrLayoutNodeNone;
    uint32_t opened = 0;
    uint32_t removed = 0;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        PrLayoutNode column = UiBuilder(b).div(page, 1).w(400).node();
        report = prFormaAttachment(b, column, {
            .key = 1,
            .title = "report.pdf",
            .description = "PDF, 2.4 MB",
            .open = "Preview report.pdf",
        });
        if (prFormaAttachmentOpened(b, report))
            ++opened;
        PrFormaButtonStyle ghost{.variant = PrFormaButtonVariant_Ghost, .size = PrFormaSize_Small};
        remove = prFormaButton(b, prFormaAttachmentActions(b, report),
            {.label = "Remove report.pdf", .icon = PrIconKind_Close, .iconOnly = true}, ghost);
        if (prFormaActivated(b, remove))
            ++removed;
        upload = prFormaAttachment(b, column,
            {.key = 2, .title = "notes.txt", .description = "Uploading", .state = PrFormaAttachmentState_Uploading});
        CHECK_FALSE(prFormaAttachmentOpened(b, upload));
        group = prFormaAttachmentGroup(b, UiBuilder(b).div(page, 2).w(200).node(), {.name = "Attached files"});
        for (uint32_t key = 1; key <= 3; ++key)
            listed = prFormaAttachment(b, group, {.key = key, .title = "image.png", .vertical = true});
    };
    f.frame();
    {
        Declared declared(f);
        CHECK(declared(report).role == PrSemanticRole_Group);
        CHECK(declared(report).name == "report.pdf");
        CHECK((declared(upload).states & PrSemanticStateFlag_Busy) != 0);
        CHECK(declared(group).role == PrSemanticRole_List);
        CHECK(declared(listed).role == PrSemanticRole_ListItem);
    }

    // A press of its text opens it, and a press of its action is the action's alone.
    PrLayoutNode text = prLayoutNodeNextSibling(f.tree, prLayoutNodeNextSibling(f.tree, prLayoutNodeFirstChild(f.tree, report)));
    f.click(text);
    CHECK(opened == 1);
    f.click(remove);
    CHECK(removed == 1);
    CHECK(opened == 1);

    // Before its action, Tab reaches what opens it, and after it, the group, which scrolls.
    CHECK(prUiFocus(f.ui) == remove);
    f.key(PrAppKey_Tab, PrAppModifierFlag_Shift);
    f.frame();
    PrLayoutNode trigger = prLayoutNodeFirstChild(f.tree, report);
    CHECK(prUiFocus(f.ui) == trigger);
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(opened == 2);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == remove);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == group);
}

TEST_CASE("a questionnaire steps past a question only once it is answered or skipped, and submits from its last") {
    FormaFixture f;
    uint32_t item = 0;
    uint64_t chosen[3] = {};
    bool skipped = false;
    char written[32] = {};
    uint32_t submitted = 0;
    PrLayoutNode questionnaire = kPrLayoutNodeNone;
    PrLayoutNode question = kPrLayoutNodeNone;
    PrLayoutNode choices[3] = {};
    PrLayoutNode input = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        questionnaire = prFormaQuestionnaire(b, UiBuilder(b).div(page, 1).w(400).node(), {
            .name = "Survey",
            .item = &item,
            .count = 3,
            .shortcuts = PrFormaQuestionnaireShortcuts_Letters,
        });
        choices[0] = choices[1] = choices[2] = input = kPrLayoutNodeNone;
        if (item == 0) {
            question = prFormaQuestion(b, questionnaire,
                {.key = 1, .title = "Which language?", .chosen = &chosen[0], .required = true});
            choices[0] = prFormaQuestionChoice(b, question, {.label = "C"});
            choices[1] = prFormaQuestionChoice(b, question, {.label = "C++", .disabled = true});
            choices[2] = prFormaQuestionChoice(b, question, {.label = "Rust"});
        } else if (item == 1) {
            question = prFormaQuestion(b, questionnaire,
                {.key = 2, .title = "Which platforms?", .chosen = &chosen[1], .multiple = true, .required = true});
            choices[0] = prFormaQuestionChoice(b, question, {.label = "macOS"});
            choices[1] = prFormaQuestionChoice(b, question, {.label = "Windows"});
        } else {
            question = prFormaQuestion(b, questionnaire,
                {.key = 3, .title = "Anything else?", .chosen = &chosen[2], .skipped = &skipped});
            PrFormaTextChange change{};
            input = prFormaQuestionInput(b, question, {.text = written}, &change);
            if (change.changed) {
                size_t size = change.text.size < sizeof(written) - 1 ? change.text.size : sizeof(written) - 1;
                prMemCopy(written, change.text.data, size);
                written[size] = 0;
            }
        }
        if (prFormaQuestionnaireActions(b, questionnaire))
            ++submitted;
    };
    f.frame();
    {
        Declared declared(f);
        CHECK(declared(questionnaire).role == PrSemanticRole_Form);
        CHECK(declared(question).role == PrSemanticRole_Group);
        CHECK((declared(question).states & PrSemanticStateFlag_Required) != 0);
        CHECK(declared(choices[0]).role == PrSemanticRole_Radio);
    }

    // Continuing from a question without an answer shows its error, and moves focus to its first answer.
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == choices[0]);
    f.key(PrAppKey_Enter, kPrAppPrimaryModifier);
    f.frame();
    CHECK(item == 0);
    {
        Declared declared(f);
        CHECK((declared(question).states & PrSemanticStateFlag_Invalid) != 0);
    }
    // The arrow toward the end does nothing until the question is answered. Where one is chosen, the arrows choose as
    // they move, past a disabled choice, and a shortcut chooses by the order of the choices that are not disabled, and
    // does not continue.
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(item == 0);
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(chosen[0] == 4);
    {
        Declared declared(f);
        CHECK((declared(question).states & PrSemanticStateFlag_Invalid) == 0);
    }
    f.key(PrAppKey('A'));
    f.frame();
    CHECK(chosen[0] == 1);
    CHECK(item == 0);
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(item == 1);
    f.frame();
    CHECK(prUiFocus(f.ui) == choices[0]);

    // Where several may be chosen, Space and the shortcuts toggle, and Enter chooses and continues.
    f.key(PrAppKey(' '));
    f.frame();
    f.key(PrAppKey('B'));
    f.frame();
    CHECK(chosen[1] == 3);
    f.key(PrAppKey('A'));
    f.frame();
    CHECK(chosen[1] == 2);
    f.key(PrAppKey_Left);
    f.frame();
    CHECK(item == 0);
    f.key(PrAppKey_Right);
    f.frame();
    f.frame();
    CHECK(item == 1);
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(chosen[1] == 3);
    CHECK(item == 2);
    f.frame();

    // The last question takes a written answer, which keeps its keys and continues on Enter while it has text. Skip
    // makes it valid without one.
    CHECK(prUiFocus(f.ui) == input);
    f.text("ab");
    f.key(PrAppKey_Left);
    f.frame();
    CHECK(item == 2);
    CHECK(PrStringView(written) == "ab");
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(submitted == 1);
    written[0] = 0;
    f.frame();
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(submitted == 1);
    PrLayoutNode actions = prLayoutNodeNextSibling(f.tree, question);
    PrLayoutNode skip = kPrLayoutNodeNone;
    {
        Declared declared(f);
        for (PrLayoutNode child = prLayoutNodeFirstChild(f.tree, actions); child != kPrLayoutNodeNone;
                child = prLayoutNodeNextSibling(f.tree, child)) {
            if (declared(child).name == "Skip")
                skip = child;
        }
    }
    REQUIRE(skip != kPrLayoutNodeNone);
    f.click(skip);
    CHECK(skipped);
    f.key(PrAppKey_Enter, kPrAppPrimaryModifier);
    f.frame();
    CHECK(submitted == 2);
}

TEST_CASE("a trace's lines are the items of its list, and one that opens is a button that opens its detail") {
    FormaFixture f;
    bool open = false;
    uint32_t pressed = 0;
    PrLayoutNode trace = kPrLayoutNodeNone;
    PrLayoutNode done = kPrLayoutNodeNone;
    PrLayoutNode run = kPrLayoutNodeNone;
    PrLayoutNode link = kPrLayoutNodeNone;
    PrLayoutNode detail = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        trace = prFormaTrace(b, UiBuilder(b).div(page, 1).w(400).node(), {.name = "Steps"});
        done = prFormaTraceLine(b, trace, {.key = 1, .title = "Ran the tests", .icon = PrIconKind_Check});
        run = prFormaTraceLine(b, trace, {
            .key = 2,
            .title = "Running the build",
            .description = "3 of 9",
            .icon = PrIconKind_Script,
            .status = PrFormaTraceStatus_Running,
            .open = &open,
        });
        detail = open ? prFormaTraceDetail(b, run) : kPrLayoutNodeNone;
        if (detail != kPrLayoutNodeNone)
            UiBuilder(b).div(detail).text("Compiling");
        link = prFormaTraceLine(b, trace, {.key = 3, .title = "Read the guide", .pressable = true});
        if (prFormaActivated(b, link))
            ++pressed;
    };
    f.frame();
    {
        Declared declared(f);
        CHECK(declared(trace).role == PrSemanticRole_List);
        CHECK(declared(prLayoutNodeParent(f.tree, done)).role == PrSemanticRole_ListItem);
        CHECK(declared(done).role == PrSemanticRole_Generic);
        CHECK(declared(run).role == PrSemanticRole_Button);
        CHECK(declared(run).name == "Running the build");
        CHECK(declared(run).description == "3 of 9");
        CHECK((declared(run).states & PrSemanticStateFlag_Expandable) != 0);
        CHECK((declared(run).states & PrSemanticStateFlag_Expanded) == 0);
        CHECK(declared(link).role == PrSemanticRole_Button);
    }

    // Tab reaches the lines that are controls, and Enter opens the detail, in line with the line's text, and closes it.
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == run);
    f.key(PrAppKey_Enter);
    f.frame();
    REQUIRE(open);
    REQUIRE(detail != kPrLayoutNodeNone);
    CHECK(prLayoutNodeParent(f.tree, detail) == prLayoutNodeParent(f.tree, run));
    CHECK(f.bounds(detail).top >= f.bounds(run).bottom);
    PrLayoutNode title = prLayoutNodeNextSibling(f.tree, prLayoutNodeFirstChild(f.tree, run));
    CHECK(f.bounds(prLayoutNodeFirstChild(f.tree, detail)).left == doctest::Approx(f.bounds(title).left));
    {
        Declared declared(f);
        CHECK((declared(run).states & PrSemanticStateFlag_Expanded) != 0);
    }
    f.click(run);
    CHECK_FALSE(open);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == link);
    f.key(PrAppKey(' '));
    f.frame();
    CHECK(pressed == 1);
}

TEST_CASE("a marker is a paragraph, or a status whose spinner a reader of the screen does not hear apart from its text") {
    FormaFixture f;
    PrLayoutNode note = kPrLayoutNodeNone;
    PrLayoutNode status = kPrLayoutNodeNone;
    PrLayoutNode date = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        note = prFormaMarker(b, page, {.key = 1, .text = "Syncing completed", .icon = PrIconKind_Check});
        status = prFormaMarker(b, page, {.key = 2, .text = "Running tests", .status = true, .busy = true});
        date = prFormaMarker(b, page, {.key = 3, .text = "Yesterday", .variant = PrFormaMarkerVariant_Separator});
    };
    f.frame();
    Declared declared(f);
    CHECK(declared(note).role == PrSemanticRole_Paragraph);
    CHECK(declared(status).role == PrSemanticRole_Status);
    CHECK(declared(date).role == PrSemanticRole_Paragraph);
    PrSemanticNodeDesc spinner = declared(prLayoutNodeFirstChild(f.tree, status));
    CHECK(spinner.role != PrSemanticRole_ProgressBar);
    // A separator's rules reach from its text to its edges.
    PrRect bounds = f.bounds(date);
    CHECK(f.bounds(prLayoutNodeFirstChild(f.tree, date)).left == doctest::Approx(bounds.left));
}

TEST_CASE("a bubble sits at its side as wide as its text, and a pressable bubble is a button") {
    FormaFixture f;
    PrLayoutNode column = kPrLayoutNodeNone;
    PrLayoutNode theirs = kPrLayoutNodeNone;
    PrLayoutNode mine = kPrLayoutNodeNone;
    PrLayoutNode ghost = kPrLayoutNodeNone;
    PrLayoutNode open = kPrLayoutNodeNone;
    uint32_t opened = 0;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        column = prFormaBubbleGroup(b, UiBuilder(b).div(page, 1).w(400).node(), 1);
        theirs = prFormaBubble(b, column, {.key = 1, .variant = PrFormaBubbleVariant_Secondary, .text = "Hello"});
        mine = prFormaBubble(b, column, {
            .key = 2,
            .end = true,
            .text = "Hi",
            .reactions = "2",
            .reactionsIcon = PrIconKind_Star,
            .reactionsName = "Reactions: 2 stars",
        });
        ghost = prFormaBubble(b, column, {.key = 3, .variant = PrFormaBubbleVariant_Ghost, .text = "An answer"});
        open = prFormaBubble(b, column, {.key = 4, .text = "A photo", .pressable = true});
        if (prFormaActivated(b, open))
            ++opened;
    };
    f.frame();
    PrRect area = f.bounds(column);
    CHECK(f.bounds(theirs).left == doctest::Approx(area.left));
    CHECK(f.bounds(theirs).right < area.left + 200);
    CHECK(f.bounds(mine).right == doctest::Approx(area.right));
    CHECK(f.bounds(ghost).right - f.bounds(ghost).left == doctest::Approx(area.right - area.left));
    {
        Declared declared(f);
        CHECK(declared(theirs).role == PrSemanticRole_Generic);
        CHECK(declared(open).role == PrSemanticRole_Button);
        CHECK(declared(open).name == "A photo");
        PrLayoutNode reactions = prLayoutNodeNextSibling(f.tree, prLayoutNodeFirstChild(f.tree, mine));
        CHECK(declared(reactions).role == PrSemanticRole_Image);
        CHECK(declared(reactions).name == "Reactions: 2 stars");
    }
    f.click(open);
    CHECK(opened == 1);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == open);
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(opened == 2);
}

TEST_CASE("a message is an article by its sender, with its avatar at its side, and its footer below at that side") {
    FormaFixture f;
    PrLayoutNode theirs = kPrLayoutNodeNone;
    PrLayoutNode mine = kPrLayoutNodeNone;
    PrLayoutNode footer = kPrLayoutNodeNone;
    PrLayoutNode bubble = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        PrLayoutNode column = UiBuilder(b).div(page, 1).w(400).node();
        theirs = prFormaMessage(b, column, {.key = 1, .header = "Ada", .avatar = "Ada Lovelace"});
        bubble = prFormaBubble(b, theirs, {.text = "Hello"});
        footer = UiBuilder(b).div(prFormaMessageFooter(b, theirs)).text("Sent").node();
        mine = prFormaMessage(b, column, {.key = 2, .end = true});
        prFormaBubble(b, mine, {.end = true, .text = "Hi"});
    };
    f.frame();
    Declared declared(f);
    PrLayoutNode article = prLayoutNodeParent(f.tree, prLayoutNodeParent(f.tree, theirs));
    CHECK(declared(article).role == PrSemanticRole_Article);
    CHECK(declared(article).name == "Ada");
    // The content is past the avatar, and what the footer below it holds starts where the content does.
    CHECK(f.bounds(theirs).left > f.bounds(article).left + 20);
    CHECK(f.bounds(footer).top >= f.bounds(bubble).bottom);
    CHECK(f.bounds(footer).left == doctest::Approx(f.bounds(theirs).left));
    PrLayoutNode mineArticle = prLayoutNodeParent(f.tree, prLayoutNodeParent(f.tree, mine));
    CHECK(declared(mineArticle).name.size == 0);
    CHECK(f.bounds(mine).right == doctest::Approx(f.bounds(mineArticle).right));
}

// A message scroller of rows, each at a key from 1 up, `rows` of them from `first`, whose heights the test sets, as the
// rows of messages that arrive and that stream in. A scroller that virtualizes creates the rows of its window, and the
// rows that arrive before the others splice into its list.
struct ScrollerFixture : FormaFixture {
    bool virtualized = false;
    uint32_t first = 1;
    uint32_t listed = 1;                    // the first row that the virtual list counts
    uint32_t last = 12;
    float heights[64] = {};
    PrLayoutNode log = kPrLayoutNodeNone;
    PrLayoutNode viewport = kPrLayoutNodeNone;
    PrLayoutNode rows[64] = {};
    bool toEnd = false;                     // whether the next build scrolls to the end, as sending a message does

    explicit ScrollerFixture(bool virtualizes) : virtualized(virtualizes) {
        for (float& height : heights)
            height = 40;
        content = [this](PrUiBuilder* b, PrLayoutNode page) {
            PrLayoutNode frame = UiBuilder(b).div(page, 1).w(400).h(300).node();
            log = prFormaMessageScroller(b, frame, {.name = "Messages", .virtualized = virtualized, .rowSize = 80});
            uint32_t from = first;
            uint32_t end = last + 1;
            if (virtualized) {
                PrUiVirtualList* list = prFormaVirtualList(b, log);
                if (first < listed)
                    prUiVirtualListSplice(list, 0, 0, listed - first);
                listed = first;
                PrUiVirtualListWindow window = prUiVirtualListWindow(ui, list, last + 1 - first);
                from = first + window.first;
                end = first + window.end;
            }
            for (PrLayoutNode& row : rows)
                row = kPrLayoutNodeNone;
            for (uint32_t key = from; key < end; ++key) {
                PrLayoutNode row = prFormaMessageScrollerRow(b, log, {.key = key, .index = key - first});
                rows[key] = UiBuilder(b).div(row).h(heights[key]).node();
            }
            if (toEnd)
                prFormaMessageScrollerScrollToEnd(b, log, PrUiScrollBehavior_Instant);
            toEnd = false;
        };
        frame();
        viewport = prLayoutNodeParent(tree, log);
    }

    // Returns the distance from the bottom of the last row to the bottom of the viewport.
    float belowLast() {
        return bounds(viewport).bottom - bounds(rows[last]).bottom;
    }

    // Returns the button that scrolls to the end, or kPrLayoutNodeNone.
    PrLayoutNode jump() {
        PrLayoutNode scroller = prLayoutNodeParent(tree, viewport);
        PrLayoutNode child = prLayoutNodeLastChild(tree, scroller);
        return child == viewport ? kPrLayoutNodeNone : child;
    }

    // Turns the wheel over the viewport by `dy`, and lets the scroll settle.
    void scrollBy(float dy) {
        PrRect port = bounds(viewport);
        wheel((port.left + port.right) / 2, (port.top + port.bottom) / 2, 0, dy);
        frame(500);
    }
};

TEST_CASE("a message scroller opens at its end, and follows it there as messages arrive and grow") {
    for (uint32_t mode = 0; mode < 2; ++mode) {
        bool virtualized = mode == 1;
        CAPTURE(virtualized);
        ScrollerFixture f(virtualized);
        // The first row is above what the scroller shows, where one that virtualizes has not created it.
        REQUIRE((f.rows[1] == kPrLayoutNodeNone || f.bounds(f.rows[1]).top < f.bounds(f.viewport).top));
        float end = f.belowLast();
        CHECK(end >= 0);
        CHECK(end < 40);
        CHECK(f.jump() == kPrLayoutNodeNone);
        {
            Declared declared(f);
            CHECK(declared(f.viewport).role == PrSemanticRole_Region);
            CHECK(declared(f.viewport).name == "Messages");
            CHECK(declared(f.log).role == PrSemanticRole_Log);
        }

        // A message arrives, and one grows as it streams in, a line at a time, across more than the view.
        ++f.last;
        f.frame();
        CHECK(f.belowLast() == doctest::Approx(end));
        for (uint32_t line = 0; line < 20; ++line) {
            f.heights[f.last] += 20;
            f.frame();
            CHECK(f.belowLast() == doctest::Approx(end));
        }
        CHECK(f.jump() == kPrLayoutNodeNone);
    }
}

TEST_CASE("a message scroller away from its end holds still as messages arrive and grow, until it is back at its end") {
    for (uint32_t mode = 0; mode < 2; ++mode) {
        bool virtualized = mode == 1;
        CAPTURE(virtualized);
        ScrollerFixture f(virtualized);
        float end = f.belowLast();

        // A pixel away from the end is away from it: what it shows holds still, and the button shows.
        f.scrollBy(-1);
        float held = f.bounds(f.rows[10]).top;
        ++f.last;
        f.frame();
        CHECK(f.bounds(f.rows[10]).top == doctest::Approx(held));
        for (uint32_t line = 0; line < 5; ++line) {
            f.heights[f.last] += 20;
            f.frame();
            CHECK(f.bounds(f.rows[10]).top == doctest::Approx(held));
        }
        REQUIRE(f.jump() != kPrLayoutNodeNone);

        // Further away, the same.
        f.scrollBy(-100);
        held = f.bounds(f.rows[8]).top;
        ++f.last;
        f.frame();
        f.heights[f.last] = 200;
        f.frame();
        CHECK(f.bounds(f.rows[8]).top == doctest::Approx(held));

        // The button scrolls back to the end, where the scroller follows again, and the button goes.
        f.click(f.jump());
        f.frame(1000);
        CHECK(f.belowLast() == doctest::Approx(end));
        CHECK(f.jump() == kPrLayoutNodeNone);
        ++f.last;
        f.frame();
        f.heights[f.last] = 120;
        f.frame();
        CHECK(f.belowLast() == doctest::Approx(end));

        // So does scrolling back to the end by hand.
        f.scrollBy(-50);
        f.scrollBy(10000);
        ++f.last;
        f.frame();
        CHECK(f.belowLast() == doctest::Approx(end));
    }
}

TEST_CASE("a message scroller scrolls to its end as the caller asks, as a message is sent") {
    for (uint32_t mode = 0; mode < 2; ++mode) {
        bool virtualized = mode == 1;
        CAPTURE(virtualized);
        ScrollerFixture f(virtualized);
        float end = f.belowLast();
        f.scrollBy(-200);
        REQUIRE(f.belowLast() < end - 100);
        ++f.last;
        f.toEnd = true;
        f.frame();
        f.frame();
        CHECK(f.belowLast() == doctest::Approx(end));
        ++f.last;
        f.frame();
        CHECK(f.belowLast() == doctest::Approx(end));
    }
}

TEST_CASE("a message scroller keeps its place as older messages load above what it shows") {
    for (uint32_t mode = 0; mode < 2; ++mode) {
        bool virtualized = mode == 1;
        CAPTURE(virtualized);
        ScrollerFixture f(virtualized);
        f.first = 20;
        f.last = 31;
        f.frame();
        f.scrollBy(-10000);
        PrRect port = f.bounds(f.viewport);
        float top = f.bounds(f.rows[20]).top;
        f.first = 15;
        f.frame();
        CHECK(f.bounds(f.rows[20]).top == doctest::Approx(top));
        CHECK(f.bounds(f.rows[15]).bottom <= port.top);
    }
}

TEST_CASE("a short transcript starts at the top of its message scroller, and fills it down as messages arrive") {
    for (uint32_t mode = 0; mode < 2; ++mode) {
        bool virtualized = mode == 1;
        CAPTURE(virtualized);
        ScrollerFixture f(virtualized);
        f.last = 1;
        f.frame();
        float top = f.bounds(f.rows[1]).top - f.bounds(f.viewport).top;
        CHECK(top >= 0);
        CHECK(top < 40);
        f.last = 2;
        f.frame();
        CHECK(f.bounds(f.rows[1]).top - f.bounds(f.viewport).top == doctest::Approx(top));
        CHECK(f.bounds(f.rows[2]).top > f.bounds(f.rows[1]).bottom);
        CHECK(f.jump() == kPrLayoutNodeNone);
    }
}

TEST_CASE("a mixed checkbox shows a dash, sets its flag as it is activated, and may be named apart from its label") {
    FormaFixture f;
    // The flags that the checkbox stands for, of which only the first is set.
    bool rows[2] = {true, false};
    PrLayoutNode all = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        bool every = rows[0] && rows[1];
        bool was = every;
        all = prFormaCheckbox(b, page, {.value = &every, .name = "Select all", .mixed = rows[0] != rows[1]});
        for (uint32_t i = 0; every != was && i < 2; ++i)
            rows[i] = every;
    };
    f.frame();
    {
        Declared declared(f);
        CHECK(declared(all).name == "Select all");
        CHECK((declared(all).states & PrSemanticStateFlag_Mixed) != 0);
        CHECK((declared(all).states & PrSemanticStateFlag_Checked) == 0);
    }
    f.click(all);
    CHECK(rows[0]);
    CHECK(rows[1]);
    {
        Declared declared(f);
        CHECK((declared(all).states & PrSemanticStateFlag_Mixed) == 0);
        CHECK((declared(all).states & PrSemanticStateFlag_Checked) != 0);
    }
    f.click(all);
    CHECK_FALSE(rows[0]);
    CHECK_FALSE(rows[1]);
}

TEST_CASE("a segmented control's segments report their activation, and the caller keeps the choice") {
    FormaFixture f;
    static const PrStringView kViews[] = {"Day", "Week", "Month"};
    uint32_t chosen = 0;
    PrLayoutNode segments[3] = {};
    PrLayoutNode control = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        control = prFormaSegmented(b, page, {.name = "View"});
        for (uint32_t i = 0; i < 3; ++i) {
            segments[i] = prFormaSegment(b, control, {.label = kViews[i], .selected = i == chosen});
            if (prFormaActivated(b, segments[i]))
                chosen = i;
        }
    };
    f.frame();
    f.click(segments[2]);
    CHECK(chosen == 2);
    f.click(segments[0]);
    CHECK(chosen == 0);
    CHECK(f.bounds(control).bottom - f.bounds(control).top == doctest::Approx(36));
}

TEST_CASE("a text field is a control's height, and as wide as its parent") {
    FormaFixture f;
    PrLayoutNode field = kPrLayoutNodeNone;
    bool changed = false;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        PrLayoutNode box = prUiBuilderDiv(b, page, 0);
        prUiBuilderWidth(b, prLayoutLengthPx(240));
        PrFormaTextChange change{};
        field = prFormaTextField(b, box, {.placeholder = "Email", .size = PrFormaSize_Large}, &change);
        changed |= change.changed;
    };
    f.frame();
    PrRect r = f.bounds(field);
    CHECK(r.right - r.left == doctest::Approx(240));
    CHECK(r.bottom - r.top == doctest::Approx(44));
    CHECK(!changed);
}

TEST_CASE("a text field and a select declare the placeholder that they show, which is no text of their own") {
    FormaFixture f;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        prFormaTextField(b, page, {.placeholder = "Email"}, nullptr);
        prFormaSelect(b, page, {.placeholder = "Fruit"});
    };
    f.frame();
    Declared declared(f);
    uint32_t found = 0;
    for (PrSemanticNode node = 1; node < prSemanticTreeNodeCount(declared.tree); ++node) {
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(declared.tree, node);
        if (desc.role != PrSemanticRole_Textbox && desc.role != PrSemanticRole_Combobox)
            continue;
        ++found;
        PrStringView placeholder = desc.role == PrSemanticRole_Textbox ? "Email" : "Fruit";
        CHECK(desc.placeholder == placeholder);
        for (uint32_t i = 0; i < prSemanticTreeItemCount(declared.tree, node); ++i)
            CHECK(prSemanticTreeItem(declared.tree, node, i).text != placeholder);
    }
    CHECK(found == 2);
}

TEST_CASE("a choice container is one stop of Tab traversal, at its selected item, and the arrows move the selection") {
    FormaFixture f;
    static const PrStringView kViews[] = {"Day", "Week", "Month"};
    uint32_t chosen = 1;
    uint32_t shown = 1;
    bool rtl = false;
    PrLayoutNode before = kPrLayoutNodeNone;
    PrLayoutNode after = kPrLayoutNodeNone;
    PrLayoutNode segments[3] = {};
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        before = prFormaButton(b, page, {.label = "Before"}, {});
        PrLayoutNode row = prUiBuilderDiv(b, page, 0);
        if (rtl)
            prUiBuilderDirection(b, PrTextDirection_Rtl);
        PrLayoutNode control = prFormaSegmented(b, row, {.name = "View"});
        shown = chosen;
        for (uint32_t i = 0; i < 3; ++i) {
            segments[i] = prFormaSegment(b, control, {.label = kViews[i], .selected = i == chosen});
            if (prFormaActivated(b, segments[i]))
                chosen = i;
        }
        after = prFormaButton(b, page, {.label = "After"}, {});
    };
    f.frame();
    f.click(before);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == segments[1]);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == after);
    f.key(PrAppKey_Tab, PrAppModifierFlag_Shift);
    f.frame();
    CHECK(prUiFocus(f.ui) == segments[1]);

    // The arrows select as they move, and wrap at either end. The frame shows the choice that its key made.
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(chosen == 2);
    CHECK(shown == 2);
    CHECK(prUiFocus(f.ui) == segments[2]);
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(chosen == 0);
    CHECK(prUiFocus(f.ui) == segments[0]);
    f.key(PrAppKey_Up);
    f.frame();
    CHECK(chosen == 2);
    f.key(PrAppKey_Home);
    f.frame();
    CHECK(chosen == 0);
    f.key(PrAppKey_End);
    f.frame();
    CHECK(chosen == 2);
    CHECK(prUiFocus(f.ui) == segments[2]);

    // Right to left, the arrow toward the inline end, Left, moves forward.
    rtl = true;
    f.frame();
    f.key(PrAppKey_Left);
    f.frame();
    CHECK(chosen == 0);
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(chosen == 2);
}

TEST_CASE("a radio group's arrows pass over a disabled radio, and with none selected its first radio is the Tab stop") {
    FormaFixture f;
    static const PrStringView kPlans[] = {"Free", "Team", "Enterprise"};
    uint32_t chosen = 3;
    PrLayoutNode before = kPrLayoutNodeNone;
    PrLayoutNode radios[3] = {};
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        before = prFormaButton(b, page, {.label = "Before"}, {});
        PrLayoutNode group = prFormaRadioGroup(b, page, {.name = "Plan"});
        for (uint32_t i = 0; i < 3; ++i) {
            radios[i] = prFormaRadio(b, group, {.label = kPlans[i], .selected = i == chosen, .disabled = i == 1});
            if (prFormaActivated(b, radios[i]))
                chosen = i;
        }
    };
    f.frame();
    f.click(before);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == radios[0]);
    CHECK(chosen == 3);
    f.key(PrAppKey(' '));
    f.frame();
    CHECK(chosen == 0);
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(chosen == 2);
    CHECK(prUiFocus(f.ui) == radios[2]);
    f.key(PrAppKey_Up);
    f.frame();
    CHECK(chosen == 0);
}

TEST_CASE("a field names its control, describes it by its message, and passes a click on its label to the control") {
    FormaFixture f;
    PrLayoutNode email = kPrLayoutNodeNone;
    PrLayoutNode remember = kPrLayoutNodeNone;
    PrLayoutNode place = kPrLayoutNodeNone;
    PrLayoutNode box = kPrLayoutNodeNone;
    bool on = false;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        place = prFormaField(b, page, {.label = "Email", .error = "An address has an @.", .required = true});
        email = prFormaTextField(b, place, {.text = "ada"}, nullptr);
        box = prFormaField(b, page, {.label = "Remember me", .description = "For 30 days"});
        remember = prFormaCheckbox(b, box, {.value = &on});
    };
    f.frame();
    // A field's label is its first child, before the control's place. The fixture's text has no font, so the label is
    // activated as a click would, apart from where its text would show.
    PrLayoutNode label = prLayoutNodeFirstChild(f.tree, prLayoutNodeParent(f.tree, place));
    PrLayoutNode checkLabel = prLayoutNodeFirstChild(f.tree, prLayoutNodeParent(f.tree, box));
    prUiActivate(f.ui, label);
    f.frame();
    CHECK(prUiFocus(f.ui) == email);
    prUiActivate(f.ui, checkLabel);
    f.frame();
    CHECK(on);

    PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
    prUiSemanticAppend(f.ui, kPrUiViewportMain, tree, kPrSemanticRoot);
    PrSemanticNodeDesc field = declared(tree, kPrSemanticRoot, prUiSemanticId(f.ui, email));
    CHECK(field.role == PrSemanticRole_Textbox);
    CHECK(field.name == "Email");
    CHECK(field.description == "An address has an @.");
    CHECK((field.states & PrSemanticStateFlag_Invalid) != 0);
    CHECK((field.states & PrSemanticStateFlag_Required) != 0);
    PrSemanticNodeDesc check = declared(tree, kPrSemanticRoot, prUiSemanticId(f.ui, remember));
    CHECK(check.name == "Remember me");
    CHECK(check.description == "For 30 days");
    prSemanticTreeDestroy(tree);
}

TEST_CASE("a slider takes a press on its track, steps by its keys in either direction, and by its semantic actions") {
    FormaFixture f;
    float volume = 50;
    bool rtl = false;
    PrLayoutNode slider = kPrLayoutNodeNone;
    uint32_t commits = 0;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        prUiSetEditSink(f.ui, page, [](void* context, PrLayoutNode, PrUiEditPhase phase) {
            if (phase == PrUiEditPhase_Commit)
                ++*static_cast<uint32_t*>(context);
        }, &commits);
        PrLayoutNode box = prUiBuilderDiv(b, page, 0);
        prUiBuilderWidth(b, prLayoutLengthPx(200));
        if (rtl)
            prUiBuilderDirection(b, PrTextDirection_Rtl);
        slider = prFormaSlider(b, box, {.value = &volume, .min = 0, .max = 100, .step = 1, .label = "Volume"});
    };
    f.frame();
    PrRect r = f.bounds(slider);
    // A press at the start of the track goes to the minimum, and its release commits the gesture.
    f.press(r.left + 1, (r.top + r.bottom) / 2);
    f.frame();
    f.frame();
    CHECK(volume == 0);
    CHECK(commits == 1);
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(volume == 1);
    f.key(PrAppKey_PageUp);
    f.frame();
    CHECK(volume == 11);
    f.key(PrAppKey_End);
    f.frame();
    CHECK(volume == 100);
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(volume == 99);
    REQUIRE(prUiSemanticAct(f.ui, prUiSemanticId(f.ui, slider), PrSemanticActionFlag_Decrement, ""));
    f.frame();
    CHECK(volume == 98);

    // Right to left, the arrow toward the inline end, Left, steps up.
    rtl = true;
    f.frame();
    f.key(PrAppKey_Left);
    f.frame();
    CHECK(volume == 99);
    REQUIRE(prUiSemanticAct(f.ui, prUiSemanticId(f.ui, slider), PrSemanticActionFlag_Increment, ""));
    f.frame();
    CHECK(volume == 100);
}

TEST_CASE("a toggle group's arrows move focus without pressing, and Tab returns to the item that last had focus") {
    FormaFixture f;
    static const PrStringView kStyles[] = {"Bold", "Italic", "Underline"};
    bool pressed[3] = {false, true, false};
    PrLayoutNode before = kPrLayoutNodeNone;
    PrLayoutNode items[3] = {};
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        before = prFormaButton(b, page, {.label = "Before"}, {});
        PrLayoutNode group = prFormaToggleGroup(b, page, {.name = "Style"});
        for (uint32_t i = 0; i < 3; ++i) {
            items[i] = prFormaToggleItem(b, group, {.label = kStyles[i], .pressed = pressed[i]});
            if (prFormaActivated(b, items[i]))
                pressed[i] = !pressed[i];
        }
    };
    f.frame();
    f.click(before);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[0]);
    f.key(PrAppKey_Right);
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[2]);
    CHECK(!pressed[0]);
    CHECK(pressed[1]);
    CHECK(!pressed[2]);
    f.key(PrAppKey(' '));
    f.frame();
    CHECK(pressed[2]);
    f.key(PrAppKey_Tab, PrAppModifierFlag_Shift);
    f.frame();
    CHECK(prUiFocus(f.ui) == before);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[2]);
}

TEST_CASE("forma sidebar groups that scroll share the height, and each keeps its label in view") {
    FormaFixture f;
    PrLayoutNode content = kPrLayoutNodeNone;
    PrLayoutNode groups[2] = {};
    uint32_t counts[2] = {40, 40};
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        PrLayoutNode frame = UiBuilder(b).div(page).flexRow().w(800).h(400).node();
        PrLayoutNode sidebar = prFormaSidebar(b, frame, {.name = "Places"});
        content = prFormaSidebarContent(b, sidebar);
        for (uint32_t i = 0; i < 2; ++i) {
            groups[i] = prFormaSidebarGroup(b, content,
                {.key = i + 1, .label = i == 0 ? "First" : "Second", .scrolls = true, .maxHeight = i == 0 ? 50.0f : 0});
            for (uint32_t k = 0; k < counts[i]; ++k)
                prFormaSidebarItem(b, groups[i], {.key = k + 1, .label = "Item"});
        }
    };
    auto heightOf = [&](PrLayoutNode node) { return f.bounds(node).bottom - f.bounds(node).top; };
    f.frame();
    // Both have more than there is room for, and the second ends where the content does.
    CHECK(heightOf(groups[0]) > 100);
    CHECK(heightOf(groups[0]) < heightOf(content) / 2);
    CHECK(f.bounds(groups[1]).bottom <= f.bounds(content).bottom + 0.5f);
    CHECK(f.bounds(groups[1]).top > f.bounds(groups[0]).bottom);
    // What a short group does not take is left to the other.
    float before = heightOf(groups[1]);
    counts[0] = 2;
    f.frame();
    CHECK(heightOf(groups[0]) < 100);
    CHECK(heightOf(groups[1]) > before);
}

TEST_CASE("a sidebar's items are one stop of Tab, at the current item, and the arrows move among them and a submenu") {
    FormaFixture f;
    static const PrStringView kPlaces[] = {"Home", "Inbox", "Calendar"};
    bool open = false;
    PrLayoutNode before = kPrLayoutNodeNone;
    PrLayoutNode after = kPrLayoutNodeNone;
    PrLayoutNode items[3] = {};
    PrLayoutNode subs[2] = {};
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        before = prFormaButton(b, page, {.label = "Before"}, {});
        PrLayoutNode frame = UiBuilder(b).div(page).flexRow().w(800).h(400).node();
        PrLayoutNode sidebar = prFormaSidebar(b, frame, {.name = "Places"});
        PrLayoutNode content = prFormaSidebarContent(b, sidebar);
        PrLayoutNode group = prFormaSidebarGroup(b, content, {.key = 1, .label = "Places"});
        for (uint32_t i = 0; i < 3; ++i)
            items[i] = prFormaSidebarItem(b, group, {.key = i + 1, .label = kPlaces[i], .current = i == 1});
        PrLayoutNode design = prFormaSidebarSubmenu(b, group, {.key = 9, .label = "Design", .open = &open});
        subs[0] = subs[1] = kPrLayoutNodeNone;
        for (uint32_t i = 0; i < 2 && design != kPrLayoutNodeNone; ++i)
            subs[i] = prFormaSidebarItem(b, design, {.key = i + 1, .label = i == 0 ? "Tokens" : "Icons"});
        after = prFormaButton(b, page, {.label = "After"}, {});
    };
    f.frame();
    f.click(before);
    auto focused = [&] { return String(Declared(f)(prUiFocus(f.ui)).name); };
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[1]);
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[2]);
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(focused() == "Design");
    // The arrow toward the end opens the submenu, and toward the start goes back from its items, then closes it.
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(open);
    f.frame();
    f.key(PrAppKey_Down);
    f.frame();
    REQUIRE(subs[0] != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == subs[0]);
    f.key(PrAppKey_Left);
    f.frame();
    CHECK(focused() == "Design");
    f.key(PrAppKey_Left);
    f.frame();
    CHECK_FALSE(open);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == after);
}

TEST_CASE("a sidebar's item is described by what its dot and its badge say, which the rail hides") {
    FormaFixture f;
    PrLayoutNode item = kPrLayoutNodeNone;
    bool open = true;
    bool dot = false;
    PrIconKind status = PrIconKind_None;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        UiElement frame = UiBuilder(b).div(page).w(600).h(300).flexRow();
        PrLayoutNode sidebar =
            prFormaSidebar(b, frame, {.name = "Places", .open = &open, .collapse = PrFormaSidebarCollapse_Icons});
        PrLayoutNode content = prFormaSidebarContent(b, sidebar);
        item = prFormaSidebarItem(b, content, {
            .key = 1,
            .label = "Sent",
            .icon = PrIconKind_Folder,
            .badge = "3",
            .dot = dot,
            .status = status,
            .description = "Three drafts",
        });
    };
    auto parts = [&] {
        uint32_t count = 0;
        for (PrLayoutNode at = prLayoutNodeFirstChild(f.tree, item); at != kPrLayoutNodeNone;
                at = prLayoutNodeNextSibling(f.tree, at))
            ++count;
        return count;
    };
    f.frame();
    f.frame();
    {
        Declared declared(f);
        CHECK(declared(item).name == "Sent");
        CHECK(declared(item).description == "Sent: Three drafts");
    }
    uint32_t plain = parts();
    dot = true;
    f.frame();
    CHECK(parts() == plain + 1);
    status = PrIconKind_Check;
    f.frame();
    CHECK(parts() == plain + 2);
    open = false;
    f.frame();
    f.frame(1000);
    f.frame();
    CHECK(parts() == 1);
}

TEST_CASE("a title bar drags the window, its controls take presses, and the window's buttons come last") {
    FormaFixture f;
    PrFormaTitleBar titleBar{.bar = {.height = 40, .leading = 70, .flags = PrAppTitleBarFlag_ProgramButtons}};
    PrLayoutNode row = kPrLayoutNodeNone;
    PrLayoutNode button = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        UiElement column = UiBuilder(b).div(page).w(800).flexCol();
        row = prFormaTitleBar(b, column, titleBar);
        button = prFormaButton(b, row, {.label = "Menu"}, {.size = PrFormaSize_Small});
    };
    f.frame();
    f.frame();
    PrAppOutput output = prUiOutput(f.ui);
    REQUIRE(output.titleBarRegionCount == 5);
    const PrAppTitleBarRegion* regions = output.titleBarRegions;
    CHECK(regions[0].kind == PrAppTitleBarRegionKind_Drag);
    CHECK(regions[0].rect.left == 0);
    CHECK(regions[0].rect.right == 800);
    CHECK(regions[0].rect.bottom - regions[0].rect.top == 40);
    CHECK(regions[1].kind == PrAppTitleBarRegionKind_Client);
    CHECK(regions[1].rect.left == f.bounds(button).left);
    CHECK(regions[2].kind == PrAppTitleBarRegionKind_Minimize);
    CHECK(regions[3].kind == PrAppTitleBarRegionKind_Maximize);
    CHECK(regions[4].kind == PrAppTitleBarRegionKind_Close);
    CHECK(regions[4].rect.right == 800);
    CHECK(f.bounds(row).left == 70);
    CHECK(f.bounds(row).right == regions[2].rect.left);

    // The system draws its own buttons in the insets of a window that does not ask for the program's.
    titleBar.bar = PrAppTitleBar{.height = 40, .leading = 70, .trailing = 30};
    f.frame();
    f.frame();
    CHECK(prUiOutput(f.ui).titleBarRegionCount == 2);
    CHECK(f.bounds(row).right == 770);

    // A window without a custom title bar keeps the row, which no longer drags it.
    titleBar.bar = PrAppTitleBar{};
    f.frame();
    f.frame();
    CHECK(prUiOutput(f.ui).titleBarRegionCount == 0);
    CHECK(f.bounds(row).left == 0);
    CHECK(f.bounds(row).bottom - f.bounds(row).top >= f.bounds(button).bottom - f.bounds(button).top);
}

TEST_CASE("a sidebar is navigation of links, which collapses to its icons, their labels as tooltips, or off the window") {
    FormaFixture f;
    bool open = true;
    PrFormaSidebarCollapse collapse = PrFormaSidebarCollapse_Icons;
    PrLayoutNode sidebar = kPrLayoutNodeNone;
    PrLayoutNode item = kPrLayoutNodeNone;
    PrLayoutNode trigger = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        PrLayoutNode frame = UiBuilder(b).div(page).flexRow().w(800).h(400).node();
        sidebar = prFormaSidebar(b, frame, {.name = "Places", .open = &open, .collapse = collapse});
        item = kPrLayoutNodeNone;
        if (sidebar != kPrLayoutNodeNone) {
            PrLayoutNode content = prFormaSidebarContent(b, sidebar);
            PrFormaSidebarItem inbox{.key = 1, .label = "Inbox", .icon = PrIconKind_Inbox, .current = true, .badge = "3"};
            item = prFormaSidebarItem(b, content, inbox);
        }
        trigger = prFormaSidebarTrigger(b, UiBuilder(b).div(frame).node(), {.open = &open, .sidebar = sidebar});
    };
    f.frame();
    {
        Declared declared(f);
        CHECK(declared(sidebar).role == PrSemanticRole_Navigation);
        CHECK(declared(sidebar).name == "Places");
        CHECK(declared(item).role == PrSemanticRole_Link);
        CHECK(declared(item).name == "Inbox 3");
        CHECK(declared(item).current == PrSemanticCurrent_Page);
        CHECK((declared(trigger).states & PrSemanticStateFlag_Expanded) != 0);
        CHECK(declared(trigger).controls == prUiSemanticId(f.ui, sidebar));
    }
    float wide = f.bounds(sidebar).right - f.bounds(sidebar).left;
    CHECK(wide > 200);

    // Collapsed to its icons, an item shows its icon alone, and its label as a tooltip.
    f.click(trigger);
    CHECK_FALSE(open);
    f.frame(500);
    f.frame(500);
    REQUIRE(sidebar != kPrLayoutNodeNone);
    float narrow = f.bounds(sidebar).right - f.bounds(sidebar).left;
    CHECK(narrow < 60);
    CHECK(prLayoutNodeNextSibling(f.tree, prLayoutNodeFirstChild(f.tree, item)) == kPrLayoutNodeNone);
    {
        Declared declared(f);
        CHECK(declared(item).name == "Inbox 3");
        CHECK(declared(item).description == "Inbox");
        CHECK((declared(trigger).states & PrSemanticStateFlag_Expanded) == 0);
    }

    // Collapsed off the window, it is gone once it has moved off, and the trigger brings it back.
    collapse = PrFormaSidebarCollapse_Offcanvas;
    f.frame(500);
    f.frame(500);
    CHECK(sidebar == kPrLayoutNodeNone);
    CHECK(Declared(f)(trigger).controls == 0);
    f.click(trigger);
    CHECK(open);
    f.frame(500);
    f.frame(500);
    REQUIRE(sidebar != kPrLayoutNodeNone);
    CHECK(f.bounds(sidebar).right - f.bounds(sidebar).left == doctest::Approx(wide));
}

TEST_CASE("tabs select as the arrows along the row move, take no arrows across it, and Tab goes on to the panel") {
    FormaFixture f;
    static const PrStringView kTabs[] = {"Account", "Password", "Billing"};
    uint32_t selected = 0;
    PrLayoutNode tabs[3] = {};
    PrLayoutNode panel = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        PrLayoutNode list = prFormaTabList(b, page, {.name = "Settings"});
        for (uint32_t i = 0; i < 3; ++i) {
            tabs[i] = prFormaTab(b, list, {.label = kTabs[i], .selected = i == selected});
            if (prFormaActivated(b, tabs[i]))
                selected = i;
        }
        panel = prFormaTabPanel(b, page, {.name = kTabs[selected]});
    };
    f.frame();
    f.click(tabs[0]);
    f.key(PrAppKey_Left);
    f.frame();
    CHECK(selected == 2);
    CHECK(prUiFocus(f.ui) == tabs[2]);
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(selected == 2);
    f.key(PrAppKey_Home);
    f.frame();
    CHECK(selected == 0);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == panel);
}

TEST_CASE("a progress bar declares its value as a range, and an indeterminate one declares that it is busy") {
    FormaFixture f;
    PrLayoutNode known = kPrLayoutNodeNone;
    PrLayoutNode waiting = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        known = prFormaProgress(b, page, {.value = 0.4f, .label = "Upload"});
        waiting = prFormaProgress(b, page, {.indeterminate = true, .label = "Sync"});
    };
    f.frame();
    PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
    prUiSemanticAppend(f.ui, kPrUiViewportMain, tree, kPrSemanticRoot);
    PrSemanticNodeDesc upload = declared(tree, kPrSemanticRoot, prUiSemanticId(f.ui, known));
    CHECK(upload.role == PrSemanticRole_ProgressBar);
    CHECK(upload.range.now == doctest::Approx(40));
    CHECK(upload.value == "40%");
    PrSemanticNodeDesc sync = declared(tree, kPrSemanticRoot, prUiSemanticId(f.ui, waiting));
    CHECK((sync.states & PrSemanticStateFlag_Busy) != 0);
    prSemanticTreeDestroy(tree);
}

TEST_CASE("a menu opens from its trigger by the keyboard, moves among its items, and closes on a choice") {
    FormaFixture f;
    PrLayoutNode trigger = kPrLayoutNodeNone;
    PrLayoutNode menu = kPrLayoutNodeNone;
    PrLayoutNode items[3] = {};
    uint32_t ran = 0;
    bool wrap = false;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        trigger = prFormaButton(b, page, {.label = "Edit"}, {});
        menu = prFormaMenu(b, trigger, {.name = "Edit"});
        if (menu == kPrLayoutNodeNone)
            return;
        items[0] = prFormaMenuItem(b, menu, {.key = 1, .label = "Cut", .shortcut = "⌘X"});
        items[1] = prFormaMenuItem(b, menu, {.key = 2, .label = "Copy", .disabled = true});
        items[2] = prFormaMenuCheck(b, menu, {.key = 3, .label = "Wrap lines", .value = &wrap});
        if (prFormaActivated(b, items[0]))
            ++ran;
    };
    f.frame();
    f.click(trigger);
    f.key(PrAppKey_Escape);
    f.frame();
    REQUIRE(menu == kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == trigger);

    // Down on the trigger opens the menu with focus on its first item, and Down passes over the disabled one.
    f.key(PrAppKey_Down);
    f.frame();
    REQUIRE(menu != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == items[0]);
    {
        Declared declared(f);
        CHECK((declared(trigger).states & PrSemanticStateFlag_Expanded) != 0);
        CHECK((declared(trigger).actions & PrSemanticActionFlag_Collapse) != 0);
        CHECK(declared(trigger).controls == prUiSemanticId(f.ui, menu));
        CHECK(declared(menu).role == PrSemanticRole_Menu);
        CHECK(declared(items[2]).role == PrSemanticRole_MenuItemCheckbox);
    }
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[2]);
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(wrap);
    CHECK(menu == kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == trigger);

    // A command runs as it closes the menu.
    f.key(PrAppKey_Enter);
    f.frame();
    REQUIRE(menu != kPrLayoutNodeNone);
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(ran == 1);
    CHECK(menu == kPrLayoutNodeNone);
    {
        Declared declared(f);
        CHECK((declared(trigger).states & PrSemanticStateFlag_Expanded) == 0);
    }
}

TEST_CASE("a submenu opens from its item by the arrows, and a choice in it closes every menu") {
    FormaFixture f;
    PrLayoutNode trigger = kPrLayoutNodeNone;
    PrLayoutNode menu = kPrLayoutNodeNone;
    PrLayoutNode sub = kPrLayoutNodeNone;
    PrLayoutNode shares[2] = {};
    uint32_t shared = 0;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        trigger = prFormaButton(b, page, {.label = "File"}, {});
        menu = prFormaMenu(b, trigger, {.name = "File"});
        sub = kPrLayoutNodeNone;
        if (menu == kPrLayoutNodeNone)
            return;
        prFormaMenuItem(b, menu, {.key = 1, .label = "Open"});
        sub = prFormaMenuSub(b, menu, {.key = 2, .label = "Share"});
        if (sub == kPrLayoutNodeNone)
            return;
        shares[0] = prFormaMenuItem(b, sub, {.key = 1, .label = "Email"});
        shares[1] = prFormaMenuItem(b, sub, {.key = 2, .label = "Link"});
        if (prFormaActivated(b, shares[1]))
            ++shared;
    };
    f.frame();
    prUiSetFocus(f.ui, trigger);
    f.frame();
    f.key(PrAppKey_Down);
    f.key(PrAppKey_Down);
    f.frame();
    PrLayoutNode opener = prUiFocus(f.ui);
    {
        Declared declared(f);
        PrSemanticNodeDesc item = declared(opener);
        CHECK(item.name == "Share");
        CHECK(item.popup == PrSemanticPopup_Menu);
        CHECK((item.states & PrSemanticStateFlag_Expanded) == 0);
    }

    // The arrow toward the end opens the submenu with focus in it, and the one toward the start closes it.
    f.key(PrAppKey_Right);
    f.frame();
    REQUIRE(sub != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == shares[0]);
    CHECK((Declared(f)(opener).states & PrSemanticStateFlag_Expanded) != 0);
    f.key(PrAppKey_Left);
    f.frame();
    CHECK(sub == kPrLayoutNodeNone);
    CHECK(menu != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == opener);

    // A choice in the submenu closes both menus, and focus goes back to the trigger.
    f.key(PrAppKey_Right);
    f.frame();
    f.key(PrAppKey_Down);
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(shared == 1);
    CHECK(menu == kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == trigger);

    // Tab in the submenu leaves both menus.
    f.key(PrAppKey_Down);
    f.key(PrAppKey_Down);
    f.frame();
    f.key(PrAppKey_Enter);
    f.frame();
    REQUIRE(sub != kPrLayoutNodeNone);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(menu == kPrLayoutNodeNone);
}

TEST_CASE("a submenu opens as the pointer rests on its item, and closes as focus moves to another item") {
    FormaFixture f;
    PrLayoutNode trigger = kPrLayoutNodeNone;
    PrLayoutNode menu = kPrLayoutNodeNone;
    PrLayoutNode first = kPrLayoutNodeNone;
    PrLayoutNode sub = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        trigger = prFormaButton(b, page, {.label = "File"}, {});
        menu = prFormaMenu(b, trigger, {.name = "File"});
        sub = kPrLayoutNodeNone;
        if (menu == kPrLayoutNodeNone)
            return;
        first = prFormaMenuItem(b, menu, {.key = 1, .label = "Open"});
        sub = prFormaMenuSub(b, menu, {.key = 2, .label = "Share"});
        if (sub != kPrLayoutNodeNone)
            prFormaMenuItem(b, sub, {.key = 1, .label = "Email"});
    };
    f.frame();
    f.click(trigger);
    REQUIRE(menu != kPrLayoutNodeNone);
    // The item below the first is the submenu's.
    PrRect open = f.bounds(first);
    float y = open.bottom + (open.bottom - open.top) / 2;
    f.move((open.left + open.right) / 2, y);
    f.frame();
    CHECK(sub == kPrLayoutNodeNone);
    f.frame(500);
    f.frame(500);
    REQUIRE(sub != kPrLayoutNodeNone);
    // The pointer leaves focus on the item.
    PrLayoutNode opener = prUiFocus(f.ui);
    CHECK(Declared(f)(opener).name == "Share");
    f.key(PrAppKey_Up);
    f.frame();
    CHECK(sub == kPrLayoutNodeNone);
    CHECK(menu != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == first);
}

TEST_CASE("the pointer passes over the items on its way to an open submenu, and an item it rests on takes focus") {
    FormaFixture f;
    PrLayoutNode trigger = kPrLayoutNodeNone;
    PrLayoutNode menu = kPrLayoutNodeNone;
    PrLayoutNode first = kPrLayoutNodeNone;
    PrLayoutNode print = kPrLayoutNodeNone;
    PrLayoutNode sub = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        trigger = prFormaButton(b, page, {.label = "File"}, {});
        menu = prFormaMenu(b, trigger, {.name = "File"});
        sub = kPrLayoutNodeNone;
        if (menu == kPrLayoutNodeNone)
            return;
        first = prFormaMenuItem(b, menu, {.key = 1, .label = "Open"});
        sub = prFormaMenuSub(b, menu, {.key = 2, .label = "Share"});
        if (sub != kPrLayoutNodeNone) {
            static const char* const kShares[] = {"Email", "Messages", "Copy link"};
            for (uint32_t i = 0; i < countOf(kShares); ++i)
                prFormaMenuItem(b, sub, {.key = i + 1, .label = kShares[i]});
        }
        print = prFormaMenuItem(b, menu, {.key = 3, .label = "Print"});
    };
    f.frame();
    f.click(trigger);
    REQUIRE(menu != kPrLayoutNodeNone);
    // The submenu's item is the second, between Open and Print.
    PrRect open = f.bounds(first);
    PrRect below = f.bounds(print);
    float height = open.bottom - open.top;
    PrVec2 share{open.right - 6, open.bottom + height / 2};
    f.move(share.x, share.y);
    f.frame(500);
    f.frame(500);
    REQUIRE(sub != kPrLayoutNodeNone);
    // On its way down and across to the submenu, the pointer comes over Print, which does not take focus, and the
    // submenu stays.
    f.frame(500);
    f.move(open.right - 2, (below.top + below.bottom) / 2);
    f.frame(50);
    CHECK(sub != kPrLayoutNodeNone);
    CHECK(Declared(f)(prUiFocus(f.ui)).name == "Share");
    // As the pointer rests there, Print takes focus, and the submenu closes, at the frame that the rest asked for.
    PrClockTime rest = prUiOutput(f.ui).frameTime;
    CHECK(rest > f.now());
    f.frame(rest - f.now());
    CHECK(prUiFocus(f.ui) == print);
    CHECK(prClockTimeIsNone(prUiOutput(f.ui).frameTime));
    f.frame();
    CHECK(prUiFocus(f.ui) == print);
    CHECK(sub == kPrLayoutNodeNone);
    // Straight down from the submenu's item, the pointer is on its way to nothing, and Print takes focus at once.
    f.move(share.x, share.y);
    f.frame(500);
    f.frame(500);
    REQUIRE(sub != kPrLayoutNodeNone);
    f.move(share.x - 60, share.y);
    f.frame(50);
    f.move(share.x - 60, (below.top + below.bottom) / 2);
    f.frame(50);
    CHECK(prUiFocus(f.ui) == print);
    f.frame(50);
    CHECK(sub == kPrLayoutNodeNone);
}

TEST_CASE("a context menu opens at a secondary click and below the focus for the Menu key") {
    FormaFixture f;
    PrLayoutNode host = kPrLayoutNodeNone;
    PrLayoutNode file = kPrLayoutNodeNone;
    PrLayoutNode menu = kPrLayoutNodeNone;
    PrLayoutNode rename = kPrLayoutNodeNone;
    uint32_t renamed = 0;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        host = UiBuilder(b).div(page).w(400).h(300).node();
        file = prFormaButton(b, host, {.label = "notes.txt"}, {});
        menu = prFormaContextMenu(b, host, {.name = "File"});
        if (menu == kPrLayoutNodeNone)
            return;
        rename = prFormaMenuItem(b, menu, {.key = 1, .label = "Rename"});
        prFormaMenuItem(b, menu, {.key = 2, .label = "Delete", .danger = true});
        if (prFormaActivated(b, rename))
            ++renamed;
    };
    f.frame();
    CHECK((Declared(f)(file).actions & PrSemanticActionFlag_ShowMenu) == 0);
    PrRect area = f.bounds(host);
    f.press(area.left + 200, area.top + 150, 1);
    f.frame();
    // The menu rises into place as it opens.
    f.frame(500);
    REQUIRE(menu != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == rename);
    PrRect at = f.bounds(menu);
    CHECK(at.left == doctest::Approx(area.left + 200).epsilon(0.01));
    CHECK(at.top >= area.top + 150);
    // A press elsewhere closes it.
    f.press(area.left + 10, area.top + 290);
    f.frame();
    CHECK(menu == kPrLayoutNodeNone);

    // The Menu key opens it below the focused node, and a choice closes it with focus back on that node.
    prUiSetFocus(f.ui, file);
    f.frame();
    f.key(PrAppKey_ContextMenu);
    f.frame();
    f.frame(500);
    REQUIRE(menu != kPrLayoutNodeNone);
    CHECK(f.bounds(menu).top >= f.bounds(file).bottom);
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(renamed == 1);
    CHECK(menu == kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == file);
}

TEST_CASE("a select's list opens at the chosen option, and a choice closes it with focus back on the control") {
    for (uint32_t mode = 0; mode < 2; ++mode) {
        bool virtualized = mode == 1;
        CAPTURE(virtualized);
        FormaFixture f;
        static const PrStringView kFruit[] = {"Apple", "Banana", "Cherry"};
        uint32_t chosen = 1;
        PrLayoutNode list = kPrLayoutNodeNone;
        PrLayoutNode options[3] = {};
        f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
            PrLayoutNode place = prFormaField(b, page, {.label = "Fruit"});
            list = prFormaSelect(b, place, {.value = kFruit[chosen], .virtualized = virtualized, .chosen = chosen});
            if (list == kPrLayoutNodeNone)
                return;
            f.eachRow(b, list, virtualized, 3, [&](uint32_t i) {
                PrFormaSelectOption option{.key = i + 1, .index = i, .label = kFruit[i], .selected = i == chosen};
                options[i] = prFormaSelectOption(b, list, option);
                if (prFormaActivated(b, options[i]))
                    chosen = i;
            });
        };
        f.frame();
        f.key(PrAppKey_Tab);
        f.frame();
        PrLayoutNode control = prUiFocus(f.ui);
        f.key(PrAppKey_Down);
        f.frame();
        REQUIRE(list != kPrLayoutNodeNone);
        CHECK(prUiFocus(f.ui) == options[1]);
        {
            Declared declared(f);
            CHECK(declared(list).role == PrSemanticRole_Listbox);
            CHECK(declared(list).name == "Fruit");
            CHECK(declared(control).controls == prUiSemanticId(f.ui, list));
        }
        f.key(PrAppKey_Down);
        f.key(PrAppKey_Enter);
        f.frame();
        CHECK(chosen == 2);
        CHECK(list == kPrLayoutNodeNone);
        CHECK(prUiFocus(f.ui) == control);
        Declared declared(f);
        PrSemanticNodeDesc combobox = declared(control);
        CHECK(combobox.role == PrSemanticRole_Combobox);
        CHECK(combobox.name == "Fruit");
        CHECK(combobox.value == "Cherry");
        CHECK(combobox.popup == PrSemanticPopup_Listbox);
    }
}

TEST_CASE("a select whose list virtualizes opens at the chosen option, which it has not created, and its keys page "
        "past the options that are disabled") {
    FormaFixture f;
    constexpr uint32_t kCount = 10000;
    uint32_t chosen = 5000;
    PrLayoutNode place = kPrLayoutNodeNone;
    PrLayoutNode list = kPrLayoutNodeNone;
    Array<PrLayoutNode> options;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        place = UiBuilder(b).div(page, 1).w(200).node();
        String value = format("Option {}", chosen);
        list = prFormaSelect(b, place, {.value = value, .name = "Option", .virtualized = true, .chosen = chosen});
        options.clear();
        options.resize(kCount);
        if (list == kPrLayoutNodeNone)
            return;
        f.eachRow(b, list, true, kCount, [&](uint32_t i) {
            String label = format("Option {}", i);
            PrFormaSelectOption option{
                .key = i + 1,
                .index = i,
                .label = label,
                .selected = i == chosen,
                .disabled = i >= kCount - 3,
            };
            options[i] = prFormaSelectOption(b, list, option);
            if (prFormaActivated(b, options[i]))
                chosen = i;
        });
    };
    f.frame();
    PrLayoutNode control = prLayoutNodeFirstChild(f.tree, place);
    f.click(control);
    f.frame();
    REQUIRE(list != kPrLayoutNodeNone);
    REQUIRE(options[5000] != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == options[5000]);
    CHECK(options[0] == kPrLayoutNodeNone);
    // The page keys move by what the list shows, and End to the last option.
    f.key(PrAppKey_PageDown);
    f.frame();
    PrLayoutNode focus = prUiFocus(f.ui);
    uint32_t paged = 0;
    for (uint32_t i = 5001; i < 5020; ++i)
        paged = options[i] == focus ? i : paged;
    CHECK(paged > 5001);
    // End goes to the last option that is not disabled.
    f.key(PrAppKey_End);
    f.frame();
    REQUIRE(options[kCount - 4] != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == options[kCount - 4]);
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(chosen == kCount - 4);
    CHECK(list == kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == control);
}

TEST_CASE("a calendar shows the chosen day's month in weeks, and the keys move focus among its days and months") {
    FormaFixture f;
    int64_t day = prDateTimeToDays(PrDateTime{.year = 2026, .month = 12, .day = 17});
    // The fixture's clock reads the first day of 2026.
    int64_t today = prDateTimeToDays(prTimeZoneDateTime(prFormaLocale(f.forma).timeZone, prClockSystemNow(&f.clock)));
    PrLayoutNode calendar = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        calendar = prFormaCalendar(b, page, {.day = &day, .today = today, .name = "Due"});
    };
    // The day in a week of the grid, after the row of the weekdays' names.
    auto cell = [&](uint32_t week, uint32_t weekday) {
        PrLayoutNode grid = prLayoutNodeNextSibling(f.tree, prLayoutNodeFirstChild(f.tree, calendar));
        PrLayoutNode row = prLayoutNodeFirstChild(f.tree, grid);
        for (uint32_t i = 0; i <= week; ++i)
            row = prLayoutNodeNextSibling(f.tree, row);
        PrLayoutNode node = prLayoutNodeFirstChild(f.tree, row);
        for (uint32_t i = 0; i < weekday; ++i)
            node = prLayoutNodeNextSibling(f.tree, node);
        return node;
    };
    auto grid = [&] { return prLayoutNodeNextSibling(f.tree, prLayoutNodeFirstChild(f.tree, calendar)); };
    f.frame();
    // December 2026 starts on a Tuesday, and its weeks start on Sunday, November 29.
    {
        Declared declared(f);
        CHECK(declared(calendar).name == "Due");
        CHECK(declared(grid()).role == PrSemanticRole_Grid);
        CHECK(declared(grid()).name == "December 2026");
        PrLayoutNode heads = prLayoutNodeFirstChild(f.tree, grid());
        CHECK(declared(prLayoutNodeFirstChild(f.tree, heads)).name == "Sunday");
        CHECK(declared(cell(0, 0)).name == "Sunday, November 29, 2026");
        PrSemanticNodeDesc chosen = declared(cell(2, 4));
        CHECK(chosen.role == PrSemanticRole_GridCell);
        CHECK(chosen.name == "Thursday, December 17, 2026");
        CHECK((chosen.states & PrSemanticStateFlag_Selected) != 0);
    }

    // A press chooses a day, which takes focus.
    f.click(cell(2, 5));
    f.frame();
    CHECK(day == prDateTimeToDays(PrDateTime{.year = 2026, .month = 12, .day = 18}));
    CHECK(prUiFocus(f.ui) == cell(2, 5));

    // The arrows move focus by a day and a week, and Page Down to the next month, which the grid shows.
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(prUiFocus(f.ui) == cell(2, 6));
    // The focus ring is an outline, on a day raised over the days beside it, which would otherwise cover it.
    {
        PrLayoutStyle style = prLayoutStyleRecord(f.tree, prLayoutNodeStyle(f.tree, cell(2, 6)));
        PrLayoutDecorationStyle ring = prLayoutDecorationStyleRecord(f.tree, style.groups[PrLayoutGroup_Decoration]);
        CHECK(ring.outlineStyle == PrDrawBorderStyle_Solid);
        CHECK(prLayoutUnitToPx(ring.outlineWidth) > 0);
        CHECK(prLayoutBoxStyleRecord(f.tree, style.groups[PrLayoutGroup_Box]).zIndexed);
        CHECK(prLayoutEffectStyleRecord(f.tree, style.groups[PrLayoutGroup_Effect]).zIndex == 1);
    }
    f.key(PrAppKey_Down);
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(Declared(f)(prUiFocus(f.ui)).name == "Saturday, January 2, 2027");
    CHECK(Declared(f)(grid()).name == "January 2027");
    f.key(PrAppKey_Home);
    f.frame();
    CHECK(Declared(f)(prUiFocus(f.ui)).name == "Sunday, December 27, 2026");
    f.key(PrAppKey_PageDown, PrAppModifierFlag_Shift);
    f.frame();
    CHECK(Declared(f)(prUiFocus(f.ui)).name == "Monday, December 27, 2027");

    // Enter chooses the day that has focus.
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(day == prDateTimeToDays(PrDateTime{.year = 2027, .month = 12, .day = 27}));

    // In French, the weeks start on Monday, and the names are French.
    prFormaSetLocale(f.forma, {.locale = prIntlLocaleFromId("fr-FR"), .timeZone = PrTimeZone_UTC});
    f.frame();
    {
        Declared declared(f);
        CHECK(declared(grid()).name == "décembre 2027");
        CHECK(declared(prLayoutNodeFirstChild(f.tree, prLayoutNodeFirstChild(f.tree, grid()))).name == "lundi");
        CHECK(declared(cell(0, 0)).name == "lundi 29 novembre 2027");
    }
}

TEST_CASE("a date picker opens its calendar at the chosen day, and closes as a day is chosen, giving focus back") {
    FormaFixture f;
    int64_t day = prDateTimeToDays(PrDateTime{.year = 2026, .month = 12, .day = 17});
    // The fixture's clock reads the first day of 2026.
    int64_t today = prDateTimeToDays(prTimeZoneDateTime(prFormaLocale(f.forma).timeZone, prClockSystemNow(&f.clock)));
    PrLayoutNode picker = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        PrLayoutNode place = prFormaField(b, page, {.label = "Due"});
        picker = prFormaDatePicker(b, place, {.day = &day, .today = today});
    };
    f.frame();
    {
        Declared declared(f);
        CHECK(declared(picker).name == "Due");
        CHECK(declared(picker).value == "December 17, 2026");
        CHECK(declared(picker).popup == PrSemanticPopup_Dialog);
    }
    f.click(picker);
    f.frame();
    PrLayoutNode focus = prUiFocus(f.ui);
    CHECK(Declared(f)(focus).name == "Thursday, December 17, 2026");
    f.key(PrAppKey_Left);
    f.frame();
    f.key(PrAppKey_Enter);
    f.frame();
    f.frame();
    CHECK(day == prDateTimeToDays(PrDateTime{.year = 2026, .month = 12, .day = 16}));
    CHECK(prUiFocus(f.ui) == picker);
    CHECK(Declared(f)(picker).value == "December 16, 2026");
    CHECK((Declared(f)(picker).states & PrSemanticStateFlag_Expanded) == 0);
}

TEST_CASE("a code field keeps the digits that are typed or pasted, up to its length, and shows one in each box") {
    FormaFixture f;
    PrRawString text = prRawStringEmpty();
    PrLayoutNode code = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        PrLayoutNode place = prFormaField(b, page, {.label = "Code"});
        PrFormaTextChange change{};
        code = prFormaCodeField(b, place, {.text = prRawStringView(&text), .group = 3}, &change);
        if (change.changed)
            prRawStringReplace(&text, change.text);
    };
    f.frame();
    PrLayoutNode input = prLayoutNodeFirstChild(f.tree, code);
    f.key(PrAppKey_Tab);
    f.frame();
    REQUIRE(prUiFocus(f.ui) == input);
    {
        Declared declared(f);
        CHECK(declared(input).role == PrSemanticRole_Textbox);
        CHECK(declared(input).name == "Code");
    }

    // What is not a digit is dropped, and what is past the length.
    f.text("12a3");
    f.frame();
    f.frame();
    CHECK(prRawStringView(&text) == "123");
    f.text("-4567");
    f.frame();
    f.frame();
    CHECK(prRawStringView(&text) == "123456");
    {
        Declared declared(f);
        CHECK(declared(input).value == "123456");
        // The boxes show the field's value, which only the field declares.
        PrRawString dump = prSemanticTreeDump(declared.tree);
        CHECK_FALSE(prStringContains(prRawStringView(&dump), "\"1\""));
        prRawStringReset(&dump);
    }

    // Two groups of three boxes, with a dash between them.
    uint32_t children = 0;
    for (PrLayoutNode n = prLayoutNodeFirstChild(f.tree, code); n != kPrLayoutNodeNone;
            n = prLayoutNodeNextSibling(f.tree, n))
        ++children;
    CHECK(children == 4);

    // Backspace empties the last box.
    f.key(PrAppKey_Backspace);
    f.frame();
    f.frame();
    CHECK(prRawStringView(&text) == "12345");
    prRawStringReset(&text);
}

TEST_CASE("resizable panes give room across a handle that the pointer drags or the keys move") {
    FormaFixture f;
    float sizes[3] = {25, 50, 25};
    bool rtl = false;
    PrLayoutNode panes = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        UiElement box = UiBuilder(b).div(page).w(800).h(200);
        if (rtl)
            box.rtl();
        static const PrStringView kNames[] = {"Files", "Editor", "Outline"};
        panes = prFormaResizable(b, box.node(), {.count = 3, .sizes = sizes, .names = kNames});
        UiBuilder(b).div(prFormaResizablePane(b, panes, 2)).text("Last");
    };
    f.frame();
    f.frame();
    PrLayoutNode first = prLayoutNodeFirstChild(f.tree, panes);
    PrLayoutNode handle = prLayoutNodeNextSibling(f.tree, first);
    CHECK(f.bounds(first).right - f.bounds(first).left == doctest::Approx(199.5f).epsilon(0.01));
    {
        Declared declared(f);
        PrSemanticNodeDesc separator = declared(handle);
        CHECK(separator.role == PrSemanticRole_Separator);
        CHECK((separator.states & PrSemanticStateFlag_Vertical) != 0);
        CHECK(separator.range.now == 25);
        CHECK(separator.range.max == 65);
        CHECK(separator.controls == prUiSemanticId(f.ui, first));
        // The handle takes the name of the pane that it controls.
        CHECK(separator.name == "Files");
        CHECK(declared(first).role == PrSemanticRole_Group);
        CHECK(declared(first).name == "Files");
    }

    // A drag of 80 px of the 800 moves 10 percent from the pane after the handle to the pane before it.
    PrRect r = f.bounds(handle);
    float x = (r.left + r.right) / 2;
    float y = (r.top + r.bottom) / 2;
    f.down(x, y);
    f.frame();
    f.move(x + 80, y);
    f.frame();
    f.up(x + 80, y);
    f.frame();
    CHECK(sizes[0] == doctest::Approx(35));
    CHECK(sizes[1] == doctest::Approx(40));
    CHECK(sizes[2] == 25);

    // The arrows move it by 5 percent, and End and Home as far as the smallest share allows.
    prUiSetFocus(f.ui, handle);
    f.frame();
    f.key(PrAppKey_Left);
    f.frame();
    CHECK(sizes[0] == doctest::Approx(30));
    f.key(PrAppKey_End);
    f.frame();
    CHECK(sizes[1] == doctest::Approx(10));
    f.key(PrAppKey_Home);
    f.frame();
    CHECK(sizes[0] == doctest::Approx(10));
    REQUIRE(prUiSemanticAct(f.ui, prUiSemanticId(f.ui, handle), PrSemanticActionFlag_Increment, ""));
    f.frame();
    CHECK(sizes[0] == doctest::Approx(15));

    // Right to left, the pane before the handle is on the right, and Left gives it room.
    rtl = true;
    f.frame();
    f.key(PrAppKey_Left);
    f.frame();
    CHECK(sizes[0] == doctest::Approx(20));
    REQUIRE(prUiSemanticAct(f.ui, prUiSemanticId(f.ui, handle), PrSemanticActionFlag_Increment, ""));
    f.frame();
    CHECK(sizes[0] == doctest::Approx(25));

    // Escape during a drag puts the panes back.
    r = f.bounds(handle);
    x = (r.left + r.right) / 2;
    f.down(x, y);
    f.frame();
    f.move(x - 80, y);
    f.frame();
    CHECK(sizes[0] == doctest::Approx(35));
    f.key(PrAppKey_Escape);
    f.frame();
    CHECK(sizes[0] == doctest::Approx(25));
    f.up(x - 80, y);
    f.frame();
}

TEST_CASE("a menubar opens its titles' menus, and moves between them by the arrows and the pointer") {
    FormaFixture f;
    static const PrStringView kTitles[] = {"File", "Edit", "View"};
    PrLayoutNode bar = kPrLayoutNodeNone;
    PrLayoutNode titles[3] = {};
    PrLayoutNode menus[3] = {};
    PrLayoutNode firsts[3] = {};
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        bar = prFormaMenubar(b, page, {.name = "Main"});
        for (uint32_t i = 0; i < 3; ++i) {
            menus[i] = prFormaMenubarMenu(b, bar, {.key = i + 1, .label = kTitles[i]});
            firsts[i] = kPrLayoutNodeNone;
            if (menus[i] == kPrLayoutNodeNone)
                continue;
            firsts[i] = prFormaMenuItem(b, menus[i], {.key = 1, .label = "New"});
            prFormaMenuItem(b, menus[i], {.key = 2, .label = "Open"});
        }
    };
    f.frame();
    f.frame();
    for (uint32_t i = 0; i < 3; ++i)
        titles[i] = [&] {
            PrLayoutNode n = prLayoutNodeFirstChild(f.tree, bar);
            for (uint32_t k = 0; k < i; ++k)
                n = prLayoutNodeNextSibling(f.tree, n);
            return n;
        }();
    {
        Declared declared(f);
        CHECK(declared(bar).role == PrSemanticRole_Menubar);
        CHECK(declared(titles[1]).role == PrSemanticRole_MenuItem);
        CHECK(declared(titles[1]).popup == PrSemanticPopup_Menu);
    }

    // Tab reaches the first title, and Right moves focus to the next while no menu is open.
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == titles[0]);
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(prUiFocus(f.ui) == titles[1]);
    CHECK(menus[1] == kPrLayoutNodeNone);

    // Down opens the menu with focus on its first item, and Right and Left move to the menus beside it, wrapping.
    f.key(PrAppKey_Down);
    f.frame();
    REQUIRE(menus[1] != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == firsts[1]);
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(menus[1] == kPrLayoutNodeNone);
    REQUIRE(menus[2] != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == firsts[2]);
    f.key(PrAppKey_Right);
    f.frame();
    REQUIRE(menus[0] != kPrLayoutNodeNone);
    CHECK(menus[2] == kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == firsts[0]);

    // The pointer on another title opens its menu instead, from the round that it enters, so that no round shows the
    // menu that it left.
    PrRect r = f.bounds(titles[1]);
    f.move((r.left + r.right) / 2, (r.top + r.bottom) / 2);
    bool left = false;
    f.content = [&, inner = f.content](PrUiBuilder* b, PrLayoutNode page) {
        inner(b, page);
        left = left || menus[0] != kPrLayoutNodeNone;
    };
    f.frame();
    CHECK_FALSE(left);
    CHECK(menus[0] == kPrLayoutNodeNone);
    REQUIRE(menus[1] != kPrLayoutNodeNone);

    // Escape closes it.
    f.key(PrAppKey_Escape);
    f.frame();
    CHECK(menus[1] == kPrLayoutNodeNone);
}

TEST_CASE("a navigation menu's panels open as the pointer rests on their triggers, and by the keys with focus in them") {
    FormaFixture f;
    PrLayoutNode nav = kPrLayoutNodeNone;
    PrLayoutNode home = kPrLayoutNodeNone;
    PrLayoutNode docs = kPrLayoutNodeNone;
    PrLayoutNode parts = kPrLayoutNodeNone;
    PrLayoutNode panels[2] = {};
    PrLayoutNode first = kPrLayoutNodeNone;
    int went = 0;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        nav = prFormaNavigationMenu(b, page, {.name = "Main"});
        home = prFormaNavigationLink(b, nav, {.key = 1, .label = "Home", .current = true});
        panels[0] = prFormaNavigationTrigger(b, nav, {.key = 2, .label = "Docs", .width = 300});
        first = kPrLayoutNodeNone;
        if (panels[0] != kPrLayoutNodeNone) {
            first = prFormaNavigationItem(b, panels[0], {.key = 1, .title = "Introduction"});
            if (prFormaActivated(b, first))
                went = 1;
            prFormaNavigationItem(b, panels[0], {.key = 2, .title = "Installation"});
        }
        panels[1] = prFormaNavigationTrigger(b, nav, {.key = 3, .label = "Components", .width = 300});
        if (panels[1] != kPrLayoutNodeNone)
            prFormaNavigationItem(b, panels[1], {.key = 1, .title = "Button"});
    };
    f.frame();
    f.frame();
    docs = prLayoutNodeNextSibling(f.tree, home);
    parts = prLayoutNodeNextSibling(f.tree, docs);
    {
        Declared declared(f);
        CHECK(declared(nav).role == PrSemanticRole_Navigation);
        CHECK(declared(home).role == PrSemanticRole_Link);
        CHECK(declared(home).current == PrSemanticCurrent_Page);
        CHECK(declared(docs).name == "Docs");
        CHECK((declared(docs).states & PrSemanticStateFlag_Expandable) != 0);
    }

    // Each link and trigger is a stop of Tab.
    prUiSetFocus(f.ui, home);
    f.frame();
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == docs);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == parts);
    prUiSetFocus(f.ui, kPrLayoutNodeNone);
    f.frame();

    // The pointer resting on a trigger opens its panel, without moving focus.
    PrRect r = f.bounds(docs);
    f.move((r.left + r.right) / 2, (r.top + r.bottom) / 2);
    f.frame();
    CHECK(panels[0] == kPrLayoutNodeNone);
    f.frame(250);
    f.frame();
    REQUIRE(panels[0] != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) != first);
    CHECK((Declared(f)(docs).states & PrSemanticStateFlag_Expanded) != 0);

    // On another trigger, the pointer opens that one's panel instead, in the round that it enters.
    r = f.bounds(parts);
    f.move((r.left + r.right) / 2, (r.top + r.bottom) / 2);
    CHECK(f.frame() == 1);
    CHECK(panels[0] == kPrLayoutNodeNone);
    REQUIRE(panels[1] != kPrLayoutNodeNone);

    // Away from the trigger and the panel, the panel lingers, then closes.
    f.move(790, 590);
    f.frame();
    CHECK(panels[1] != kPrLayoutNodeNone);
    f.frame(400);
    f.frame();
    CHECK(panels[1] == kPrLayoutNodeNone);

    // Enter opens a panel with focus on its first place, Escape gives focus back, and going to a place closes it.
    prUiSetFocus(f.ui, docs);
    f.frame();
    f.key(PrAppKey_Enter);
    f.frame();
    f.frame();
    REQUIRE(panels[0] != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == first);
    f.key(PrAppKey_Escape);
    f.frame();
    CHECK(panels[0] == kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == docs);
    f.key(PrAppKey_Down);
    f.frame();
    f.frame();
    REQUIRE(first != kPrLayoutNodeNone);
    f.key(PrAppKey_Enter);
    f.frame();
    f.frame();
    CHECK(went == 1);
    CHECK(panels[0] == kPrLayoutNodeNone);
}

TEST_CASE("a carousel moves by its buttons, the arrows and a drag, and settles on a slide") {
    FormaFixture f;
    uint32_t index = 0;
    bool loop = false;
    PrLayoutNode carousel = kPrLayoutNodeNone;
    PrLayoutNode slides[5] = {};
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        PrLayoutNode box = UiBuilder(b).div(page).w(500).node();
        carousel = prFormaCarousel(b, box, {.count = 5, .index = &index, .name = "Photos", .loop = loop, .dots = true});
        for (uint32_t i = 0; i < 5; ++i) {
            slides[i] = prFormaCarouselSlide(b, carousel, i);
            UiBuilder(b).div(slides[i]).h(120);
        }
    };
    f.frame();
    f.frame();
    PrLayoutNode row = prLayoutNodeFirstChild(f.tree, carousel);
    PrLayoutNode previous = prLayoutNodeFirstChild(f.tree, row);
    PrLayoutNode viewport = prLayoutNodeNextSibling(f.tree, previous);
    PrLayoutNode next = prLayoutNodeNextSibling(f.tree, viewport);
    PrRect view = f.bounds(viewport);
    float width = view.right - view.left;
    {
        Declared declared(f);
        CHECK(declared(carousel).name == "Photos");
        CHECK(declared(slides[1]).name == "2 of 5");
        CHECK(declared(previous).name == "Previous slide");
        CHECK((declared(previous).states & PrSemanticStateFlag_Disabled) != 0);
    }
    CHECK(f.bounds(slides[0]).right - f.bounds(slides[0]).left == doctest::Approx(width));

    // The next button moves by a slide, and the arrows that reach the carousel from it move along it.
    f.click(next);
    CHECK(index == 1);
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(index == 2);
    f.key(PrAppKey_Left);
    f.frame();
    CHECK(index == 1);

    // A drag past a short throw settles on the next slide, and a shorter one that rests before it lets go back where it
    // was.
    float x = (view.left + view.right) / 2;
    float y = (view.top + view.bottom) / 2;
    f.down(x, y);
    f.frame();
    f.move(x - width * 0.3f, y);
    f.frame();
    f.up(x - width * 0.3f, y);
    f.frame();
    CHECK(index == 2);
    f.down(x, y);
    f.frame();
    f.move(x + width * 0.1f, y);
    f.frame(200);
    f.up(x + width * 0.1f, y);
    f.frame();
    CHECK(index == 2);
    // A flick as short goes on to the next slide.
    f.down(x, y);
    f.frame();
    f.move(x + width * 0.1f, y);
    f.up(x + width * 0.1f, y);
    f.frame();
    CHECK(index == 1);

    // At the last slide, the next button is disabled, unless the carousel loops.
    index = 4;
    f.frame();
    CHECK((Declared(f)(next).states & PrSemanticStateFlag_Disabled) != 0);
    loop = true;
    f.frame();
    f.click(next);
    CHECK(index == 0);
}

TEST_CASE("a chart names its categories by their values, and shows one's values as the pointer or the keys reach it") {
    FormaFixture f;
    static const PrStringView kMonths[] = {"Jan", "Feb", "Mar", "Apr"};
    static const double kDesktop[] = {186, 305, 237, 73};
    static const double kMobile[] = {80, 200, 120, 190};
    const PrFormaChartSeries series[] = {
        {.label = "Desktop", .values = kDesktop, .color = 0},
        {.label = "Mobile", .values = kMobile, .color = 1},
    };
    PrFormaChartKind kind = PrFormaChartKind_Bar;
    PrLayoutNode chart = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        PrFormaChart desc{
            .kind = kind,
            .name = "Visitors",
            .categories = kMonths,
            .categoryCount = 4,
            .series = series,
            .seriesCount = 2,
            .height = 200,
        };
        chart = prFormaChart(b, UiBuilder(b).div(page).w(600).node(), desc);
    };
    f.frame();
    f.frame();
    PrLayoutNode column = prLayoutNodeNextSibling(f.tree, prLayoutNodeFirstChild(f.tree, prLayoutNodeFirstChild(f.tree, chart)));
    PrLayoutNode plot = prLayoutNodeFirstChild(f.tree, column);
    PrLayoutNode bands = prLayoutNodeFirstChild(f.tree, plot);
    PrLayoutNode jan = prLayoutNodeFirstChild(f.tree, bands);
    PrLayoutNode feb = prLayoutNodeNextSibling(f.tree, jan);
    PrLayoutNode drawing = prLayoutNodeNextSibling(f.tree, bands);
    {
        Declared declared(f);
        CHECK(declared(plot).role == PrSemanticRole_List);
        CHECK(declared(plot).name == "Visitors");
        CHECK(declared(jan).role == PrSemanticRole_ListItem);
        CHECK(declared(feb).name == "Feb: Desktop 305, Mobile 200");
    }
    // The drawing holds the plot's marks, drawn at the plot's laid out width, and a frame with nothing new keeps it.
    PrLayoutContent drawn = prLayoutNodeContent(f.tree, drawing);
    REQUIRE(drawn.kind == PrLayoutContentKind_Picture);
    PrRect marks = prDrawPictureFacts(drawn.picture).bounds;
    CHECK(marks.right - marks.left > 500);
    f.frame();
    CHECK(prLayoutNodeContent(f.tree, drawing).picture == drawn.picture);

    // The keys move along the categories while the plot has focus, each the active one in turn.
    f.key(PrAppKey_Tab);
    f.frame();
    REQUIRE(prUiFocus(f.ui) == plot);
    f.frame();
    CHECK(Declared(f)(plot).activeDescendant == prUiSemanticId(f.ui, jan));
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(Declared(f)(plot).activeDescendant == prUiSemanticId(f.ui, feb));
    f.key(PrAppKey_End);
    f.frame();
    CHECK(Declared(f)(plot).activeDescendant == prUiSemanticId(f.ui, prLayoutNodeLastChild(f.tree, bands)));

    // The pointer on a band makes its category the active one, for a line too.
    kind = PrFormaChartKind_Line;
    PrRect r = f.bounds(jan);
    f.move((r.left + r.right) / 2, (r.top + r.bottom) / 2);
    f.frame();
    f.frame();
    CHECK(Declared(f)(plot).activeDescendant == prUiSemanticId(f.ui, jan));
}

TEST_CASE("a command menu filters its items as the user types, and Enter runs the active one, with focus in the search") {
    for (uint32_t mode = 0; mode < 2; ++mode) {
        bool virtualized = mode == 1;
        CAPTURE(virtualized);
        FormaFixture f;
        static const PrStringView kCommands[] = {"Open file", "Open folder", "Save", "Settings"};
        PrRawString text = prRawStringEmpty();
        PrLayoutNode list = kPrLayoutNodeNone;
        PrLayoutNode search = kPrLayoutNodeNone;
        PrLayoutNode items[4] = {};
        int ran = -1;
        f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
            PrFormaTextChange change{};
            PrFormaCommand command{.text = prRawStringView(&text), .name = "Commands", .virtualized = virtualized};
            list = prFormaCommand(b, page, command, &change);
            if (change.changed)
                prRawStringReplace(&text, change.text);
            // A list that virtualizes has no groups.
            PrLayoutNode files = virtualized ? list : prFormaCommandGroup(b, list, "Files");
            uint32_t matches[4] = {};
            uint32_t count = 0;
            for (uint32_t i = 0; i < 4; ++i) {
                items[i] = kPrLayoutNodeNone;
                if (prAsciiContainsFold(kCommands[i], prRawStringView(&text)))
                    matches[count++] = i;
            }
            f.eachRow(b, list, virtualized, count, [&](uint32_t at) {
                uint32_t i = matches[at];
                PrFormaCommandItem item{.key = i + 1, .index = at, .label = kCommands[i]};
                items[i] = prFormaCommandItem(b, i < 2 ? files : list, item);
                if (prFormaActivated(b, items[i]))
                    ran = int(i);
            });
        };
        f.frame();
        f.key(PrAppKey_Tab);
        f.frame();
        search = prUiFocus(f.ui);
        {
            Declared declared(f);
            CHECK(declared(search).role == PrSemanticRole_Combobox);
            CHECK(declared(search).name == "Commands");
            CHECK(declared(search).controls == prUiSemanticId(f.ui, list));
            CHECK(declared(search).activeDescendant == prUiSemanticId(f.ui, items[0]));
            CHECK(declared(list).role == PrSemanticRole_Listbox);
            if (!virtualized) {
                CHECK(declared(prLayoutNodeParent(f.tree, items[0])).role == PrSemanticRole_Group);
                CHECK(declared(prLayoutNodeParent(f.tree, items[0])).name == "Files");
            }
        }

        // Down steps into the next group and wraps back to the first item.
        f.key(PrAppKey_Down);
        f.frame();
        CHECK(Declared(f)(search).activeDescendant == prUiSemanticId(f.ui, items[1]));
        f.key(PrAppKey_Down);
        f.key(PrAppKey_Down);
        f.key(PrAppKey_Down);
        f.frame();
        CHECK(Declared(f)(search).activeDescendant == prUiSemanticId(f.ui, items[0]));
        f.key(PrAppKey_Up);
        f.frame();
        CHECK(Declared(f)(search).activeDescendant == prUiSemanticId(f.ui, items[3]));

        // Typing makes the first match active, and Enter runs it.
        f.text("set");
        f.frame();
        f.frame();
        CHECK(items[0] == kPrLayoutNodeNone);
        CHECK(Declared(f)(search).activeDescendant == prUiSemanticId(f.ui, items[3]));
        f.key(PrAppKey_Enter);
        f.frame();
        f.frame();
        CHECK(ran == 3);
        CHECK(prUiFocus(f.ui) == search);

        // A press on an item runs it and leaves focus in the search.
        prRawStringReplace(&text, "");
        f.frame();
        f.frame();
        f.click(items[2]);
        CHECK(ran == 2);
        CHECK(prUiFocus(f.ui) == search);
        prRawStringReset(&text);
    }
}

TEST_CASE("a command menu and a combobox whose lists virtualize step and wrap to options that they have not created, "
        "past those that are disabled") {
    for (uint32_t mode = 0; mode < 2; ++mode) {
        bool combobox = mode == 1;
        CAPTURE(combobox);
        FormaFixture f;
        constexpr uint32_t kCount = 10000;
        PrRawString text = prRawStringEmpty();
        PrLayoutNode field = kPrLayoutNodeNone;
        PrLayoutNode list = kPrLayoutNodeNone;
        Array<PrLayoutNode> options;
        uint32_t chosen = kPrUiVirtualListNone;
        f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
            PrLayoutNode place = UiBuilder(b).div(page, 1).w(300).node();
            PrFormaTextChange change{};
            PrStringView typed = prRawStringView(&text);
            if (combobox) {
                list = prFormaCombobox(b, place, {.text = typed, .name = "Options", .virtualized = true}, &change);
                field = prLayoutNodeFirstChild(f.tree, place);
            } else {
                list = prFormaCommand(b, place, {.text = typed, .name = "Options", .virtualized = true}, &change);
            }
            if (change.changed)
                prRawStringReplace(&text, change.text);
            options.clear();
            options.resize(kCount);
            if (list == kPrLayoutNodeNone)
                return;
            f.eachRow(b, list, true, kCount, [&](uint32_t i) {
                String label = format("Option {}", i);
                bool off = i == 1 || i == 2 || i >= kCount - 3;
                if (combobox)
                    options[i] = prFormaComboboxOption(b, list, {.key = i + 1, .index = i, .label = label, .disabled = off});
                else
                    options[i] = prFormaCommandItem(b, list, {.key = i + 1, .index = i, .label = label, .disabled = off});
                if (prFormaActivated(b, options[i]))
                    chosen = i;
            });
        };
        f.frame();
        f.key(PrAppKey_Tab);
        f.frame();
        field = prUiFocus(f.ui);
        // A combobox opens with its first option active on Down, and a command menu has its first item active.
        if (combobox) {
            f.key(PrAppKey_Down);
            f.frame();
        }
        REQUIRE(list != kPrLayoutNodeNone);
        REQUIRE(options[0] != kPrLayoutNodeNone);
        CHECK(Declared(f)(field).activeDescendant == prUiSemanticId(f.ui, options[0]));
        // Up wraps to the last option that is not disabled, which the list scrolls to and creates.
        f.key(PrAppKey_Up);
        f.frame();
        REQUIRE(options[kCount - 4] != kPrLayoutNodeNone);
        CHECK(options[0] == kPrLayoutNodeNone);
        CHECK(Declared(f)(field).activeDescendant == prUiSemanticId(f.ui, options[kCount - 4]));
        CHECK(prUiFocus(f.ui) == field);
        f.key(PrAppKey_Up);
        f.frame();
        CHECK(Declared(f)(field).activeDescendant == prUiSemanticId(f.ui, options[kCount - 5]));
        // Down wraps back to the first, past the disabled options at the end.
        f.key(PrAppKey_Down);
        f.key(PrAppKey_Down);
        f.frame();
        REQUIRE(options[0] != kPrLayoutNodeNone);
        CHECK(Declared(f)(field).activeDescendant == prUiSemanticId(f.ui, options[0]));
        // The keys pass over the disabled options after the first, either way.
        f.key(PrAppKey_Down);
        f.frame();
        CHECK(Declared(f)(field).activeDescendant == prUiSemanticId(f.ui, options[3]));
        f.key(PrAppKey_Up);
        f.frame();
        CHECK(Declared(f)(field).activeDescendant == prUiSemanticId(f.ui, options[0]));
        // Scrolled away from the active option, as by the scrollbar, Enter scrolls back to it, and chooses it.
        prLayoutNodeSetScroll(f.tree, list, prLayoutScrollVecFromPx(PrDVec2{0, 50000}));
        f.frame();
        CHECK(options[0] == kPrLayoutNodeNone);
        f.key(PrAppKey_Enter);
        f.frame();
        f.frame();
        CHECK(chosen == 0);
        CHECK(prUiFocus(f.ui) == field);
        prRawStringReset(&text);
    }
}

TEST_CASE("forma command popover opens from its trigger with the search in focus, and closes on a choice") {
    FormaFixture f;
    bool open = false;
    uint32_t chosen = 0;
    PrLayoutNode trigger = kPrLayoutNodeNone;
    PrLayoutNode list = kPrLayoutNodeNone;
    PrLayoutNode item = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        trigger = prFormaButton(b, page, {.label = "main"}, {});
        list = prFormaCommandPopover(b, trigger, {.open = &open, .command = {.name = "Branches"}}, nullptr);
        item = kPrLayoutNodeNone;
        if (list == kPrLayoutNodeNone)
            return;
        item = prFormaCommandItem(b, list, {
            .key = 1,
            .label = "topic",
            .detail = "2 days ago",
            .dot = true,
            .badge = "3",
            .description = "3 commits, changed",
        });
        if (prFormaActivated(b, item))
            ++chosen;
    };
    f.frame();
    CHECK(list == kPrLayoutNodeNone);
    f.click(trigger);
    f.frame();
    REQUIRE(list != kPrLayoutNodeNone);
    CHECK(Declared(f)(prUiFocus(f.ui)).role == PrSemanticRole_Combobox);
    CHECK(Declared(f)(item).description == "2 days ago, 3 commits, changed");
    f.key(PrAppKey_Enter);
    f.frame();
    f.frame();
    CHECK(chosen == 1);
    CHECK_FALSE(open);
    CHECK(prUiFocus(f.ui) == trigger);
    // Escape closes it without a choice.
    f.click(trigger);
    f.frame();
    CHECK(open);
    f.key(PrAppKey_Escape);
    f.frame();
    f.frame();
    CHECK_FALSE(open);
    CHECK(chosen == 1);
}

TEST_CASE("a command palette opens with focus in its search, and closes as it runs an item, giving focus back") {
    FormaFixture f;
    bool open = false;
    PrLayoutNode opener = kPrLayoutNodeNone;
    PrLayoutNode list = kPrLayoutNodeNone;
    PrLayoutNode item = kPrLayoutNodeNone;
    bool ran = false;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        opener = prFormaButton(b, page, {.label = "Commands"}, {});
        if (prFormaActivated(b, opener))
            open = true;
        list = prFormaCommandDialog(b, page, {.open = &open, .command = {.name = "Commands"}}, nullptr);
        item = kPrLayoutNodeNone;
        if (list == kPrLayoutNodeNone)
            return;
        item = prFormaCommandItem(b, list, {.label = "Toggle theme"});
        ran = prFormaActivated(b, item) || ran;
    };
    f.frame();
    f.click(opener);
    REQUIRE(list != kPrLayoutNodeNone);
    PrLayoutNode search = prUiFocus(f.ui);
    {
        Declared declared(f);
        CHECK(declared(search).role == PrSemanticRole_Combobox);
        CHECK(declared(search).activeDescendant == prUiSemanticId(f.ui, item));
    }
    f.key(PrAppKey_Enter);
    f.frame();
    f.frame();
    CHECK(ran);
    CHECK(list == kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == opener);
}

TEST_CASE("a registry's menu items show its commands' titles, chords and states, and run them as they close the menu") {
    FormaFixture f;
    Commands c;
    PrLayoutNode trigger = kPrLayoutNodeNone;
    PrLayoutNode menu = kPrLayoutNodeNone;
    PrLayoutNode items[5] = {};
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        prFormaProvideRegistry(b, page, c.registry, c.keymap);
        trigger = prFormaButton(b, page, {.label = "Edit"}, {});
        menu = prFormaMenu(b, trigger, {.name = "Edit"});
        for (PrLayoutNode& item : items)
            item = kPrLayoutNodeNone;
        if (menu == kPrLayoutNodeNone)
            return;
        items[0] = prFormaRegistryMenuItem(b, menu, {.key = 1, .command = "edit.copy"});
        items[1] = prFormaRegistryMenuItem(b, menu, {.key = 2, .command = "edit.paste"});
        items[2] = prFormaRegistryMenuItem(b, menu, {.key = 3, .command = "view.wrap"});
        items[3] = prFormaRegistryMenuItem(b, menu, {.key = 4, .command = "file.rename"});
        items[4] = prFormaRegistryMenuItem(b, menu, {.key = 5, .command = "file.missing"});
    };
    f.frame();
    f.click(trigger);
    REQUIRE(menu != kPrLayoutNodeNone);
    CHECK(items[4] == kPrLayoutNodeNone);
    {
        Declared declared(f);
        CHECK(declared(items[0]).role == PrSemanticRole_MenuItem);
        CHECK(declared(items[0]).name == "Copy");
        CHECK((declared(items[1]).states & PrSemanticStateFlag_Disabled) != 0);
        CHECK(declared(items[2]).role == PrSemanticRole_MenuItemCheckbox);
        CHECK((declared(items[2]).states & PrSemanticStateFlag_Checked) == 0);
        CHECK((declared(items[3]).states & PrSemanticStateFlag_Disabled) != 0);
    }
    PrLayoutNode shortcut = prLayoutNodeFirstChild(f.tree, prLayoutNodeLastChild(f.tree, items[0]));
    CHECK(prLayoutNodeText(f.tree, shortcut) == Commands::shortcut("Cmd C"));

    // A checkable command runs as the item flips, and the item shows the state that the run left.
    f.click(items[2]);
    CHECK(c.runs == Array<String>({"view.wrap"}));
    CHECK(c.wrap);
    CHECK(menu == kPrLayoutNodeNone);
    f.click(trigger);
    REQUIRE(menu != kPrLayoutNodeNone);
    {
        Declared declared(f);
        CHECK((declared(items[2]).states & PrSemanticStateFlag_Checked) != 0);
    }
    f.click(items[1]);
    CHECK(c.runs.count() == 1);
    f.click(items[0]);
    CHECK(c.runs == Array<String>({"view.wrap", "edit.copy"}));
    CHECK(menu == kPrLayoutNodeNone);
}

TEST_CASE("a registry's buttons and toggles run its commands, and show their titles and chords in their tooltips") {
    FormaFixture f;
    Commands c;
    PrLayoutNode copy = kPrLayoutNodeNone;
    PrLayoutNode wrap = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        prFormaProvideRegistry(b, page, c.registry, c.keymap);
        copy = prFormaRegistryButton(b, page, {.command = "edit.copy", .icon = PrIconKind_Copy, .iconOnly = true}, {});
        wrap = prFormaRegistryToggle(b, page, {.command = "view.wrap"}, {});
    };
    f.frame();
    {
        Declared declared(f);
        CHECK(declared(copy).name == "Copy");
        CHECK(declared(copy).description == "Copy");
        CHECK((declared(wrap).states & PrSemanticStateFlag_Pressed) == 0);
    }
    f.click(copy);
    f.click(wrap);
    CHECK(c.runs == Array<String>({"edit.copy", "view.wrap"}));
    {
        Declared declared(f);
        CHECK((declared(wrap).states & PrSemanticStateFlag_Pressed) != 0);
    }
}

TEST_CASE("a registry's entry points say their labels in place of their commands' titles, which tooltips still give") {
    FormaFixture f;
    Commands c;
    PrLayoutNode trigger = kPrLayoutNodeNone;
    PrLayoutNode menu = kPrLayoutNodeNone;
    PrLayoutNode items[2] = {};
    PrLayoutNode copy = kPrLayoutNodeNone;
    PrLayoutNode wrap = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        prFormaProvideRegistry(b, page, c.registry, c.keymap);
        copy = prFormaRegistryButton(b, page, {.command = "edit.copy", .label = "Copy Path"}, {});
        wrap = prFormaRegistryToggle(b, page, {.command = "view.wrap", .label = "Wrap"}, {});
        trigger = prFormaButton(b, page, {.label = "Edit"}, {});
        menu = prFormaMenu(b, trigger, {.name = "Edit"});
        items[0] = items[1] = kPrLayoutNodeNone;
        if (menu == kPrLayoutNodeNone)
            return;
        items[0] = prFormaRegistryMenuItem(b, menu, {.key = 1, .command = "edit.copy", .label = "Copy Path"});
        items[1] = prFormaRegistryMenuItem(b, menu, {.key = 2, .command = "view.wrap", .label = "Wrap"});
    };
    f.frame();
    f.click(trigger);
    REQUIRE(menu != kPrLayoutNodeNone);
    Declared declared(f);
    CHECK(declared(copy).name == "Copy Path");
    CHECK(declared(copy).description == "Copy");
    CHECK(declared(wrap).name == "Wrap");
    CHECK(declared(wrap).description == "Word Wrap");
    CHECK(declared(items[0]).name == "Copy Path");
    CHECK(declared(items[1]).name == "Wrap");
}

TEST_CASE("a registry's palette groups the commands that match its text by category, and runs the one chosen") {
    FormaFixture f;
    Commands c;
    bool open = true;
    String text;
    PrLayoutNode list = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        prFormaProvideRegistry(b, page, c.registry, c.keymap);
        PrFormaTextChange change{};
        PrFormaRegistryPalette palette{.open = &open, .text = text, .name = "Commands", .empty = "No commands"};
        list = prFormaRegistryPalette(b, page, palette, &change);
        if (change.changed)
            text = change.text;
    };
    f.frame();
    REQUIRE(list != kPrLayoutNodeNone);
    {
        Declared declared(f);
        Array<String> groups;
        Array<String> titles;
        Array<String> shortcuts;
        for (PrLayoutNode group = prLayoutNodeFirstChild(f.tree, list); group != kPrLayoutNodeNone;
                group = prLayoutNodeNextSibling(f.tree, group)) {
            groups.push(declared(group).name);
            for (PrLayoutNode item = prLayoutNodeFirstChild(f.tree, group); item != kPrLayoutNodeNone;
                    item = prLayoutNodeNextSibling(f.tree, item)) {
                if (declared(item).role != PrSemanticRole_Option)
                    continue;
                titles.push(declared(item).name);
                shortcuts.push(declared(item).description);
            }
        }
        CHECK(groups == Array<String>({"Edit", "View", "File"}));
        CHECK(titles == Array<String>({"Copy", "Paste", "Word Wrap", "Delete"}));
        CHECK(shortcuts == Array<String>({Commands::shortcut("Cmd C"), "", Commands::shortcut("Alt Z"), ""}));
    }

    // The text filters the commands, and Enter runs the active one and closes the palette.
    f.text("zz");
    f.frame();
    CHECK(prLayoutNodeFirstChild(f.tree, list) != kPrLayoutNodeNone);
    f.key(PrAppKey_Backspace);
    f.key(PrAppKey_Backspace);
    f.text("wrap");
    f.frame();
    f.key(PrAppKey_Enter);
    f.frame();
    f.frame();
    CHECK(c.runs == Array<String>({"view.wrap"}));
    CHECK_FALSE(open);
    CHECK(list == kPrLayoutNodeNone);
}

TEST_CASE("a kept build of a registry's entry points builds again as the registry says that its states changed") {
    FormaFixture f;
    Commands c;
    PrLayoutNode root = kPrLayoutNodeNone;
    struct Memo {
        uint32_t unused = 0;
        bool operator==(const Memo&) const = default;
        void build(UiBuilder& ui, UiElement root) const {
            prFormaRegistryButton(ui.handle(), root.node(), {.command = "edit.paste"}, {});
        }
    };
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        prFormaProvideRegistry(b, page, c.registry, c.keymap);
        UiBuilder ui(b);
        root = ui.memo(page, Memo{}).node();
    };
    f.frame();
    auto disabled = [&] {
        Declared declared(f);
        return (declared(prLayoutNodeFirstChild(f.tree, root)).states & PrSemanticStateFlag_Disabled) != 0;
    };
    CHECK(disabled());
    c.pastes = true;
    prCommandRegistryStateChanged(c.registry);
    f.frame();
    CHECK_FALSE(disabled());
}

TEST_CASE("a combobox suggests options as the user types, steps among them by the keys, and keeps focus in its field") {
    for (uint32_t mode = 0; mode < 2; ++mode) {
        bool virtualized = mode == 1;
        CAPTURE(virtualized);
        FormaFixture f;
        static const PrStringView kFruit[] = {"Apple", "Apricot", "Banana", "Cherry"};
        PrRawString text = prRawStringEmpty();
        PrLayoutNode field = kPrLayoutNodeNone;
        PrLayoutNode list = kPrLayoutNodeNone;
        PrLayoutNode options[4] = {};
        PrLayoutNode next = kPrLayoutNodeNone;
        f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
            PrLayoutNode place = prFormaField(b, page, {.label = "Fruit"});
            PrFormaTextChange change{};
            list = prFormaCombobox(b, place, {.text = prRawStringView(&text), .virtualized = virtualized}, &change);
            field = prLayoutNodeFirstChild(f.tree, place);
            if (change.changed)
                prRawStringReplace(&text, change.text);
            next = prFormaButton(b, page, {.label = "Next"}, {});
            for (PrLayoutNode& option : options)
                option = kPrLayoutNodeNone;
            if (list == kPrLayoutNodeNone)
                return;
            // The options are those whose label starts with the text.
            PrStringView typed = prRawStringView(&text);
            uint32_t matches[4] = {};
            uint32_t count = 0;
            for (uint32_t i = 0; i < 4; ++i) {
                if (prStringStartsWith(kFruit[i], typed))
                    matches[count++] = i;
            }
            f.eachRow(b, list, virtualized, count, [&](uint32_t at) {
                uint32_t i = matches[at];
                options[i] = prFormaComboboxOption(b, list, {.key = i + 1, .index = at, .label = kFruit[i]});
                if (prFormaActivated(b, options[i]))
                    prRawStringReplace(&text, kFruit[i]);
            });
            if (options[0] == kPrLayoutNodeNone && options[1] == kPrLayoutNodeNone && options[2] == kPrLayoutNodeNone &&
                    options[3] == kPrLayoutNodeNone)
                prFormaComboboxEmpty(b, list, "No fruit");
        };
        f.frame();
        f.key(PrAppKey_Tab);
        f.frame();
        REQUIRE(prUiFocus(f.ui) == field);
        CHECK(list == kPrLayoutNodeNone);

        // A click in the field opens the list of every option, and Escape closes it.
        f.click(field);
        REQUIRE(list != kPrLayoutNodeNone);
        CHECK(options[3] != kPrLayoutNodeNone);
        CHECK(Declared(f)(field).activeDescendant == 0);
        f.key(PrAppKey_Escape);
        f.frame();
        CHECK(list == kPrLayoutNodeNone);

        // The chevron at the field's end opens the list and closes it, and focus stays in the field.
        PrRect r = f.bounds(field);
        f.press(r.right - 10, (r.top + r.bottom) / 2);
        f.frame();
        CHECK(list != kPrLayoutNodeNone);
        CHECK(prUiFocus(f.ui) == field);
        f.press(r.right - 10, (r.top + r.bottom) / 2);
        f.frame();
        CHECK(list == kPrLayoutNodeNone);
        CHECK(prUiFocus(f.ui) == field);

        // Typing opens the list of what matches, with its first option active, and focus stays in the field.
        f.text("Ap");
        f.frame();
        f.frame();
        REQUIRE(list != kPrLayoutNodeNone);
        CHECK(options[0] != kPrLayoutNodeNone);
        CHECK(options[2] == kPrLayoutNodeNone);
        CHECK(prUiFocus(f.ui) == field);
        {
            Declared declared(f);
            PrSemanticNodeDesc combobox = declared(field);
            CHECK(combobox.role == PrSemanticRole_Combobox);
            CHECK(combobox.name == "Fruit");
            CHECK(combobox.value == "Ap");
            CHECK((combobox.states & PrSemanticStateFlag_Expanded) != 0);
            CHECK((combobox.actions & PrSemanticActionFlag_Collapse) != 0);
            CHECK(combobox.controls == prUiSemanticId(f.ui, list));
            CHECK(combobox.activeDescendant == prUiSemanticId(f.ui, options[0]));
            CHECK(declared(list).role == PrSemanticRole_Listbox);
            CHECK(declared(list).name == "Fruit");
            CHECK(declared(options[1]).role == PrSemanticRole_Option);
        }

        // Down and Up step the active option, wrapping, and Enter chooses it, which closes the list.
        f.key(PrAppKey_Down);
        f.frame();
        CHECK(Declared(f)(field).activeDescendant == prUiSemanticId(f.ui, options[1]));
        f.key(PrAppKey_Down);
        f.frame();
        CHECK(Declared(f)(field).activeDescendant == prUiSemanticId(f.ui, options[0]));
        f.key(PrAppKey_Up);
        f.key(PrAppKey_Enter);
        f.frame();
        CHECK(prRawStringView(&text) == "Apricot");
        CHECK(list == kPrLayoutNodeNone);
        CHECK(prUiFocus(f.ui) == field);
        CHECK((Declared(f)(field).states & PrSemanticStateFlag_Expanded) == 0);

        // A press on an option chooses it, and focus stays in the field.
        f.key(PrAppKey_Down, PrAppModifierFlag_Alt);
        f.frame();
        REQUIRE(list != kPrLayoutNodeNone);
        REQUIRE(options[1] != kPrLayoutNodeNone);
        f.click(options[1]);
        f.frame();
        CHECK(list == kPrLayoutNodeNone);
        CHECK(prUiFocus(f.ui) == field);

        // A list of no options says so, and Escape closes it.
        f.text("x");
        f.frame();
        f.frame();
        REQUIRE(list != kPrLayoutNodeNone);
        CHECK(prLayoutNodeFirstChild(f.tree, list) != kPrLayoutNodeNone);
        f.key(PrAppKey_Escape);
        f.frame();
        f.frame();
        CHECK(list == kPrLayoutNodeNone);
        CHECK(prUiFocus(f.ui) == field);

        // Focus leaving the field closes the list.
        f.key(PrAppKey_Down);
        f.frame();
        REQUIRE(list != kPrLayoutNodeNone);
        f.key(PrAppKey_Tab);
        f.frame();
        f.frame();
        CHECK(prUiFocus(f.ui) == next);
        CHECK(list == kPrLayoutNodeNone);
        prRawStringReset(&text);
    }
}

TEST_CASE("a dialog takes the keyboard while it is open, and gives focus back as Escape closes it") {
    FormaFixture f;
    bool open = false;
    bool alert = false;
    PrLayoutNode opener = kPrLayoutNodeNone;
    PrLayoutNode body = kPrLayoutNodeNone;
    PrLayoutNode name = kPrLayoutNodeNone;
    PrLayoutNode save = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        opener = prFormaButton(b, page, {.label = "Rename"}, {});
        if (prFormaActivated(b, opener))
            open = true;
        body = prFormaDialog(b, page, {.open = &open, .trigger = opener, .title = "Rename file", .alert = alert});
        if (body == kPrLayoutNodeNone)
            return;
        name = prFormaTextField(b, body, {.text = "notes.txt"}, nullptr);
        PrLayoutNode footer = prFormaDialogFooter(b, body);
        save = prFormaButton(b, footer, {.label = "Save"}, {.variant = PrFormaButtonVariant_Primary});
        if (prFormaActivated(b, save))
            open = false;
    };
    f.frame();
    // The trigger says that it opens a dialog, which is closed.
    CHECK(Declared(f)(opener).popup == PrSemanticPopup_Dialog);
    CHECK((Declared(f)(opener).states & PrSemanticStateFlag_Expanded) == 0);
    f.click(opener);
    REQUIRE(body != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == name);
    // Tab goes on to the dialog's button and its close button, and wraps within the dialog.
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == save);
    f.key(PrAppKey_Tab);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == name);
    {
        Declared declared(f);
        PrSemanticNodeDesc dialog = declared(prLayoutNodeParent(f.tree, body));
        CHECK(dialog.role == PrSemanticRole_Dialog);
        CHECK(dialog.name == "Rename file");
        CHECK((dialog.states & PrSemanticStateFlag_Modal) != 0);
        // While it is open, its trigger says so, and controls it.
        PrSemanticNodeDesc trigger = declared(opener);
        CHECK((trigger.states & PrSemanticStateFlag_Expanded) != 0);
        CHECK(trigger.controls == prUiSemanticId(f.ui, prLayoutNodeParent(f.tree, body)));
    }
    f.key(PrAppKey_Escape);
    f.frame();
    CHECK(body == kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == opener);

    // A dialog that asks for a decision stays as the user presses beside it.
    alert = true;
    f.key(PrAppKey_Enter);
    f.frame();
    REQUIRE(body != kPrLayoutNodeNone);
    f.press(790, 590);
    f.frame();
    CHECK(body != kPrLayoutNodeNone);
}

TEST_CASE("a sheet is a modal dialog against an edge of the window, which Escape closes, and a drawer drags closed") {
    FormaFixture f;
    bool open = false;
    PrFormaSide side = PrFormaSide_End;
    PrLayoutNode opener = kPrLayoutNodeNone;
    PrLayoutNode body = kPrLayoutNodeNone;
    PrLayoutNode name = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        opener = prFormaButton(b, page, {.label = "Edit profile"}, {});
        if (prFormaActivated(b, opener))
            open = true;
        body = prFormaSheet(b, page, {.open = &open, .title = "Edit profile", .side = side, .size = 300});
        if (body == kPrLayoutNodeNone)
            return;
        name = prFormaTextField(b, body, {.text = "Ada"}, nullptr);
        PrLayoutNode footer = prFormaDialogFooter(b, body);
        prFormaButton(b, footer, {.label = "Save"}, {.variant = PrFormaButtonVariant_Primary});
    };
    f.frame();
    f.click(opener);
    REQUIRE(body != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == name);
    // Once it has slid in, it is against the end of the window, as tall as the window.
    f.frame(1000);
    PrLayoutNode sheet = prLayoutNodeParent(f.tree, body);
    PrRect r = f.bounds(sheet);
    CHECK(r.right == 800.0f);
    CHECK(r.left == 500.0f);
    CHECK(r.top == 0.0f);
    CHECK(r.bottom == 600.0f);
    {
        Declared declared(f);
        CHECK(declared(sheet).role == PrSemanticRole_Dialog);
        CHECK(declared(sheet).name == "Edit profile");
        CHECK((declared(sheet).states & PrSemanticStateFlag_Modal) != 0);
    }
    f.key(PrAppKey_Escape);
    f.frame();
    CHECK(body == kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == opener);

    // By default it is a drawer against the bottom, as wide as the window.
    side = PrFormaSide_Bottom;
    f.key(PrAppKey_Enter);
    f.frame();
    f.frame(1000);
    REQUIRE(body != kPrLayoutNodeNone);
    r = f.bounds(prLayoutNodeParent(f.tree, body));
    CHECK(r.left == 0.0f);
    CHECK(r.right == 800.0f);
    CHECK(r.bottom == 600.0f);

    // A drawer follows a drag down from where no control takes it, and springs back from one that lets go too soon.
    float x = 400;
    float y = r.top + 8;
    f.down(x, y);
    f.frame();
    f.move(x, y + 30);
    f.frame();
    CHECK(f.bounds(prLayoutNodeParent(f.tree, body)).top == doctest::Approx(double(r.top) + 30));
    f.frame(200);
    f.up(x, y + 30);
    f.frame();
    f.frame(1000);
    REQUIRE(body != kPrLayoutNodeNone);
    CHECK(f.bounds(prLayoutNodeParent(f.tree, body)).top == r.top);
    // A drag past a quarter of its height closes it, giving focus back, and so does a flick down as short.
    f.down(x, y);
    f.frame();
    f.move(x, y + 100);
    f.frame();
    f.up(x, y + 100);
    f.frame();
    f.frame();
    CHECK(body == kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == opener);
    f.key(PrAppKey_Enter);
    f.frame();
    f.frame(1000);
    REQUIRE(body != kPrLayoutNodeNone);
    f.down(x, y);
    f.frame();
    f.move(x, y + 30);
    f.up(x, y + 30);
    f.frame();
    f.frame();
    CHECK(body == kPrLayoutNodeNone);
}

TEST_CASE("a dialog opened from a dialog closes alone, by Escape or a press beside it, and gives focus back") {
    FormaFixture f;
    bool open[2] = {};
    PrLayoutNode opener = kPrLayoutNodeNone;
    PrLayoutNode bodies[2] = {};
    PrLayoutNode inner = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        opener = prFormaButton(b, page, {.label = "Settings"}, {});
        if (prFormaActivated(b, opener))
            open[0] = true;
        bodies[0] = prFormaDialog(b, page, {.open = &open[0], .title = "Settings"});
        bodies[1] = kPrLayoutNodeNone;
        if (bodies[0] == kPrLayoutNodeNone)
            return;
        inner = prFormaButton(b, bodies[0], {.label = "Reset"}, {});
        if (prFormaActivated(b, inner))
            open[1] = true;
        bodies[1] = prFormaDialog(b, inner, {.key = 1, .open = &open[1], .title = "Reset settings?", .width = 300});
        if (bodies[1] != kPrLayoutNodeNone)
            prFormaButton(b, bodies[1], {.label = "Reset"}, {});
    };
    f.frame();
    f.click(opener);
    REQUIRE(prUiFocus(f.ui) == inner);
    f.key(PrAppKey_Enter);
    f.frame();
    f.frame(500);
    REQUIRE(bodies[1] != kPrLayoutNodeNone);
    // A press beside the second dialog, on its scrim, closes it, and the first stays.
    f.press(790, 590);
    f.frame();
    f.frame();
    CHECK(bodies[1] == kPrLayoutNodeNone);
    CHECK(bodies[0] != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == inner);
    // Escape closes the second dialog alone, and then the first.
    f.key(PrAppKey_Enter);
    f.frame();
    f.frame();
    REQUIRE(bodies[1] != kPrLayoutNodeNone);
    f.key(PrAppKey_Escape);
    f.frame();
    f.frame();
    CHECK(bodies[1] == kPrLayoutNodeNone);
    CHECK(bodies[0] != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == inner);
    f.key(PrAppKey_Escape);
    f.frame();
    f.frame();
    CHECK(bodies[0] == kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == opener);
}

TEST_CASE("a tooltip describes its anchor, shows while the anchor has visible focus, and Escape hides it") {
    FormaFixture f;
    PrLayoutNode anchor = kPrLayoutNodeNone;
    PrLayoutNode tip = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        anchor = prFormaButton(b, page, {.label = "Save"}, {});
        tip = prFormaTooltip(b, anchor, {.text = "Writes the file"});
    };
    f.frame();
    CHECK(tip == kPrLayoutNodeNone);
    {
        Declared declared(f);
        CHECK(declared(anchor).description == "Writes the file");
    }
    f.key(PrAppKey_Tab);
    f.frame();
    REQUIRE(prUiFocus(f.ui) == anchor);
    CHECK(tip != kPrLayoutNodeNone);
    f.key(PrAppKey_Escape);
    f.frame();
    CHECK(tip == kPrLayoutNodeNone);
}

TEST_CASE("a tooltip shows the shortcut of what its anchor does after its text, and describes the anchor by the text") {
    FormaFixture f;
    PrLayoutNode anchor = kPrLayoutNodeNone;
    PrLayoutNode tip = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        anchor = prFormaButton(b, page, {.label = "Save"}, {});
        tip = prFormaTooltip(b, anchor, {.text = "Save", .shortcut = "⌘S"});
    };
    f.frame();
    f.key(PrAppKey_Tab);
    f.frame();
    REQUIRE(tip != kPrLayoutNodeNone);
    CHECK(prLayoutNodeText(f.tree, prLayoutNodeFirstChild(f.tree, prLayoutNodeFirstChild(f.tree, tip))) == "Save");
    CHECK(prLayoutNodeText(f.tree, prLayoutNodeFirstChild(f.tree, prLayoutNodeLastChild(f.tree, tip))) == "⌘S");
    Declared declared(f);
    CHECK(declared(anchor).description == "Save");
}

TEST_CASE("a hover card shows as the pointer rests on its anchor, stays as the pointer moves into it, then lingers") {
    FormaFixture f;
    PrLayoutNode anchor = kPrLayoutNodeNone;
    PrLayoutNode card = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        anchor = prFormaButton(b, page, {.label = "@forma"}, {.variant = PrFormaButtonVariant_Ghost});
        card = prFormaHoverCard(b, anchor, {.width = 240});
        if (card != kPrLayoutNodeNone)
            prFormaText(b, card, {.text = "A component library."});
    };
    f.frame();
    PrRect a = f.bounds(anchor);
    f.move((a.left + a.right) / 2, (a.top + a.bottom) / 2);
    f.frame();
    f.frame(300);
    CHECK(card == kPrLayoutNodeNone);
    f.frame(400);
    REQUIRE(card != kPrLayoutNodeNone);

    // The pointer crosses to the card, which stays while the pointer is over it.
    f.frame();
    PrRect r = f.bounds(card);
    f.move((r.left + r.right) / 2, (a.bottom + r.top) / 2);
    f.frame(100);
    CHECK(card != kPrLayoutNodeNone);
    f.move((r.left + r.right) / 2, (r.top + r.bottom) / 2);
    f.frame(1000);
    CHECK(card != kPrLayoutNodeNone);
    // It lingers once the pointer leaves both, and then hides.
    f.move(790, 590);
    f.frame(100);
    CHECK(card != kPrLayoutNodeNone);
    f.frame(300);
    CHECK(card == kPrLayoutNodeNone);

    // Visible focus shows it, and Escape hides it until the focus leaves.
    f.key(PrAppKey_Tab);
    f.frame();
    REQUIRE(prUiFocus(f.ui) == anchor);
    CHECK(card != kPrLayoutNodeNone);
    CHECK(prUiFocus(f.ui) == anchor);
    f.key(PrAppKey_Escape);
    f.frame();
    CHECK(card == kPrLayoutNodeNone);
}

TEST_CASE("a toast closes as its time runs out, which stops while the pointer rests on its region") {
    FormaFixture f;
    bool showing = true;
    PrLayoutNode toaster = kPrLayoutNodeNone;
    PrLayoutNode toast = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        toaster = prFormaToaster(b, page, {});
        if (!showing)
            return;
        toast = prFormaToast(b, toaster, {.key = 1, .title = "Saved", .milliseconds = 2000});
        if (prFormaToastClosed(b, toast))
            showing = false;
    };
    f.frame();
    f.frame(1000);
    {
        Declared declared(f);
        CHECK(declared(toast).role == PrSemanticRole_Status);
        CHECK(declared(toaster).name == "Notifications");
    }
    // The pointer on the toast holds its time, from the frame of its move.
    PrRect r = f.bounds(toast);
    f.move((r.left + r.right) / 2, (r.top + r.bottom) / 2);
    f.frame();
    f.frame(5000);
    CHECK(showing);
    f.move(10, 10);
    f.frame();
    f.frame(500);
    CHECK(showing);
    f.frame(1000);
    CHECK(!showing);
}

TEST_CASE("an accordion's header opens its section by the keyboard, and its panel is a region named by the title") {
    FormaFixture f;
    PrUiKey open = 0;
    PrLayoutNode panels[2] = {};
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        // One section is open at a time.
        PrLayoutNode accordion = prFormaAccordion(b, page, {.open = &open});
        static const PrStringView kTitles[] = {"Shipping", "Returns"};
        for (uint32_t i = 0; i < 2; ++i) {
            panels[i] = prFormaAccordionItem(b, accordion, {.key = i + 1, .title = kTitles[i]});
            if (panels[i] != kPrLayoutNodeNone)
                prFormaText(b, panels[i], {.text = "Details"});
        }
    };
    f.frame();
    CHECK(panels[0] == kPrLayoutNodeNone);
    f.key(PrAppKey_Tab);
    f.key(PrAppKey_Enter);
    f.frame();
    REQUIRE(panels[0] != kPrLayoutNodeNone);
    CHECK(open == 1);
    {
        Declared declared(f);
        CHECK((declared(prUiFocus(f.ui)).states & PrSemanticStateFlag_Expanded) != 0);
        CHECK(declared(panels[0]).role == PrSemanticRole_Region);
        CHECK(declared(panels[0]).name == "Shipping");
    }
    f.key(PrAppKey_Tab);
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(panels[0] == kPrLayoutNodeNone);
    CHECK(panels[1] != kPrLayoutNodeNone);
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(open == 0);
}

TEST_CASE("an accordion's sections open by themselves, unless the accordion opens one at a time") {
    FormaFixture f;
    bool second = true;
    PrLayoutNode panels[2] = {};
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        PrLayoutNode accordion = prFormaAccordion(b, page, {});
        panels[0] = prFormaAccordionItem(b, accordion, {.key = 1, .title = "Kept"});
        panels[1] = prFormaAccordionItem(b, accordion, {.key = 2, .title = "Bound", .open = &second});
    };
    f.frame();
    CHECK(panels[0] == kPrLayoutNodeNone);
    CHECK(panels[1] != kPrLayoutNodeNone);
    f.key(PrAppKey_Tab);
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(panels[0] != kPrLayoutNodeNone);
    CHECK(panels[1] != kPrLayoutNodeNone);
    f.key(PrAppKey_Tab);
    f.key(PrAppKey(' '));
    f.frame();
    CHECK(!second);
    CHECK(panels[0] != kPrLayoutNodeNone);
}

TEST_CASE("a collapsible keeps whether it is open, unless the caller binds it") {
    FormaFixture f;
    PrLayoutNode content = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        content = prFormaCollapsible(b, page, {.label = "Advanced"});
    };
    f.frame();
    CHECK(content == kPrLayoutNodeNone);
    f.key(PrAppKey_Tab);
    f.key(PrAppKey(' '));
    f.frame();
    CHECK(content != kPrLayoutNodeNone);
    f.frame();
    CHECK(content != kPrLayoutNodeNone);
}

TEST_CASE("a breadcrumb's steps are links but the current page, which declares that it is current") {
    FormaFixture f;
    PrLayoutNode steps[3] = {};
    uint32_t went = 0;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        PrLayoutNode crumb = prFormaBreadcrumb(b, page, {});
        steps[0] = prFormaBreadcrumbItem(b, crumb, {.key = 1, .label = "Home"});
        prFormaBreadcrumbSeparator(b, crumb, {.key = 11});
        steps[1] = prFormaBreadcrumbItem(b, crumb, {.key = 2, .label = "Docs"});
        prFormaBreadcrumbSeparator(b, crumb, {.key = 12});
        steps[2] = prFormaBreadcrumbItem(b, crumb, {.key = 3, .label = "Forma", .current = true});
        if (prFormaActivated(b, steps[1]))
            ++went;
    };
    f.frame();
    f.key(PrAppKey_Tab);
    f.key(PrAppKey_Tab);
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(went == 1);
    Declared declared(f);
    CHECK(declared(steps[0]).role == PrSemanticRole_Link);
    CHECK(declared(steps[0]).current == PrSemanticCurrent_None);
    PrSemanticNodeDesc current = declared(steps[2]);
    CHECK(current.current == PrSemanticCurrent_Page);
    CHECK((current.states & PrSemanticStateFlag_Focusable) == 0);
}

TEST_CASE("a pagination shows the pages around the current one, and its buttons move among them") {
    FormaFixture f;
    uint32_t page = 0;
    PrLayoutNode nav = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode at) { nav = prFormaPagination(b, at, {.page = &page, .count = 10}); };
    // The names of the buttons that the pagination declares, with a * for the current page's.
    auto shown = [&] {
        String out;
        Declared declared(f);
        for (PrLayoutNode child = prLayoutNodeFirstChild(f.tree, nav); child != kPrLayoutNodeNone;
                child = prLayoutNodeNextSibling(f.tree, child)) {
            PrSemanticNodeDesc desc = declared(child);
            out.append(desc.role == PrSemanticRole_Button ? desc.name : PrStringView("gap"));
            if (desc.current == PrSemanticCurrent_Page)
                out.append("*");
            out.append(",");
        }
        return out;
    };
    f.frame();
    CHECK(shown() == "Previous page,Page 1*,Page 2,gap,Page 10,Next page,");
    page = 4;
    f.frame();
    CHECK(shown() == "Previous page,Page 1,gap,Page 4,Page 5*,Page 6,gap,Page 10,Next page,");
    page = 3;
    f.frame();
    CHECK(shown() == "Previous page,Page 1,Page 2,Page 3,Page 4*,Page 5,gap,Page 10,Next page,");
    f.click(prLayoutNodeLastChild(f.tree, nav));
    CHECK(page == 4);
    page = 9;
    f.frame();
    f.click(prLayoutNodeLastChild(f.tree, nav));
    CHECK(page == 9);
}

TEST_CASE("a table's sortable header is a button that declares its column's order, which the caller sorts by") {
    FormaFixture f;
    PrFormaSort sort = PrFormaSort_None;
    PrLayoutNode table = kPrLayoutNodeNone;
    PrLayoutNode name = kPrLayoutNodeNone;
    PrLayoutNode size = kPrLayoutNodeNone;
    PrLayoutNode rows[2] = {};
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        table = prFormaTable(b, page, {.name = "Files"});
        PrLayoutNode head = prFormaTableRow(b, prFormaTableHeader(b, table), {});
        name = prFormaTableHead(b, head, {.key = 1, .label = "Name", .sortable = true, .sort = sort});
        size = prFormaTableHead(b, head, {.key = 2, .label = "Size", .align = PrFormaAlign_End});
        if (prFormaActivated(b, name))
            sort = sort == PrFormaSort_Ascending ? PrFormaSort_Descending : PrFormaSort_Ascending;
        PrLayoutNode body = prFormaTableBody(b, table);
        for (uint32_t i = 0; i < 2; ++i) {
            rows[i] = prFormaTableRow(b, body, {.key = i + 1, .selectable = true, .selected = i == 1});
            static const PrStringView kNames[] = {"a.txt", "b.txt"};
            prFormaTableCell(b, rows[i], {.key = 1, .text = kNames[i]});
            prFormaTableCell(b, rows[i], {.key = 2, .text = "12 KB", .align = PrFormaAlign_End, .numeric = true});
        }
    };
    f.frame();
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == name);
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(sort == PrFormaSort_Ascending);
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(sort == PrFormaSort_Descending);
    Declared declared(f);
    CHECK(declared(table).role == PrSemanticRole_Table);
    CHECK(declared(table).name == "Files");
    PrSemanticNodeDesc header = declared(name);
    CHECK(header.role == PrSemanticRole_ColumnHeader);
    CHECK(header.sort == PrSemanticSort_Descending);
    CHECK((header.actions & PrSemanticActionFlag_Press) != 0);
    CHECK((declared(size).states & PrSemanticStateFlag_Focusable) == 0);
    // Each row of a table whose rows select says that it selects, and the selected one says that it is.
    CHECK((declared(rows[0]).states & PrSemanticStateFlag_Selectable) != 0);
    CHECK((declared(rows[0]).states & PrSemanticStateFlag_Selected) == 0);
    CHECK((declared(rows[1]).states & PrSemanticStateFlag_Selected) != 0);
    // The cells of a column line up, the numbers at the column's end.
    PrRect first = f.bounds(prLayoutNodeLastChild(f.tree, rows[0]));
    PrRect second = f.bounds(prLayoutNodeLastChild(f.tree, rows[1]));
    CHECK(first.left == second.left);
    CHECK(first.right == second.right);
}

TEST_CASE("a table that virtualizes creates the rows near what it shows, under its header, in columns that hold") {
    FormaFixture f;
    uint32_t count = 100000;
    PrLayoutNode table = kPrLayoutNodeNone;
    PrLayoutNode heads[2] = {};
    PrUiVirtualListWindow window{};
    uint32_t reveal = kPrUiVirtualListNone;
    Array<PrLayoutNode> rows;
    Array<uint32_t> indices;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        PrLayoutNode frame = UiBuilder(b).div(page, 1).w(400).h(300).node();
        table = prFormaTable(b, frame, {.key = 1, .name = "Events", .virtualized = true});
        PrLayoutNode head = prFormaTableRow(b, prFormaTableHeader(b, table), {});
        heads[0] = prFormaTableHead(b, head, {.key = 1, .label = "Event"});
        heads[1] = prFormaTableHead(b, head, {.key = 2, .label = "Detail"});
        PrLayoutNode body = prFormaTableBody(b, table);
        PrUiVirtualList* list = prFormaVirtualList(b, body);
        if (reveal != kPrUiVirtualListNone)
            prUiVirtualListReveal(f.ui, list, reveal);
        reveal = kPrUiVirtualListNone;
        window = prUiVirtualListWindow(f.ui, list, count);
        rows.clear();
        indices.clear();
        for (uint32_t i = window.first; i < window.end; ++i) {
            PrLayoutNode row = prFormaTableRow(b, body, {.key = i + 1, .index = i});
            prFormaTableCell(b, row, {.key = 1, .text = format("Event {}", i)});
            // Past the rows that the table first lays out, the details are wider than any before them.
            UiBuilder(b).div(prFormaTableCell(b, row, {.key = 2})).w(i < 100 ? 20 : 300).h(10);
            rows.push(row);
            indices.push(i);
        }
    };
    f.frame();
    f.frame();
    PrLayoutNode scroller = prLayoutNodeParent(f.tree, table);
    PrRect port = f.bounds(scroller);
    auto widths = [&] {
        PrRect first = f.bounds(heads[0]);
        PrRect second = f.bounds(heads[1]);
        return PrVec2{first.right - first.left, second.right - second.left};
    };
    // The columns share the table's width as the first rows ask, the details' wider.
    PrVec2 sampled = widths();
    CHECK(sampled.y > sampled.x);
    CHECK(sampled.x + sampled.y == doctest::Approx(400));
    CHECK(window.first == 0);
    CHECK(rows.count() < 50);
    CHECK(f.bounds(rows[0]).top == f.bounds(heads[0]).bottom);

    // Far down, the header stays at the top, and the columns keep their widths over the longer details.
    prUiScrollTo(f.ui, scroller, prLayoutScrollVecFromPx(PrDVec2{0, 1000000}), PrUiScrollBehavior_Instant);
    f.frame();
    f.frame();
    CHECK(window.first > 1000);
    CHECK(rows.count() < 50);
    CHECK(f.bounds(heads[0]).top == port.top);
    CHECK(widths().x == sampled.x);
    CHECK(widths().y == sampled.y);
    float end = 0;
    for (PrLayoutNode row : rows)
        end = f.bounds(row).bottom > end ? f.bounds(row).bottom : end;
    CHECK(end >= port.bottom);

    // A row revealed from before it comes up below the header.
    reveal = 50;
    f.frame();
    f.frame();
    PrLayoutNode revealed = kPrLayoutNodeNone;
    for (uint32_t k = 0; k < indices.count(); ++k)
        revealed = indices[k] == 50 ? rows[k] : revealed;
    REQUIRE(revealed != kPrLayoutNodeNone);
    CHECK(f.bounds(revealed).top == doctest::Approx(f.bounds(heads[0]).bottom));
}

TEST_CASE("a table that scrolls takes focus while it scrolls, and its keys scroll it to rows that it has not created") {
    FormaFixture f;
    uint32_t count = 100000;
    PrLayoutNode table = kPrLayoutNodeNone;
    PrLayoutNode last = kPrLayoutNodeNone;
    PrUiVirtualListWindow window{};
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        PrLayoutNode frame = UiBuilder(b).div(page, 1).w(400).h(300).node();
        table = prFormaTable(b, frame, {.key = 1, .name = "Events", .virtualized = true});
        PrLayoutNode head = prFormaTableRow(b, prFormaTableHeader(b, table), {});
        prFormaTableHead(b, head, {.key = 1, .label = "Event"});
        PrLayoutNode body = prFormaTableBody(b, table);
        window = prUiVirtualListWindow(f.ui, prFormaVirtualList(b, body), count);
        for (uint32_t i = window.first; i < window.end; ++i) {
            // The rows near the end are taller than the others, which the table learns as it reaches them.
            PrLayoutNode row = prFormaTableRow(b, body, {.key = i + 1, .index = i});
            UiBuilder(b).div(prFormaTableCell(b, row, {.key = 1})).h(i + 1000 >= count ? 60 : 20);
            last = row;
        }
    };
    // Runs the frames of the longest smooth scroll, and one more.
    auto settle = [&] {
        for (double time = 0; time <= kPrLayoutSmoothScrollMaxTime; time += 1000.0 / 60)
            f.frame();
        f.frame();
    };
    settle();
    f.key(PrAppKey_Tab);
    f.frame();
    PrLayoutNode scroller = prLayoutNodeParent(f.tree, table);
    REQUIRE(prUiFocus(f.ui) == scroller);
    // End shows the last row at the bottom of the table.
    f.key(PrAppKey_End);
    settle();
    REQUIRE(window.end == count);
    // The row's rule, which the table's collapsed borders share, lies half below it.
    CHECK(f.bounds(scroller).bottom - f.bounds(last).bottom <= 1);
    f.key(PrAppKey_Home);
    settle();
    CHECK(window.first == 0);
    f.key(PrAppKey_PageDown);
    settle();
    CHECK(window.first > 0);
    CHECK(window.end < count);

    // A table that does not scroll takes no focus.
    count = 3;
    settle();
    CHECK(prUiFocus(f.ui) != scroller);
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) != scroller);
}

TEST_CASE("a table, a list and a flattened tree that do not virtualize create every row, and move among them") {
    FormaFixture f;
    PrLayoutNode table = kPrLayoutNodeNone;
    PrLayoutNode head = kPrLayoutNodeNone;
    PrLayoutNode list = kPrLayoutNodeNone;
    PrLayoutNode tree = kPrLayoutNodeNone;
    Array<PrLayoutNode> cells;
    Array<PrLayoutNode> rows;
    PrLayoutNode items[4] = {};
    bool open = true;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        UiBuilder ui(b);
        table = prFormaTable(b, ui.div(page, 1).w(300).h(100), {.key = 1, .name = "Events", .scrolls = true});
        head = prFormaTableHead(b, prFormaTableRow(b, prFormaTableHeader(b, table), {}), {.label = "Event"});
        PrLayoutNode body = prFormaTableBody(b, table);
        cells.clear();
        for (uint32_t i = 0; i < 20; ++i)
            cells.push(prFormaTableCell(b, prFormaTableRow(b, body, {.key = i + 1}), {.text = "Event"}));
        list = prFormaList(b, ui.div(page, 2).w(300), {.key = 2, .name = "Contacts"});
        rows.clear();
        for (uint32_t i = 0; i < 3; ++i)
            rows.push(prFormaListRow(b, list, {.key = i + 1, .index = i}));
        // A folder, its open subfolder and the subfolder's file, then a folder at the top.
        tree = prFormaFlatTree(b, ui.div(page, 3).w(300), {.key = 3, .name = "Files"});
        items[0] = prFormaFlatTreeItem(b, tree, {.key = 1, .index = 0, .parent = kPrUiVirtualListNone, .open = &open});
        items[1] = prFormaFlatTreeItem(b, tree, {.key = 2, .index = 1, .parent = 0, .depth = 1, .open = &open});
        items[2] = prFormaFlatTreeItem(b, tree, {.key = 3, .index = 2, .parent = 1, .depth = 2});
        items[3] = prFormaFlatTreeItem(b, tree, {.key = 4, .index = 3, .parent = kPrUiVirtualListNone});
    };
    f.frame();
    f.frame();
    // The table scrolls all of its rows under its header, and the list is as tall as its rows.
    PrLayoutNode scroller = prLayoutNodeParent(f.tree, table);
    prUiScrollTo(f.ui, scroller, prLayoutScrollVecFromPx(PrDVec2{0, 100000}), PrUiScrollBehavior_Instant);
    f.frame();
    CHECK(f.bounds(head).top == f.bounds(scroller).top);
    CHECK(f.bounds(cells[19]).bottom <= f.bounds(scroller).bottom);
    CHECK(f.bounds(list).bottom >= f.bounds(rows[2]).bottom);

    // The list's arrows move between its rows.
    f.click(rows[0]);
    f.frame();
    f.key(PrAppKey_End);
    f.frame();
    CHECK(prUiFocus(f.ui) == rows[2]);
    f.key(PrAppKey_Up);
    f.frame();
    CHECK(prUiFocus(f.ui) == rows[1]);

    // Left moves from the file to its subfolder, and from the folder after it to nothing.
    f.click(items[2]);
    f.frame();
    f.key(PrAppKey_Left);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[1]);
    f.click(items[3]);
    f.frame();
    f.key(PrAppKey_Left);
    f.frame();
    CHECK(prUiFocus(f.ui) == items[3]);
}

TEST_CASE("a list that virtualizes creates the rows near what it shows, and its keys move among all of them") {
    FormaFixture f;
    constexpr uint32_t kCount = 10000;
    uint32_t chosen = kPrUiVirtualListNone;
    PrUiVirtualListWindow window{};
    PrLayoutNode list = kPrLayoutNodeNone;
    Array<PrLayoutNode> rows;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        PrLayoutNode frame = UiBuilder(b).div(page, 1).w(300).h(200).node();
        list = prFormaList(b, frame, {.key = 1, .name = "Contacts", .virtualized = true});
        window = prUiVirtualListWindow(f.ui, prFormaVirtualList(b, list), kCount);
        rows.clear();
        for (uint32_t i = window.first; i < window.end; ++i) {
            PrLayoutNode row = prFormaListRow(b, list, {.key = i + 1, .index = i, .selected = i == chosen});
            UiBuilder(b).div(row).h(20);
            rows.push(row);
            if (prFormaActivated(b, row))
                chosen = i;
        }
        UiBuilder(b).div(page, 2).size(10).focusable();
    };
    f.frame();
    CHECK(window.end - window.first < 40);
    {
        Declared declared(f);
        CHECK(declared(list).role == PrSemanticRole_Listbox);
        CHECK(declared(list).name == "Contacts");
        CHECK(declared(rows[0]).role == PrSemanticRole_Option);
    }
    // Tab enters at the first row, and End moves to the last, which the list had not created.
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == rows[0]);
    f.key(PrAppKey_End);
    f.frame();
    REQUIRE(window.end == kCount);
    PrLayoutNode last = rows[rows.count() - 1];
    CHECK(prUiFocus(f.ui) == last);
    CHECK(f.bounds(last).bottom <= f.bounds(list).bottom);
    f.key(PrAppKey_Enter);
    f.frame();
    CHECK(chosen == kCount - 1);
    // Tab leaves the list, and returns to its selected row.
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) != last);
    f.key(PrAppKey_Tab, PrAppModifierFlag_Shift);
    f.frame();
    CHECK(prUiFocus(f.ui) == rows[rows.count() - 1]);
}

TEST_CASE("a flattened tree that virtualizes splices its items' children, and Left finds a far parent") {
    FormaFixture f;
    // A thousand folders: the first holds a thousand files, and each other three.
    constexpr uint32_t kFolders = 1000;
    auto kids = [](uint32_t folder) -> uint32_t { return folder == 0 ? 1000 : 3; };
    bool open[kFolders] = {};
    bool shown[kFolders] = {};
    struct Shown {
        uint32_t folder;
        uint32_t file;              // kPrUiVirtualListNone for the folder's own item
    };
    Array<Shown> items;
    Array<uint32_t> starts;         // the index of each folder's item
    auto flatten = [&] {
        items.clear();
        starts.clear();
        for (uint32_t d = 0; d < kFolders; ++d) {
            starts.push(items.count());
            items.push(Shown{d, kPrUiVirtualListNone});
            for (uint32_t k = 0; shown[d] && k < kids(d); ++k)
                items.push(Shown{d, k});
        }
    };
    flatten();
    PrLayoutNode tree = kPrLayoutNodeNone;
    Array<PrLayoutNode> nodes;
    Array<uint32_t> indices;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        PrLayoutNode frame = UiBuilder(b).div(page, 1).w(300).h(200).node();
        tree = prFormaFlatTree(b, frame, {.key = 1, .name = "Files", .virtualized = true});
        PrUiVirtualList* list = prFormaVirtualList(b, tree);
        // The folders that opened or closed since the last round splice their files in or out.
        for (uint32_t d = 0; d < kFolders; ++d) {
            if (open[d] == shown[d])
                continue;
            shown[d] = open[d];
            uint32_t at = starts[d] + 1;
            prUiVirtualListSplice(list, at, open[d] ? 0 : kids(d), open[d] ? kids(d) : 0);
            flatten();
        }
        PrUiVirtualListWindow window = prUiVirtualListWindow(f.ui, list, items.count());
        nodes.clear();
        indices.clear();
        for (uint32_t i = window.first; i < window.end; ++i) {
            const Shown& item = items[i];
            bool folder = item.file == kPrUiVirtualListNone;
            uint64_t key = folder ? item.folder + 1 : (uint64_t(item.folder + 1) << 32 | (item.file + 1));
            nodes.push(prFormaFlatTreeItem(b, tree, {
                .key = key,
                .index = i,
                .parent = folder ? kPrUiVirtualListNone : starts[item.folder],
                .depth = folder ? 0u : 1u,
                .label = folder ? "Folder" : "File",
                .open = folder ? &open[item.folder] : nullptr,
            }));
            indices.push(i);
        }
    };
    auto focused = [&]() -> uint32_t {
        for (uint32_t k = 0; k < nodes.count(); ++k) {
            if (prUiFocus(f.ui) == nodes[k])
                return indices[k];
        }
        return kPrUiVirtualListNone;
    };
    f.frame();
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(focused() == 0);
    {
        Declared declared(f);
        CHECK(declared(tree).role == PrSemanticRole_Tree);
        CHECK(declared(nodes[0]).role == PrSemanticRole_TreeItem);
        CHECK(declared(nodes[0]).level == 1);
    }

    // Right opens the first folder, and stays on it, and Down moves into its files.
    f.key(PrAppKey_Right);
    f.frame();
    CHECK(open[0]);
    CHECK(focused() == 0);
    f.key(PrAppKey_Down);
    f.frame();
    CHECK(focused() == 1);
    CHECK(items.count() == kFolders + 1000);

    // Far down its files, Left moves to the folder, which the tree had not created, and again closes it.
    for (uint32_t i = 0; i < 20; ++i) {
        f.key(PrAppKey_PageDown);
        f.frame();
    }
    uint32_t deep = focused();
    CHECK(deep > 100);
    CHECK(deep <= 1000);
    f.key(PrAppKey_Left);
    f.frame();
    REQUIRE(focused() == 0);
    CHECK(f.bounds(prUiFocus(f.ui)).top >= f.bounds(tree).top);
    f.key(PrAppKey_Left);
    f.frame();
    CHECK_FALSE(open[0]);
    CHECK(items.count() == kFolders);
    CHECK(focused() == 0);
}

TEST_CASE("a scroll area is a stop of Tab while its content overflows it, and the keys scroll it there") {
    FormaFixture f;
    float content = 50;
    PrLayoutNode area = kPrLayoutNodeNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        area = prFormaScrollArea(b, page, {.name = "Tags", .width = 200, .height = 100});
        UiBuilder(b).div(area).h(content);
    };
    f.frame();
    f.key(PrAppKey_Tab);
    f.frame();
    CHECK(prUiFocus(f.ui) == kPrLayoutNodeNone);
    content = 400;
    f.frame();
    f.key(PrAppKey_Tab);
    f.frame();
    REQUIRE(prUiFocus(f.ui) == area);
    f.key(PrAppKey_End);
    f.frame();
    PrLayoutScrollVec target{};
    prUiScrollTarget(f.ui, area, &target);
    CHECK(prLayoutScrollVecToPx(target).y > 250);
    Declared declared(f);
    CHECK(declared(area).role == PrSemanticRole_Region);
    CHECK(declared(area).name == "Tags");
}

TEST_CASE("a row that is dragged onto another of its list is dropped there, and not on one of another list") {
    FormaFixture f;
    PrLayoutNode rows[4];
    uint32_t dropped = kPrFormaReorderNone;
    uint32_t onto = kPrFormaReorderNone;
    f.content = [&](PrUiBuilder* b, PrLayoutNode page) {
        UiBuilder ui(b);
        for (uint32_t i = 0; i < 4; ++i) {
            rows[i] = ui.div(page, i + 1).w(200).h(30).node();
            // The last is of a list of its own.
            uint32_t got = prFormaReorder(b, rows[i], {.list = i < 3 ? 7u : 8u, .index = i});
            if (got == kPrFormaReorderNone)
                continue;
            dropped = got;
            onto = i;
        }
    };
    f.frame();
    auto drag = [&](uint32_t from, uint32_t to) {
        dropped = onto = kPrFormaReorderNone;
        PrRect start = f.bounds(rows[from]);
        PrRect end = f.bounds(rows[to]);
        PrVec2 a{(start.left + start.right) / 2, (start.top + start.bottom) / 2};
        PrVec2 b{(end.left + end.right) / 2, (end.top + end.bottom) / 2};
        f.down(a.x, a.y);
        f.frame();
        f.move(b.x, b.y);
        f.frame();
        f.frame();
        f.up(b.x, b.y);
        f.frame();
    };
    drag(0, 2);
    CHECK(dropped == 0);
    CHECK(onto == 2);
    drag(2, 1);
    CHECK(dropped == 2);
    CHECK(onto == 1);
    drag(1, 3);
    CHECK(dropped == kPrFormaReorderNone);
    drag(1, 1);
    CHECK(dropped == kPrFormaReorderNone);
}
