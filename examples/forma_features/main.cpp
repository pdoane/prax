// The Forma features: each of Forma's widgets on a page of its own, and the tokens that its theme resolves to, in a
// window of the platform, with a bar that changes the scheme, the density and the direction of every page as it shows.
//
// main() runs the platform's application. Its callbacks create the window and what it renders with: the GPU device, the
// layout tree and compositor, the UI context, the builder of the pages' elements, and the forma that their widgets look
// as. The fonts are the Plex bundle's on every platform. The pages are in pages.cpp.

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_keymap.h"
#include "pr/app_select.h"
#include "pr/command.h"
#include "pr/compress_select.h"
#include "pr/construct.h"
#include "pr/count_of.h"
#include "pr/draw_display.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/file.h"
#include "pr/file_select.h"
#include "pr/font_bundle.h"
#include "pr/font_set.h"
#include "pr/forma.h"
#include "pr/forma_registry.h"
#include "pr/forma_segmented.h"
#include "pr/forma_sidebar.h"
#include "pr/forma_text.h"
#include "pr/forma_title_bar.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/layout_compositor.h"
#include "pr/layout_tree.h"
#include "pr/mem.h"
#include "pr/net_select.h"
#include "pr/print.h"
#include "pr/resource_select.h"
#include "pr/semantic.h"
#include "pr/string.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/texture_cache.h"
#include "pr/time_zone.h"
#include "pr/ui.h"
#include "pr/ui_command.h"

#include "examples/forma_features/pages.h"

namespace {

using namespace forma_features;
using namespace pr;

// The GPU objects that the window renders with: the device, its renderer, the display shader and the window's
// presenter. They are created once the device is ready. If the device is lost, all of them are destroyed and created
// again on a new device. Nothing else holds objects of the device.
struct Gpu {
    PrGpuDevice* PR_NULLABLE device = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrDrawDisplay* PR_NULLABLE display = nullptr;
    PrDrawDisplayPresenter* PR_NULLABLE presenter = nullptr;
};

// A command of the window, which its palette, its chords and automation run: its id, title and category, the chord
// bound to it, or none, what it does to the model, and for a command that is checkable, whether it is checked.
struct WindowCommand {
    const char* id;
    const char* title;
    const char* category;
    const char* PR_NULLABLE chord;
    void (*run)(Model& m);
    bool (*PR_NULLABLE checked)(const Model& m);
};

// Returns the page `step` pages from the shown one, wrapping.
Page stepPage(const Model& m, int32_t step);

constexpr WindowCommand kCommands[] = {
    {
        "view.commands",
        "Show All Commands",
        "View",
        "Cmd Shift P",
        [](Model& m) {
            m.commands = true;
            m.commandsText[0] = 0;
        },
        nullptr,
    },
    {
        "view.sidebar",
        "Sidebar",
        "View",
        "Cmd B",
        [](Model& m) { m.navigation = !m.navigation; },
        [](const Model& m) { return m.navigation; },
    },
    {"go.next", "Next Page", "Go", "Cmd ]", [](Model& m) { m.page = stepPage(m, 1); }, nullptr},
    {"go.previous", "Previous Page", "Go", "Cmd [", [](Model& m) { m.page = stepPage(m, -1); }, nullptr},
    {
        "scheme.system",
        "System",
        "Scheme",
        nullptr,
        [](Model& m) { m.scheme = PrFormaScheme_System; },
        [](const Model& m) { return m.scheme == PrFormaScheme_System; },
    },
    {
        "scheme.light",
        "Light",
        "Scheme",
        nullptr,
        [](Model& m) { m.scheme = PrFormaScheme_Light; },
        [](const Model& m) { return m.scheme == PrFormaScheme_Light; },
    },
    {
        "scheme.dark",
        "Dark",
        "Scheme",
        nullptr,
        [](Model& m) { m.scheme = PrFormaScheme_Dark; },
        [](const Model& m) { return m.scheme == PrFormaScheme_Dark; },
    },
    {
        "density.regular",
        "Regular",
        "Density",
        nullptr,
        [](Model& m) { m.density = PrFormaDensity_Regular; },
        [](const Model& m) { return m.density == PrFormaDensity_Regular; },
    },
    {
        "density.compact",
        "Compact",
        "Density",
        nullptr,
        [](Model& m) { m.density = PrFormaDensity_Compact; },
        [](const Model& m) { return m.density == PrFormaDensity_Compact; },
    },
    {
        "density.spacious",
        "Spacious",
        "Density",
        nullptr,
        [](Model& m) { m.density = PrFormaDensity_Spacious; },
        [](const Model& m) { return m.density == PrFormaDensity_Spacious; },
    },
    {
        "direction.ltr",
        "Left to Right",
        "Direction",
        nullptr,
        [](Model& m) { m.direction = 0; },
        [](const Model& m) { return m.direction == 0; },
    },
    {
        "direction.rtl",
        "Right to Left",
        "Direction",
        nullptr,
        [](Model& m) { m.direction = 1; },
        [](const Model& m) { return m.direction == 1; },
    },
};

// What a command's functions take: the model, and the command's place in kCommands.
struct CommandContext {
    Model* model;
    uint32_t index;
};

// What the window's commands report, which the registry hears of as it changes (prCommandRegistryStateChanged).
struct Settings {
    Page page;
    bool navigation;
    uint32_t scheme;
    uint32_t density;
    uint32_t direction;

    bool operator==(const Settings&) const = default;
};

Settings settingsOf(const Model& m) {
    return Settings{
        .page = m.page,
        .navigation = m.navigation,
        .scheme = m.scheme,
        .density = m.density,
        .direction = m.direction,
    };
}

// The model and everything main composes for its window. `pool` creates the GPU device, so that the window shows before
// the device is ready.
struct FormaFeatures {
    Model model;
    PrAppTitleBar titleBar{};       // of the window, as its last frame reported it
    bool maximized = false;
    ModelCaches caches;
    PrApp* app = nullptr;
    PrCommandRegistry* commands = nullptr;
    PrAppKeymap* keymap = nullptr;
    CommandContext contexts[countOf(kCommands)] = {};
    Settings settings{};              // what the commands reported, as the registry last heard
    PrNet* PR_NULLABLE net = nullptr; // only while automation is asked for
    PrCompressCodecSet* compress = nullptr;
    PrAppHost* host = nullptr;
    PrFileSystem* PR_NULLABLE files = nullptr;
    PrResources* PR_NULLABLE resources = nullptr;
    PrAppWindow* PR_NULLABLE window = nullptr;
    PrTaskPool* PR_NULLABLE pool = nullptr;
    PrFontSet* PR_NULLABLE fonts = nullptr;
    PrTextShaper* PR_NULLABLE shaper = nullptr;
    UiResources* PR_NULLABLE uiResources = nullptr;
    PrLayoutTree* PR_NULLABLE tree = nullptr;
    PrTextureCache* PR_NULLABLE textures = nullptr;  // the tree's images', on the GPU device while there is one
    PrLayoutCompositor* PR_NULLABLE compositor = nullptr;
    PrLayoutPlayer* PR_NULLABLE player = nullptr;
    PrUi* PR_NULLABLE ui = nullptr;
    UiBuilder* PR_NULLABLE builder = nullptr;
    PrForma* PR_NULLABLE forma = nullptr;
    Gpu gpu;

    // How many frames the window made, the rounds that they ran, the frames that rendered, and the times that the page
    // was built, as the window's title shows them, outside what the frames draw.
    uint64_t frames = 0;
    uint64_t rounds = 0;
    uint64_t renders = 0;
    uint64_t builds = 0;
    PrLayoutNode pageRoot = kPrLayoutNodeNone; // the page memo's root, whose misses the window prints
};

FormaFeatures& featuresOf(void* context) {
    return *static_cast<FormaFeatures*>(context);
}

// An entry of the sidebar: its label, its page, what builds the page, and the name that --page gives it.
struct SidebarEntry {
    const char* label;
    Page page;
    void (*build)(Model& m, UiBuilder& ui, PrLayoutNode page);
    const char* name;
};

// The sidebar's sections, each the pages from its first to the next section's first.
struct SidebarSection {
    const char* label;
    Page first;
};

constexpr SidebarEntry kEntries[] = {
    {"Tokens", Page_Tokens, pageTokens, "tokens"},
    {"Text", Page_Text, pageText, "text"},
    {"Icon", Page_Icon, pageIcon, "icon"},
    {"Card", Page_Card, pageCard, "card"},
    {"Separator", Page_Separator, pageSeparator, "separator"},
    {"Accordion", Page_Accordion, pageAccordion, "accordion"},
    {"Collapsible", Page_Collapsible, pageCollapsible, "collapsible"},
    {"Scroll area", Page_ScrollArea, pageScrollArea, "scroll-area"},
    {"Resizable", Page_Resizable, pageResizable, "resizable"},
    {"Carousel", Page_Carousel, pageCarousel, "carousel"},
    {"Button", Page_Button, pageButton, "button"},
    {"Button group", Page_ButtonGroup, pageButtonGroup, "button-group"},
    {"Toggle", Page_Toggle, pageToggle, "toggle"},
    {"Toggle group", Page_ToggleGroup, pageToggleGroup, "toggle-group"},
    {"Field", Page_Field, pageField, "field"},
    {"Text field", Page_TextField, pageTextField, "text-field"},
    {"Text area", Page_TextArea, pageTextArea, "text-area"},
    {"Input group", Page_InputGroup, pageInputGroup, "input-group"},
    {"Number field", Page_NumberField, pageNumberField, "number-field"},
    {"Code field", Page_CodeField, pageCodeField, "code-field"},
    {"Checkbox", Page_Checkbox, pageCheckbox, "checkbox"},
    {"Switch", Page_Switch, pageSwitch, "switch"},
    {"Radio group", Page_RadioGroup, pageRadioGroup, "radio-group"},
    {"Segmented control", Page_Segmented, pageSegmented, "segmented"},
    {"Select", Page_Select, pageSelect, "select"},
    {"Combobox", Page_Combobox, pageCombobox, "combobox"},
    {"Calendar", Page_Calendar, pageCalendar, "calendar"},
    {"Date picker", Page_DatePicker, pageDatePicker, "date-picker"},
    {"Command", Page_Command, pageCommand, "command"},
    {"Slider", Page_Slider, pageSlider, "slider"},
    {"Tabs", Page_Tabs, pageTabs, "tabs"},
    {"Breadcrumb", Page_Breadcrumb, pageBreadcrumb, "breadcrumb"},
    {"Navigation menu", Page_NavigationMenu, pageNavigationMenu, "navigation-menu"},
    {"Pagination", Page_Pagination, pagePagination, "pagination"},
    {"Sidebar", Page_Sidebar, pageSidebar, "sidebar"},
    {"Popover", Page_Popover, pagePopover, "popover"},
    {"Dialog", Page_Dialog, pageDialog, "dialog"},
    {"Sheet", Page_Sheet, pageSheet, "sheet"},
    {"Menu", Page_Menu, pageMenu, "menu"},
    {"Menubar", Page_Menubar, pageMenubar, "menubar"},
    {"Context menu", Page_ContextMenu, pageContextMenu, "context-menu"},
    {"Tooltip", Page_Tooltip, pageTooltip, "tooltip"},
    {"Hover card", Page_HoverCard, pageHoverCard, "hover-card"},
    {"Alert", Page_Alert, pageAlert, "alert"},
    {"Toast", Page_Toast, pageToast, "toast"},
    {"Progress", Page_Progress, pageProgress, "progress"},
    {"Spinner", Page_Spinner, pageSpinner, "spinner"},
    {"Skeleton", Page_Skeleton, pageSkeleton, "skeleton"},
    {"Empty", Page_Empty, pageEmpty, "empty"},
    {"Badge", Page_Badge, pageBadge, "badge"},
    {"Avatar", Page_Avatar, pageAvatar, "avatar"},
    {"Item", Page_Item, pageItem, "item"},
    {"Key", Page_Kbd, pageKbd, "kbd"},
    {"Table", Page_Table, pageTable, "table"},
    {"Virtualization", Page_Virtualization, pageVirtualization, "virtualization"},
    {"Tree", Page_Tree, pageTree, "tree"},
    {"Reorder", Page_Reorder, pageReorder, "reorder"},
    {"Chart", Page_Chart, pageChart, "chart"},
    {"Message scroller", Page_MessageScroller, pageMessageScroller, "message-scroller"},
    {"Message", Page_Message, pageMessage, "message"},
    {"Bubble", Page_Bubble, pageBubble, "bubble"},
    {"Attachment", Page_Attachment, pageAttachment, "attachment"},
    {"Marker", Page_Marker, pageMarker, "marker"},
    {"Trace", Page_Trace, pageTrace, "trace"},
    {"Questionnaire", Page_Questionnaire, pageQuestionnaire, "questionnaire"},
};

constexpr SidebarSection kSections[] = {
    {"Foundations", Page_Tokens},
    {"Layout", Page_Card},
    {"Actions", Page_Button},
    {"Forms", Page_Field},
    {"Navigation", Page_Tabs},
    {"Overlays", Page_Popover},
    {"Feedback", Page_Alert},
    {"Display", Page_Badge},
    {"Conversation", Page_MessageScroller},
};

// The sidebar: the name of the application, and the pages in sections. Returns the sidebar, or none while it is
// collapsed.
Page stepPage(const Model& m, int32_t step) {
    int32_t count = int32_t(countOf(kEntries));
    return Page((int32_t(m.page) + step + count) % count);
}

// Adds the window's commands to its registry, and binds their chords.
void addCommands(FormaFeatures& i) {
    for (uint32_t k = 0; k < countOf(kCommands); ++k) {
        const WindowCommand& command = kCommands[k];
        i.contexts[k] = CommandContext{.model = &i.model, .index = k};
        PrCommandDesc desc{
            .id = command.id,
            .title = command.title,
            .category = command.category,
            .flags = PrCommandFlags(command.checked != nullptr ? PrCommandFlag_Checkable : 0),
            .run = [](void* PR_NULLABLE context, PrCommandCall*) {
                const CommandContext& at = *static_cast<const CommandContext*>(context);
                kCommands[at.index].run(*at.model);
            },
            .state = [](void* PR_NULLABLE context) {
                const CommandContext& at = *static_cast<const CommandContext*>(context);
                bool (*checked)(const Model&) = kCommands[at.index].checked;
                return PrCommandStateFlags(checked != nullptr && checked(*at.model) ? PrCommandStateFlag_Checked : 0);
            },
            .context = &i.contexts[k],
        };
        prCommandRegistryAdd(i.commands, &desc);
        if (command.chord != nullptr)
            prAppKeymapBind(i.keymap, command.chord, command.id, "", PrAppKeyBindingKind_Normal);
    }
}

PrLayoutNode buildSidebar(Model& m, UiBuilder& ui, PrLayoutNode parent) {
    PrLayoutNode side = prFormaSidebar(ui.handle(), parent, {.name = "Pages", .open = &m.navigation, .width = 220});
    if (side == kPrLayoutNodeNone)
        return side;
    PrLayoutNode content = prFormaSidebarContent(ui.handle(), side);
    for (uint32_t at = 0; at < countOf(kSections); ++at) {
        const SidebarSection& section = kSections[at];
        Page end = at + 1 < countOf(kSections) ? kSections[at + 1].first : Page(countOf(kEntries));
        PrLayoutNode group = prFormaSidebarGroup(ui.handle(), content, {.key = at + 1, .label = section.label});
        for (Page page = section.first; page < end; ++page) {
            const SidebarEntry& entry = kEntries[page];
            PrFormaSidebarItem item{.key = entry.page + 1, .label = entry.label, .current = m.page == entry.page};
            if (prFormaActivated(ui.handle(), prFormaSidebarItem(ui.handle(), group, item)))
                m.page = entry.page;
        }
    }
    return side;
}

// Builds a segmented control of `names` in the bar, and writes the chosen one's index to `chosen`.
void choose(UiBuilder& ui, PrLayoutNode bar, PrStringView name, const PrStringView* names, uint32_t count, uint32_t* chosen) {
    UiElement group = ui.div(bar).flexRow().itemsCenter().gap(8);
    prFormaText(ui.handle(), group, {.text = name, .role = PrFormaTextRole_Caption});
    PrLayoutNode control = prFormaSegmented(ui.handle(), group, {.name = name, .size = PrFormaSize_Small});
    for (uint32_t i = 0; i < count; ++i) {
        PrLayoutNode segment = prFormaSegment(ui.handle(), control, {.label = names[i], .selected = *chosen == i});
        if (prFormaActivated(ui.handle(), segment))
            *chosen = i;
    }
}

// What the title bar holds: the sidebar's trigger, the window's name, and the button of its commands.
void buildTitle(Model& m, UiBuilder& ui, PrLayoutNode bar, PrLayoutNode sidebar) {
    prFormaSidebarTrigger(ui.handle(), bar, {.label = "Pages", .open = &m.navigation, .sidebar = sidebar});
    ui.div(bar).flex1().minW(0).truncate().semibold().text("Forma Features");
    prFormaRegistryButton(ui.handle(), bar, {.command = "view.commands", .icon = PrIconKind_Search, .iconOnly = true},
        {.variant = PrFormaButtonVariant_Ghost, .size = PrFormaSize_Small});
}

// The bar above the page: the scheme, the density and the direction that every page shows in.
void buildBar(Model& m, UiBuilder& ui, PrLayoutNode parent) {
    const PrFormaTokens& t = *prFormaTokensAt(ui.handle(), parent);
    UiElement bar = ui.div(parent).flexRow().flexWrap().itemsCenter().gap(20).px(24).py(10).bg(t.colors.surface)
        .borderB(1).borderColor(t.colors.border);
    static const PrStringView kSchemes[] = {"System", "Light", "Dark"};
    static const PrStringView kDensities[] = {"Regular", "Compact", "Spacious"};
    static const PrStringView kDirections[] = {"Left to right", "Right to left"};
    choose(ui, bar, "Scheme", kSchemes, countOf(kSchemes), &m.scheme);
    choose(ui, bar, "Density", kDensities, countOf(kDensities), &m.density);
    choose(ui, bar, "Direction", kDirections, countOf(kDirections), &m.direction);
}

void buildWindow(FormaFeatures& i, UiBuilder& ui) {
    PrLayoutNode root = prFormaWindow(ui.handle(), i.forma);
    prFormaProvideRegistry(ui.handle(), root, i.commands, i.keymap);
    prUiCommandScope(ui.ui(), root, i.commands, i.keymap, "");
    UiElement window = ui.div(root).sizeFull().flexCol();
    PrLayoutNode title = prFormaTitleBar(ui.handle(), window, {.bar = i.titleBar, .maximized = i.maximized});
    UiElement columns = ui.div(window).flex1().minH(0).flexRow();
    PrLayoutNode sidebar = buildSidebar(i.model, ui, columns);
    buildTitle(i.model, ui, title, sidebar);
    UiElement main = ui.div(columns).flex1().minW(0).flexCol();
    buildBar(i.model, ui, main);
    // Keyed by its page, so that no element of one page carries its state, as a transition or a scroll offset, to the
    // element of the next page that takes its place.
    UiElement page = ui.div(main, i.model.page + 1).flex1().minH(0).overflowYScroll().flexCol().gap(16).p(24);
    if (i.model.direction == 1)
        page.rtl();
    // The page builds in a memo of the whole model, by its bytes, so that a build that changes the model builds again
    // in the next round, which sees what it changed.
    PR_NO_PADDING_BEGIN
    struct PageMemo {
        FormaFeatures* features;
        PR_PAD(0, 4)
        Model model;

        bool operator==(const PageMemo& other) const { return prMemEquals(this, &other, sizeof(PageMemo)); }
        void build(UiBuilder& ui, UiElement root) const {
            FormaFeatures& f = *features;
            ++f.builds;
            root.flexCol().gap(16);
            for (const SidebarEntry& entry : kEntries) {
                if (entry.page == f.model.page)
                    entry.build(f.model, ui, root);
            }
        }
    };
    PR_NO_PADDING_END
    i.pageRoot = ui.memo(page, PageMemo{.features = &i, .model = i.model}).node();

    Model& m = i.model;
    PrFormaRegistryPalette palette{
        .open = &m.commands,
        .text = m.commandsText,
        .placeholder = "Type a command…",
        .name = "Commands",
        .empty = "No commands match.",
    };
    PrFormaTextChange change{};
    prFormaRegistryPalette(ui.handle(), root, palette, &change);
    if (change.changed)
        copyText(change.text, m.commandsText, sizeof(m.commandsText));
}

// Prints `message` and stops the application with a failure.
void fail(FormaFeatures& i, PrStringView message) {
    printError("forma_features: {}\n", message);
    prAppExit(i.app, 1);
}

// Takes the texture cache off the device, and destroys the device and every object created on it.
void closeGpu(FormaFeatures& i) {
    Gpu& gpu = i.gpu;
    prTextureCacheSetDevice(i.textures, nullptr);
    prDrawDisplayPresenterDestroy(gpu.presenter);
    prDrawDisplayDestroy(gpu.display);
    prDrawRendererDestroy(gpu.renderer);
    prGpuDeviceDestroy(gpu.device);
    gpu = Gpu{};
}

// Returns true if the window can render. Creates the device on the pool if there is none, or replaces a lost one. Once
// the device is ready, creates the renderer, the display shader and the presenter. The device's ready callback wakes
// the application, whose Wake event requests a frame. A device that fails before the window rendered with it, or that
// cannot render to the window, stops the application.
bool openGpu(FormaFeatures& i) {
    Gpu& gpu = i.gpu;
    if (gpu.device != nullptr && prGpuDeviceIsReady(gpu.device) && prGpuDeviceIsLost(gpu.device)) {
        if (gpu.presenter == nullptr) {
            fail(i, "no GPU device to render with");
            return false;
        }
        closeGpu(i);
    }
    if (gpu.device == nullptr) {
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.pool = i.pool;
        options.ready = [](void* PR_NULLABLE context, PrGpuDevice*) { prAppWake(static_cast<PrApp*>(context)); };
        options.readyContext = i.app;
        gpu.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
        if (gpu.device == nullptr) {
            fail(i, "no GPU device to render with");
            return false;
        }
    }
    if (!prGpuDeviceIsReady(gpu.device) || prGpuDeviceIsLost(gpu.device))
        return false;
    if (gpu.presenter != nullptr)
        return true;
    if (gpu.renderer == nullptr) {
        PrStatus created = prDrawRendererCreateForDevice(gpu.device, nullptr, &gpu.renderer);
        if (created != PrStatus_Ok) {
            fail(i, "the GPU device has no renderer");
            return false;
        }
        gpu.display = prDrawDisplayCreate(gpu.device);
        prTextureCacheSetDevice(i.textures, gpu.device);
    }
    PrDrawDisplayPresenterDesc desc{
        .renderer = gpu.renderer,
        .display = gpu.display,
        .surface = prAppWindowSurface(i.window),
        .swapChain = {.intent = PrGpuSwapChainIntent_Sdr},
    };
    PrStatus status = prDrawDisplayPresenterCreate(&desc, &gpu.presenter);
    if (status == PrStatus_NotSupported)
        fail(i, "the GPU device cannot render to the window");
    return status == PrStatus_Ok;
}

// Declares a round: the window's root, and the pages in its content.
void build(void* context, PrUi*, const PrUiRound*) {
    FormaFeatures& i = featuresOf(context);
    buildWindow(i, *i.builder);
}

// Notes the day that is today, tells the registry if what the commands report changed, and sets the forma's theme to
// the scheme and density that the bar chose, between rounds, if they changed.
void followModel(FormaFeatures& i) {
    Settings settings = settingsOf(i.model);
    if (!(settings == i.settings)) {
        i.settings = settings;
        prCommandRegistryStateChanged(i.commands);
    }
    PrTimeSystem now = prClockSystemNow(prAppClock(i.app));
    i.model.today = prDateTimeToDays(prTimeZoneDateTime(prFormaLocale(i.forma).timeZone, now));
    PrFormaTheme theme = prFormaTheme(i.forma);
    PrFormaScheme scheme = PrFormaScheme(i.model.scheme);
    PrFormaDensity density = PrFormaDensity(i.model.density);
    if (theme.scheme == scheme && theme.density == density)
        return;
    theme.scheme = scheme;
    theme.density = density;
    prFormaSetTheme(i.forma, theme);
}

// Returns what the frame asks of the application: the UI's output, and a frame as early as the texture cache's next.
PrAppOutput output(FormaFeatures& i) {
    PrAppOutput output = prUiOutput(i.ui);
    output.frameTime = prClockTimeEarliest(output.frameTime, prTextureCacheNextFrame(i.textures));
    return output;
}

// Runs the UI's rounds, and if they changed what the window shows, records the compositor's frame at the display's
// pixel ratio, and renders it into the window cleared to the scene's canvas color.
PrAppOutput frame(void* context, PrAppWindow* window, const PrAppFrame* f) {
    FormaFeatures& i = featuresOf(context);
    // Until its device is ready, the window shows nothing of the application.
    bool fresh = i.gpu.presenter == nullptr;
    if (!openGpu(i))
        return PrAppOutput{.settling = true};
    // Waits for the swap chain before building the frame, so that the frame reflects the latest input.
    prDrawDisplayPresenterWait(i.gpu.presenter);
    prTextureCacheSetTime(i.textures, f->time);
    followModel(i);
    i.titleBar = f->titleBar;
    i.maximized = prAppWindowState(window) == PrAppWindowState_Maximized;
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(f);
    ++i.frames;
    i.rounds += prUiFrame(i.ui, &desc, build, &i);
    // A frame that would show what the last one did is not drawn again, unless it is captured or its presenter is new
    // and has shown nothing.
    bool renders = fresh || f->capture || prLayoutCompositorWantsFrame(i.compositor);
    if (renders)
        ++i.renders;
    String title = format("Forma Features: {} frames, {} rounds, {} rendered, {} page builds", i.frames, i.rounds,
        i.renders, i.builds);
    prAppWindowSetTitle(window, title);
    if (!renders)
        return output(i);
    float ratio = f->display.pixelRatio;
    PrDrawPlay play{};
    PrColor16 canvas = prLayoutCompositorPlay(i.compositor, 0, prAffine2Scale(PrVec2{ratio, ratio}), i.player, &play);
    PrDrawDisplayPresentDesc present{
        .play = &play,
        .extent = prAppFrameTargetExtent(f),
        .clear = canvas,
        .display = f->display.color,
    };
    PrStatus presented = prDrawDisplayPresenterPresent(i.gpu.presenter, &present);
    // Ends the cache's frame. The trim may evict a texture that no frame drew since the previous trim and that nothing
    // else holds.
    prTextureCacheTrim(i.textures);
    PrAppOutput out = output(i);
    // A frame whose pipelines compile shows the frame before, and the window asks for another.
    if (presented == PrStatus_Pending) {
        out.wantsFrame = true;
        out.settling = true;
    }
    return out;
}

// Prints why a round built the page again, which a page that nothing changed keeps.
void keepMiss(void* context, PrUi*, const PrUiKeepMiss* miss) {
    const FormaFeatures& i = featuresOf(context);
    if (miss->node != i.pageRoot)
        return;
    printError("forma_features: frame {} built the page: {} at node {} reading node {}\n", i.frames,
        prUiKeepMissName(miss->kind), prLayoutNodeSlot(miss->at), prLayoutNodeSlot(miss->read));
}

bool open(void*, PrAppWindow* window, const PrAppFrame*) {
    prAppWindowRequestFrame(window);
    return true;
}

// Passes the event to the UI context. A request to close the window stops the application.
void event(void* context, PrAppWindow* window, const PrAppEvent* e) {
    FormaFeatures& i = featuresOf(context);
    if (e->kind == PrAppEventKind_CloseRequested) {
        prAppStop(i.app);
        return;
    }
    prUiPushEvent(i.ui, kPrUiViewportMain, e);
    prAppWindowRequestFrame(window);
}

// Captures the window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    PrDrawDisplayPresenter* presenter = static_cast<FormaFeatures*>(context)->gpu.presenter;
    if (presenter != nullptr)
        prDrawDisplayPresenterRequestCapture(presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

// Creates the file system and the resources, the host, the pool, the fonts, the texture cache, the layout tree, the
// compositor, the UI context, the builder that the view builds with and the forma that its widgets look as, and the
// window, whose first frame creates the GPU device.
bool start(void* context, PrApp* app) {
    FormaFeatures& i = featuresOf(context);
    i.app = app;
    i.model.app = app;
    i.model.caches = &i.caches;
    i.model.picture = createPicture();
    i.files = prFileSystemCreate(PrFileBackend_Default);
    if (i.files == nullptr) {
        printError("forma_features: the build has no file system\n");
        prAppExit(app, 1);
        return false;
    }
    i.resources = prResourcesCreate(PrResourceBackend_Default);
    if (i.resources == nullptr) {
        printError("forma_features: the program has no resources\n");
        prAppExit(app, 1);
        return false;
    }
    i.commands = prCommandRegistryCreate();
    i.keymap = prAppKeymapCreate();
    addCommands(i);
    i.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default, prAppClock(app)) : nullptr;
    i.compress = prCompressCodecSetCreateDefault();
    PrAppHostDesc hostDesc{
        .app = app,
        .clock = prAppClock(app),
        .name = "forma_features",
        .commands = i.commands,
        .net = i.net,
        .files = i.files,
        .compress = i.compress,
    };
    i.host = prAppHostCreate(&hostDesc);
    i.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    i.fonts = prFontSetCreate(nullptr);
    const PrFontBundle bundles[] = {PrFontBundle_Plex};
    if (prFontBundleInstall(i.fonts, i.resources, bundles, uint32_t(countOf(bundles))) == 0) {
        printError("forma_features: the font bundles among its resources could not be installed\n");
        prAppExit(i.app, 1);
        return false;
    }
    i.uiResources = create<UiResources>(i.fonts);
    i.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    // The cache wakes the application as a texture arrives, whose Wake event requests the frame that draws it.
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(nullptr);
    texturesDesc.arrived = [](void* PR_NULLABLE context) { prAppWake(static_cast<PrApp*>(context)); };
    texturesDesc.arrivedContext = app;
    i.textures = prTextureCacheCreate(&texturesDesc);
    PrLayoutTreeDesc treeDesc{.shaper = i.shaper};
    i.tree = prLayoutTreeCreate(&treeDesc);
    prLayoutTreeSetTextures(i.tree, i.textures);
    PrLayoutCompositorDesc compositorDesc{.clock = prAppClock(app), .canvasFilled = true};
    i.compositor = prLayoutCompositorCreate(&compositorDesc);
    i.player = prLayoutPlayerCreate();
    PrUiDesc uiDesc{.tree = i.tree, .compositor = i.compositor};
    i.ui = prUiCreate(&uiDesc);
    prUiSetKeepMissFn(i.ui, keepMiss, &i);
    UiBuilderDesc builder{.ui = i.ui, .resources = i.uiResources};
    i.builder = create<UiBuilder>(builder);
    PrFormaTheme forma = prFormaThemeDefault();
    forma.scheme = PrFormaScheme(i.model.scheme);
    forma.density = PrFormaDensity(i.model.density);
    i.forma = prFormaCreate(forma);
    prFormaSetLocale(i.forma, prFormaLocaleFromApp(app));
    PrAppWindowDesc desc{
        .title = "Forma Features",
        .extent = {1280, 860},
        .minExtent = {900, 560},
        .decoration = PrAppWindowDecoration_Custom,
        .handler = {.context = &i, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &i.window) != PrStatus_Ok) {
        printError("forma_features: the window could not be created\n");
        prAppExit(i.app, 1);
        return false;
    }
    prAppWindowSetCapture(i.window, capture, &i);
    prUiSetWindow(i.ui, i.window);
    prAppWindowSetSemantics(i.window, prUiWindowSemantics, prUiWindowAct, i.ui);
    return true;
}

// Requests a frame of the window on a Wake event, which the device's ready callback sends.
void appEvent(void* context, PrApp*, const PrAppEvent* e) {
    FormaFeatures& i = featuresOf(context);
    if (prAppHostEvent(i.host, e))
        return;
    bool moved = e->kind == PrAppEventKind_LocaleChanged || e->kind == PrAppEventKind_TimeZoneChanged;
    if (moved)
        prFormaSetLocale(i.forma, prFormaLocaleFromApp(i.app));
    if ((e->kind == PrAppEventKind_Wake || moved) && i.window != nullptr)
        prAppWindowRequestFrame(i.window);
}

// Destroys what start and the frames created, in reverse order of creation. The device goes first, because nothing else
// holds its objects.
void shutdown(void* context, PrApp*) {
    FormaFeatures& i = featuresOf(context);
    closeGpu(i);
    prFormaDestroy(i.forma);
    destroy(i.builder);
    prTextureSourceRelease(i.model.picture);
    prUiDestroy(i.ui);
    prAppWindowDestroy(i.window);
    prLayoutPlayerDestroy(i.player);
    prLayoutCompositorDestroy(i.compositor);
    prLayoutTreeDestroy(i.tree);
    prTextureCacheDestroy(i.textures);
    prTextShaperDestroy(i.shaper);
    destroy(i.uiResources);
    prFontSetDestroy(i.fonts);
    prTaskPoolDestroy(i.pool);
    prAppHostDestroy(i.host);
    prCompressCodecSetDestroy(i.compress);
    prNetDestroy(i.net);
    prAppKeymapDestroy(i.keymap);
    prCommandRegistryDestroy(i.commands);
    prResourcesDestroy(i.resources);
    prFileSystemDestroy(i.files);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    static FormaFeatures features;
    // --page names the page that shows first, by its name in the sidebar's entries; --dark, --compact, --spacious,
    // --rtl choose what the bar would.
    for (int i = 1; i < argc; ++i) {
        PrStringView option = argv[i];
        if (option == "--dark")
            features.model.scheme = PrFormaScheme_Dark;
        if (option == "--compact")
            features.model.density = PrFormaDensity_Compact;
        if (option == "--spacious")
            features.model.density = PrFormaDensity_Spacious;
        if (option == "--rtl")
            features.model.direction = 1;
        for (const SidebarEntry& entry : kEntries) {
            if (option == "--page" && i + 1 < argc && PrStringView(argv[i + 1]) == entry.name)
                features.model.page = entry.page;
        }
    }
    PrApp* app = prAppCreate(PrAppBackend_Default, nullptr);
    if (app == nullptr) {
        printError("forma_features: the build has no platform application\n");
        return 1;
    }
    return prAppRun(app, PrAppHandler{.context = &features, .start = start, .event = appEvent, .shutdown = shutdown});
}
