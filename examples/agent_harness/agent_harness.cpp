// The agent harness example: the shape of an agent harness, on Claude Code's session transcripts.
//
// The window lists the sessions of every store in the user's home, and shows the conversation of the one selected: the
// user's messages, and the assistant's text, thinking and tool calls, each call with its result. The harness's own
// records, the context that it attached for the model and its events, show as one line each while Events is on, and
// open to their records as the file holds them. A session that is being written grows on screen as its file does, and
// the transcript follows its end while it shows its bottom. The composer takes a reply, which Return sends and
// Shift-Return breaks onto another line. A reply goes no further than the transcript, because the example runs no
// agent.
//
// The lists, the header and the composer are the kit's. The conversation is one HTML page (conversation.h), which the
// harness builds from C.
//
// main() starts the platform's application, whose callbacks compose the window: the GPU device and what the window
// draws with on it, the conversation's page, whose visuals' canvases are on the device, the layout tree and its
// compositor, the context and the kit, and the fonts that the example carries.

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_select.h"
#include "pr/ascii.h"
#include "pr/command.h"
#include "pr/compress.h"
#include "pr/compress_select.h"
#include "pr/count_of.h"
#include "pr/draw_cpu.h"
#include "pr/draw_display.h"
#include "pr/draw_renderer.h"
#include "pr/draw_renderer_backend.h"
#include "pr/draw_select.h"
#include "pr/file.h"
#include "pr/file_select.h"
#include "pr/float_convert.h"
#include "pr/font_bundle.h"
#include "pr/format.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/image.h"
#include "pr/image_select.h"
#include "pr/integer.h"
#include "pr/kit.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_choice.h"
#include "pr/kit_collection.h"
#include "pr/kit_dock.h"
#include "pr/kit_icon.h"
#include "pr/kit_input.h"
#include "pr/kit_panel.h"
#include "pr/kit_text.h"
#include "pr/kit_theme.h"
#include "pr/kit_window.h"
#include "pr/layout_compositor.h"
#include "pr/layout_tree.h"
#include "pr/min_max.h"
#include "pr/net_select.h"
#include "pr/print.h"
#include "pr/resource_select.h"
#include "pr/set.h"
#include "pr/sort.h"
#include "pr/string_ops.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/thread.h"
#include "pr/time.h"
#include "pr/time_zone.h"
#include "pr/time_zones.h"
#include "pr/ui.h"

#include "examples/agent_harness/conversation.h"
#include "examples/agent_harness/transcript.h"

namespace {

using namespace harness;

// How often the transcript shown reads what its file gained, in milliseconds.
constexpr double kFollowInterval = 500;

// The timers that follow the transcript's file, and that wake for the conversation's next task.
constexpr uint64_t kFollowTimer = 1;
constexpr uint64_t kTaskTimer = 2;

// The widest that the conversation stands, in px, as a reader's column.
constexpr float kColumnWidth = 820;

// The GPU objects that the window renders with: the device, its renderer, the display shader and the window's
// presenter. They are created once the device is ready. If the device is lost, all of them are destroyed and created
// again on a new device. The conversation's page exists only while the device does, because its visuals' canvases hold
// textures of the device.
struct Gpu {
    PrGpuDevice* PR_NULLABLE device = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrGpuDevice* PR_NULLABLE memory = nullptr;          // and the CPU renderer on it, for what the canvases read back
    PrDrawRenderer* PR_NULLABLE rasterizer = nullptr;
    PrDrawDisplay* PR_NULLABLE display = nullptr;
    PrDrawDisplayPresenter* PR_NULLABLE presenter = nullptr;
};

// The example's state and everything main composes for its window. `pool` creates the GPU device, so that the window
// shows before the device is ready.
struct Harness {
    PrClock* clock = nullptr;                   // the application's clock, which everything here runs on
    PrApp* app = nullptr;
    PrCommandRegistry* commands = nullptr;
    PrNet* PR_NULLABLE net = nullptr;           // only while automation is asked for
    PrCompressCodecSet* compress = nullptr;
    PrAppHost* host = nullptr;
    PrFileSystem* PR_NULLABLE files = nullptr;
    PrResources* PR_NULLABLE resources = nullptr;
    PrAppWindow* PR_NULLABLE window = nullptr;
    PrTaskPool* PR_NULLABLE pool = nullptr;
    PrFontSet* PR_NULLABLE fonts = nullptr;
    PrTextShaper* shaper = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrLayoutPlayer* player = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    Gpu gpu;
    Array<Store> stores;
    Array<SessionInfo> sessions;
    uint32_t store = kNone;         // the store whose sessions the list shows, or every store's
    Array<uint32_t> listed;         // the sessions that the list shows, in its order
    PrKitSelection selection{};     // the list's cursor, by row of `listed`
    uint32_t shown = kNone;         // the session shown
    Transcript transcript;
    Conversation conversation;        // the page that shows the transcript
    PrTextFont* font = nullptr;       // what the conversation sets its text in
    bool events = false;              // the harness's records show
    String draft;
    Array<String> unsent;           // replies that the composer sent, which go no further
    float split[2] = {0.24f, 0.76f};
    float sideSplit[2] = {0.65f, 0.35f}; // the session list over the tree of agents
    Array<AgentInfo> agents;             // the subagents of the session shown
    uint32_t agent = kNone;              // the agent whose transcript shows, or kNone for the session's
    Set<uint32_t> folded;                // the rows of the tree that are closed, by agent, kNone for the session
    PrKitSelection agentSelection{};
};

Harness& harnessOf(void* context) {
    return *static_cast<Harness*>(context);
}

// Returns the name that the list gives a store: its configuration directory's name after ".claude-", or "default" for
// ~/.claude.
PrStringView storeLabel(const Store& store) {
    PrStringView name = store.name;
    if (prStringStartsWith(name, ".claude-"))
        return prStringFrom(name, 8);
    return name == ".claude" ? PrStringView("default") : name;
}

// Returns how long before `now` `time` was, in the largest whole unit.
String agoOf(PrTimeSystem time, PrTimeSystem now) {
    double seconds = max(0.0, prTimeSystemMilliseconds(time, now) / 1000);
    if (seconds < 60)
        return String("now");
    if (seconds < 3600)
        return format("{}m", uint32_t(seconds / 60));
    if (seconds < 86400)
        return format("{}h", uint32_t(seconds / 3600));
    return format("{}d", uint32_t(seconds / 86400));
}

// Shows the transcript of agent `agent` of the session shown, or the session's own for kNone.
void showAgent(Harness& h, uint32_t agent) {
    if (h.shown == kNone)
        return;
    h.agent = agent < h.agents.count() ? agent : kNone;
    h.unsent.clear();
    h.conversation.clear();
    h.transcript.load(h.files, h.agent != kNone ? h.agents[h.agent].path : h.sessions[h.shown].path);
}

// Shows the session at `index` of the list, with its tree of agents.
void showSession(Harness& h, uint32_t index) {
    if (index == h.shown || index >= h.sessions.count())
        return;
    h.shown = index;
    h.agents = listAgents(h.files, h.sessions[index].path);
    h.folded.clear();
    showAgent(h, kNone);
}

// ---------------------------------------------------------------------------------------------------------------------
// The session list

// Creates the choice of the store whose sessions the list shows, or every store's, and lists those sessions.
void chooseStore(Harness& h, PrKit* kit, PrLayoutNode pane) {
    PrLayoutNode bar = prKitBox(kit, pane, {}, {.padding = prKitEdgesXY(6, 8)});
    PrLayoutNode stores = prKitSegmented(kit, bar, {}, {});
    for (uint32_t i = kNone; i == kNone || i < h.stores.count(); ++i) {
        PrStringView label = i == kNone ? PrStringView("all") : storeLabel(h.stores[i]);
        if (prKitActivated(kit, prKitSegment(kit, stores, {.label = label, .selected = h.store == i})))
            h.store = i;
    }
    h.listed.clear();
    for (uint32_t i = 0; i < h.sessions.count(); ++i) {
        if (h.store == kNone || h.sessions[i].store == h.store)
            h.listed.push(i);
    }
    // The cursor stays on the session shown while the list changes around it.
    uint32_t row = h.listed.find(h.shown);
    if (row != kArrayMissing)
        h.selection = PrKitSelection{.anchor = row, .lead = row};
}

void buildSessions(Harness& h, PrKit* kit, PrLayoutNode pane) {
    char meta[32];
    PrLayoutNode header = prKitPanelHeader(kit, pane, {.title = "SESSIONS"});
    chooseStore(h, kit, pane);
    prKitLabel(kit, header, {.text = formatToBuffer(Span(meta), "{}", h.listed.count())}, {
        .role = PrKitTextRole_Meta,
        .tone = PrKitTone_Faint,
    });
    PrLayoutNode view = prKitListView(kit, pane, {.count = h.listed.count(), .selection = &h.selection}, {
        .rowHeight = 24,
        .place = {.flex = PrKitFlex_Fill},
    });
    PrKitRowWindow window = prKitListWindow(kit, view);
    for (uint32_t row = window.first; row < window.first + window.count; ++row) {
        uint32_t index = h.listed[row];
        const SessionInfo& session = h.sessions[index];
        PrLayoutNode node = prKitListRow(kit, view, {.index = row, .item = index, .selected = index == h.shown});
        PrStringView title = session.title.isEmpty() ? PrStringView("Untitled") : session.title.view();
        prKitRowLabel(kit, node, {.text = title}, PrKitTone_Auto);
        String ago = agoOf(session.modified, prClockSystemNow(h.clock));
        if (h.store == kNone)
            ago = format("{}  {}", storeLabel(h.stores[session.store]), ago);
        prKitRowMeta(kit, node, {.text = ago});
    }
    // The rows report their clicks as they are created, so the edit is read after them.
    PrKitSelectionEdit edit{};
    if (prKitSelectionEdited(kit, view, &edit) && h.selection.lead < h.listed.count())
        showSession(h, h.listed[h.selection.lead]);
}

// ---------------------------------------------------------------------------------------------------------------------
// The conversation

// Creates the composer: a text area that Return sends from, and Shift-Return breaks onto another line.
void buildComposer(Harness& h, PrKit* kit, PrLayoutNode parent) {
    PrLayoutNode composer = prKitPanel(kit, parent, {}, {
        .box = {
            .direction = PrKitDirection_Row,
            .align = PrKitAlign_End,
            .gap = 6,
            .padding = prKitEdgesAll(8),
            .place = {.width = prKitPercent(100), .maxWidth = prKitPx(kColumnWidth), .align = PrKitAlign_Center},
        },
        .background = PrKitBackground_Raised,
        .rules = PrKitRuleFlag_All,
    });
    // Return is the composer's, ahead of the text area, which keeps Shift-Return.
    bool send = prUiKeyCaptured(kit->ui, composer, PrAppKey_Enter, 0);
    PrKitButtonStyle ghost{.variant = PrKitButtonVariant_Ghost};
    prKitButton(kit, composer, {.icon = PrIconKind_Plus}, ghost);
    PrLayoutNode area = prKitTextArea(kit, composer, {.text = h.draft, .placeholder = "Reply", .rows = 2}, {});
    PrKitPlace grow{.flex = PrKitFlex_Grow};
    prKitPlace(kit, area, grow);
    PrStringView text{};
    if (prKitTextChanged(kit, area, &text))
        h.draft = text;
    send = prKitActivated(kit, prKitButton(kit, composer, {.icon = PrIconKind_ArrowRight}, ghost)) || send;
    if (send && !h.draft.isEmpty()) {
        h.unsent.push(move(h.draft));
        h.draft.clear();
    }
}

void buildConversation(Harness& h, PrKit* kit, PrLayoutNode pane) {
    const Transcript& t = h.transcript;
    PrLayoutNode header = prKitPanel(kit, pane, {}, {
        .box = {.direction = PrKitDirection_Row, .align = PrKitAlign_Center, .gap = 10, .padding = prKitEdgesXY(8, 14)},
        .background = PrKitBackground_Header,
        .rules = PrKitRuleFlag_Bottom,
    });
    PrStringView title = "No session";
    if (h.agent != kNone)
        title = !h.agents[h.agent].description.isEmpty() ? h.agents[h.agent].description : h.agents[h.agent].agentType;
    else if (!t.title.isEmpty())
        title = t.title;
    else if (h.shown != kNone)
        title = h.sessions[h.shown].title;
    PrLayoutNode heading = prKitLabel(kit, header, {.text = title}, {
        .role = PrKitTextRole_Heading,
        .wrap = PrKitWrap_Clip,
    });
    PrKitPlace grow{.flex = PrKitFlex_Grow};
    prKitPlace(kit, heading, grow);
    if (h.shown != kNone) {
        const SessionInfo& session = h.sessions[h.shown];
        char meta[64];
        prKitLabel(kit, header, {.text = h.stores[session.store].name}, {
            .role = PrKitTextRole_Meta,
            .tone = PrKitTone_Faint,
            .wrap = PrKitWrap_Nowrap,
        });
        prKitLabel(kit, header, {
            .text = formatToBuffer(Span(meta), "{} messages, {:.1f} MB", t.conversation.count(),
                double(session.size) / (1024 * 1024)),
        }, {.role = PrKitTextRole_Meta, .tone = PrKitTone_Faint, .wrap = PrKitWrap_Nowrap});
    }
    prKitToggle(kit, header, {.value = &h.events, .label = "Events"}, {});

    // The conversation's page fills the pane between the header and the composer, and scrolls itself.
    h.conversation.setTheme(kit->theme);
    h.conversation.show(ConversationModel{.transcript = &t, .events = h.events, .unsent = h.unsent.span()});
    h.conversation.place(kit, pane, 1);

    PrLayoutNode footer = prKitBox(kit, pane, {}, {.padding = prKitEdgesXY(10, 16)});
    buildComposer(h, kit, footer);
}

// ---------------------------------------------------------------------------------------------------------------------
// The tree of agents

// Creates the tree of the session's agents: the session, and under it the agents that it spawned, each over the agents
// that it spawned in turn. Selecting a row shows its transcript.
void buildAgents(Harness& h, PrKit* kit, PrLayoutNode pane) {
    char meta[32];
    prKitPanelHeader(kit, pane, {.title = "AGENTS", .meta = formatToBuffer(Span(meta), "{}", h.agents.count())});
    // The rows that show: the session's, and each agent's whose ancestors are open, with the agent of each row.
    Array<PrKitTreeItem> rows;
    Array<uint32_t> agentOf;
    rows.push(PrKitTreeItem{.depth = 0, .hasChildren = !h.agents.isEmpty(), .open = !h.folded.contains(kNone)});
    agentOf.push(kNone);
    for (uint32_t i = 0; i < h.agents.count(); ++i) {
        bool shown = !h.folded.contains(kNone);
        for (uint32_t at = h.agents[i].parent; shown && at != kNone; at = h.agents[at].parent)
            shown = !h.folded.contains(at);
        if (!shown)
            continue;
        bool children = i + 1 < h.agents.count() && h.agents[i + 1].parent == i;
        rows.push(PrKitTreeItem{.depth = h.agents[i].depth, .hasChildren = children, .open = !h.folded.contains(i)});
        agentOf.push(i);
    }
    // The cursor stays on the transcript shown.
    uint32_t row = agentOf.find(h.agent);
    if (row != kArrayMissing)
        h.agentSelection = PrKitSelection{.anchor = row, .lead = row};
    PrLayoutNode view = prKitTreeView(kit, pane, {
        .count = rows.count(),
        .selection = &h.agentSelection,
        .items = rows.data(),
    }, {.rowHeight = 24, .place = {.flex = PrKitFlex_Fill}});
    PrKitRowWindow window = prKitListWindow(kit, view);
    for (uint32_t r = window.first; r < window.first + window.count; ++r) {
        uint32_t agent = agentOf[r];
        PrLayoutNode node = prKitTreeRow(kit, view, {.index = r, .item = uint64_t(agent) + 1, .selected = agent == h.agent});
        if (agent == kNone) {
            prKitRowLabel(kit, node, {.text = "Session"}, PrKitTone_Auto);
            continue;
        }
        const AgentInfo& info = h.agents[agent];
        PrStringView label = !info.description.isEmpty() ? info.description.view() : info.agentType.view();
        prKitRowLabel(kit, node, {.text = label}, PrKitTone_Auto);
        prKitRowMeta(kit, node, {.text = info.agentType});
    }
    // The rows report their clicks and folds as they are created, so both are read after them.
    PrKitTreeFold fold{};
    if (prKitFolded(kit, view, &fold) && fold.row < agentOf.count()) {
        if (fold.open)
            h.folded.erase(agentOf[fold.row]);
        else
            h.folded.add(agentOf[fold.row]);
    }
    PrKitSelectionEdit edit{};
    if (prKitSelectionEdited(kit, view, &edit) && h.agentSelection.lead < agentOf.count() &&
            agentOf[h.agentSelection.lead] != h.agent)
        showAgent(h, agentOf[h.agentSelection.lead]);
}

// Declares a round: the window's root, and the sessions, the agents and the conversation in its content.
void build(void* context, PrUi*, const PrUiRound*) {
    Harness& h = harnessOf(context);
    PrKit* kit = h.kit;
    PrLayoutNode root = prKitWindow(kit, {}).content;
    PrLayoutNode split = prKitSplit(kit, root, {.count = 2, .weights = h.split}, {
        .direction = PrKitDirection_Row,
        .minShare = 0.12f,
        .place = {.flex = PrKitFlex_Fill},
    });
    PrLayoutNode side = prKitSplit(kit, prKitSplitPane(kit, split, 0), {.count = 2, .weights = h.sideSplit}, {
        .direction = PrKitDirection_Column,
        .minShare = 0.15f,
        .place = {.flex = PrKitFlex_Fill},
    });
    buildSessions(h, kit, prKitSplitPane(kit, side, 0));
    buildAgents(h, kit, prKitSplitPane(kit, side, 1));
    buildConversation(h, kit, prKitSplitPane(kit, split, 1));
}

// ---------------------------------------------------------------------------------------------------------------------
// The application

// Returns a font set of the fonts bundled among `resources`, or prints an error and returns null if the bundles cannot
// be installed.
PrFontSet* PR_NULLABLE makeFonts(PrResources* resources) {
    PrFontSet* fonts = prFontSetCreate(nullptr);
    const PrFontBundle bundles[] = {PrFontBundle_Complete};
    if (prFontBundleInstall(fonts, resources, bundles, uint32_t(countOf(bundles))) != 0)
        return fonts;
    printError("agent_harness: the font bundles among its resources could not be installed\n");
    prFontSetDestroy(fonts);
    return nullptr;
}

// Prints `message` and stops the application with a failure.
void fail(Harness& h, PrStringView message) {
    printError("agent_harness: {}\n", message);
    prAppExit(h.app, 1);
}

// Closes the conversation's page, whose canvases hold textures of the device, then destroys the device and every object
// created on it.
void closeGpu(Harness& h) {
    h.conversation.setWindow(nullptr);
    h.conversation.closePage();
    prDrawDisplayPresenterDestroy(h.gpu.presenter);
    prDrawDisplayDestroy(h.gpu.display);
    prDrawRendererDestroy(h.gpu.rasterizer);
    prGpuDeviceDestroy(h.gpu.memory);
    prDrawRendererDestroy(h.gpu.renderer);
    prGpuDeviceDestroy(h.gpu.device);
    h.gpu = Gpu{};
}

// Returns true if the window can render. Creates the device on the pool if there is none, or replaces a lost one. Once
// the device is ready, creates the renderer, the display shader and the presenter, and the conversation's page, which
// the next round fills with the transcript. The device's ready callback wakes the application, whose Wake event
// requests a frame. A device that fails before the window rendered with it, or that cannot render to the window, stops
// the application.
bool openGpu(Harness& h) {
    Gpu& gpu = h.gpu;
    if (gpu.device != nullptr && prGpuDeviceIsReady(gpu.device) && prGpuDeviceIsLost(gpu.device)) {
        if (gpu.presenter == nullptr) {
            fail(h, "no GPU device to render with");
            return false;
        }
        closeGpu(h);
    }
    if (gpu.device == nullptr) {
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.pool = h.pool;
        options.ready = [](void* PR_NULLABLE context, PrGpuDevice*) { prAppWake(static_cast<PrApp*>(context)); };
        options.readyContext = h.app;
        gpu.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
        if (gpu.device == nullptr) {
            fail(h, "no GPU device to render with");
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
            fail(h, "the GPU device has no renderer");
            return false;
        }
        gpu.memory = prGpuDeviceCreate(PrGpuBackend_Memory, nullptr);
        PrDrawExecutor* cpu = nullptr;
        if (gpu.memory != nullptr && prDrawCpuCreate(gpu.memory, nullptr, &cpu) == PrStatus_Ok)
            prDrawRendererCreate(cpu, nullptr, &gpu.rasterizer);
        gpu.display = prDrawDisplayCreate(gpu.device);
        h.conversation.openPage(h.font, h.shaper, gpu.renderer, gpu.rasterizer, h.compositor);
        h.conversation.setWindow(h.window);
    }
    PrDrawDisplayPresenterDesc desc{
        .renderer = gpu.renderer,
        .display = gpu.display,
        .surface = prAppWindowSurface(h.window),
        .swapChain = {.intent = PrGpuSwapChainIntent_Sdr},
    };
    PrStatus status = prDrawDisplayPresenterCreate(&desc, &gpu.presenter);
    if (status == PrStatus_NotSupported)
        fail(h, "the GPU device cannot render to the window");
    return status == PrStatus_Ok;
}

// Runs the conversation's due tasks and the UI's rounds, then requests the next frame at once if a task is due, or a
// timer for when the next one is. Records the compositor's frame at the display's pixel ratio, and renders it into the
// window cleared to the scene's canvas color.
PrAppOutput frame(void* context, PrAppWindow*, const PrAppFrame* f) {
    Harness& h = harnessOf(context);
    // Until its device is ready, the window shows nothing of the application.
    if (!openGpu(h))
        return PrAppOutput{.settling = true};
    // Waits for the swap chain before building the frame, so that the frame reflects the latest input.
    prDrawDisplayPresenterWait(h.gpu.presenter);
    prKitSetStudioPalette(h.kit, f->preferences.colorScheme);
    h.conversation.setDisplay(f->display, f->preferences);
    h.conversation.runTasks();
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(f);
    prUiFrame(h.ui, &desc, build, &h);
    double next = h.conversation.nextTask();
    if (next > 0)
        prAppTimerSet(h.app, kTaskTimer, next, 0);
    else if (next == 0)
        prUiRequestFrame(h.ui);
    float ratio = f->display.pixelRatio;
    PrDrawPlay play{};
    PrColor16 canvas = prLayoutCompositorPlay(h.compositor, 0, prAffine2Scale(PrVec2{ratio, ratio}), h.player, &play);
    PrDrawDisplayPresentDesc present{
        .play = &play,
        .extent = prAppFrameTargetExtent(f),
        .clear = canvas,
        .display = f->display.color,
    };
    PrStatus presented = prDrawDisplayPresenterPresent(h.gpu.presenter, &present);
    PrAppOutput output = prUiOutput(h.ui);
    // A frame whose pipelines compile shows the frame before, and the window asks for another.
    if (presented == PrStatus_Pending) {
        output.wantsFrame = true;
        output.settling = true;
    }
    return output;
}

bool open(void*, PrAppWindow* window, const PrAppFrame*) {
    prAppWindowRequestFrame(window);
    return true;
}

// Passes the event to the UI context. A request to close the window stops the harness.
void event(void* context, PrAppWindow* window, const PrAppEvent* e) {
    Harness& h = harnessOf(context);
    if (e->kind == PrAppEventKind_CloseRequested) {
        prAppStop(h.app);
        return;
    }
    prUiPushEvent(h.ui, kPrUiViewportMain, e);
    prAppWindowRequestFrame(window);
}

// Gives the conversation the system's time zone: the zone that the platform names, or UTC where it names none of the
// database's.
void setTimeZone(Harness& h) {
    PrTextBuffer name = {};
    prAppTimeZone(h.app, &name);
    PrTimeZone zone = prTimeZoneFromName(prTextBufferView(&name), nullptr);
    prTextBufferReset(&name);
    h.conversation.setTimeZone(zone != kPrTimeZoneMissing ? zone : PrTimeZone(PrTimeZone_UTC));
}

// Captures the window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    PrDrawDisplayPresenter* presenter = static_cast<Harness*>(context)->gpu.presenter;
    if (presenter != nullptr)
        prDrawDisplayPresenterRequestCapture(presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

// Opens the system's file system and the program's resources, and lists the stores' sessions. Returns false, having
// said why, if the build has no file system or the program no resources.
bool openFiles(Harness& h) {
    h.files = prFileSystemCreate(PrFileBackend_Default);
    if (h.files == nullptr) {
        printError("agent_harness: the build has no file system\n");
        return false;
    }
    h.resources = prResourcesCreate(PrResourceBackend_Default);
    if (h.resources == nullptr) {
        printError("agent_harness: the program has no resources\n");
        return false;
    }
    h.stores = findStores(h.files);
    h.sessions = listSessions(h.files, h.stores);
    return true;
}

// Closes what openFiles opened, and the transcript read from the files.
void closeFiles(Harness& h) {
    h.transcript.clear();
    prResourcesDestroy(h.resources);
    h.resources = nullptr;
    prFileSystemDestroy(h.files);
    h.files = nullptr;
}

// Creates the file system and the resources, the host, the pool, the fonts, the layout tree, the compositor, the UI
// context and the kit, the font of the conversation's text, and the window, whose first frame creates the GPU device
// and the conversation's page. Follows the transcript's file, has the conversation's tasks wake the application and its
// replies go to the composer's, and shows the first session.
bool start(void* context, PrApp* app) {
    Harness& h = harnessOf(context);
    h.app = app;
    h.clock = prAppClock(app);
    h.conversation.start(h.clock);
    if (!openFiles(h)) {
        prAppExit(app, 1);
        return false;
    }
    h.commands = prCommandRegistryCreate();
    h.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default, h.clock) : nullptr;
    h.compress = prCompressCodecSetCreateDefault();
    PrAppHostDesc hostDesc{
        .app = app,
        .clock = h.clock,
        .name = "agent_harness",
        .commands = h.commands,
        .net = h.net,
        .files = h.files,
        .compress = h.compress,
    };
    h.host = prAppHostCreate(&hostDesc);
    h.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    h.fonts = makeFonts(h.resources);
    if (h.fonts == nullptr) {
        prAppExit(h.app, 1);
        return false;
    }
    h.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc treeDesc{.shaper = h.shaper};
    h.tree = prLayoutTreeCreate(&treeDesc);
    // The compositor runs on the application's clock, whose time PrAppFrame::time carries.
    PrLayoutCompositorDesc compositorDesc{.clock = h.clock, .canvasFilled = true};
    h.compositor = prLayoutCompositorCreate(&compositorDesc);
    h.player = prLayoutPlayerCreate();
    PrUiDesc uiDesc{.tree = h.tree, .compositor = h.compositor};
    h.ui = prUiCreate(&uiDesc);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, h.fonts);
    h.kit = prKitCreate(h.ui, &theme);
    PrTextFontDesc font{.set = h.fonts, .style = prFontStyleDefault()};
    h.font = prTextFontCreate(&font);
    prAppTimerSet(h.app, kFollowTimer, kFollowInterval, kFollowInterval);
    h.conversation.setHost([](void* PR_NULLABLE c) { prAppWake(harnessOf(c).app); },
        [](void* PR_NULLABLE c, PrStringView text) { harnessOf(c).unsent.push(String(text)); }, &h);
    setTimeZone(h);
    if (!h.sessions.isEmpty()) {
        h.selection = PrKitSelection{};
        showSession(h, 0);
    }
    PrAppWindowDesc desc{
        .title = "Harness",
        .extent = {1440, 900},
        .handler = {.context = &h, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &h.window) != PrStatus_Ok) {
        printError("agent_harness: the window could not be created\n");
        prAppExit(h.app, 1);
        return false;
    }
    prAppWindowSetCapture(h.window, capture, &h);
    prUiSetWindow(h.ui, h.window);
    prAppWindowSetSemantics(h.window, prUiWindowSemantics, prUiWindowAct, h.ui);
    return true;
}

// Reads what was appended to the transcript's file, and requests a frame if the transcript changed, a task of the
// conversation is due, or the device became ready. Follows the system's time zone.
void appEvent(void* context, PrApp*, const PrAppEvent* e) {
    Harness& h = harnessOf(context);
    if (prAppHostEvent(h.host, e))
        return;
    if (e->kind == PrAppEventKind_TimeZoneChanged)
        setTimeZone(h);
    if (h.window == nullptr)
        return;
    bool follow = e->kind == PrAppEventKind_Timer && e->tag == kFollowTimer && h.transcript.refresh();
    bool task = e->kind == PrAppEventKind_Wake || (e->kind == PrAppEventKind_Timer && e->tag == kTaskTimer);
    if (follow || task)
        prAppWindowRequestFrame(h.window);
}

// Destroys the window's objects in reverse order of creation. The device and the conversation's page go first, before
// the font that the page uses.
void shutdown(void* context, PrApp*) {
    Harness& h = harnessOf(context);
    closeGpu(h);
    prTextFontRelease(h.font);
    h.font = nullptr;
    prKitDestroy(h.kit);
    prUiDestroy(h.ui);
    prAppWindowDestroy(h.window);
    h.window = nullptr;
    prLayoutPlayerDestroy(h.player);
    prLayoutCompositorDestroy(h.compositor);
    prLayoutTreeDestroy(h.tree);
    prTextShaperDestroy(h.shaper);
    prFontSetDestroy(h.fonts);
    prTaskPoolDestroy(h.pool);
    prAppHostDestroy(h.host);
    prCompressCodecSetDestroy(h.compress);
    prNetDestroy(h.net);
    prCommandRegistryDestroy(h.commands);
    h.conversation.stop();
    closeFiles(h);
}

} // namespace

int main() {
    prCrashHandler();
    static Harness h;
    PrApp* app = prAppCreate(PrAppBackend_Default, nullptr);
    if (app == nullptr) {
        printError("agent_harness: the build has no platform application\n");
        return 1;
    }
    return prAppRun(app, PrAppHandler{.context = &h, .start = start, .event = appEvent, .shutdown = shutdown});
}
