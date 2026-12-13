// Prax Merge: a comparison of two files, or a merge of two files that each changed a base, in a window.
//
// main() runs the platform's application. Its callbacks create the window and what it shows: Studio's text editor
// (pr/text_editor.h) under a menu bar of its commands, and a status line. They also create what the window renders
// with: the GPU device, a texture cache for SVG and bitmap glyphs such as emoji, the layout tree and compositor, the UI
// context and the kit.
//
// Usage: merge [--trace] old new
//        merge [--trace] base left right result
//
// A comparison shows the old file beside the new, each editable. A merge shows the left side, the result and the right
// side, and the base on request (Merge > Show Base). The result starts as the merge of the sides, each conflict between
// diff3 markers, and is written to the result's file before the window opens. The merge exits with status 0 if the
// result's file marks no conflicts once the window closes, and with status 1 otherwise, so that a tool that trusts the
// exit status keeps an unresolved merge unresolved. --trace prints the times of each frame that takes long.
//
// Git runs it as a difftool and a mergetool with:
//
//     [difftool "prax"]
//         cmd = merge "$LOCAL" "$REMOTE"
//     [mergetool "prax"]
//         cmd = merge "$BASE" "$LOCAL" "$REMOTE" "$MERGED"
//         trustExitCode = true
//
// Perforce runs it as P4DIFF, with the old file and the new, and as P4MERGE, with the base, theirs, yours and the
// result, so that the left side is theirs.

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_keymap.h"
#include "pr/app_select.h"
#include "pr/assert.h"
#include "pr/command.h"
#include "pr/compress_select.h"
#include "pr/count_of.h"
#include "pr/draw_display.h"
#include "pr/draw_glyph.h"
#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/file.h"
#include "pr/file_select.h"
#include "pr/font_bundle.h"
#include "pr/font_select.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/image_select.h"
#include "pr/kit.h"
#include "pr/kit_command.h"
#include "pr/kit_menu.h"
#include "pr/kit_text.h"
#include "pr/kit_theme.h"
#include "pr/kit_window.h"
#include "pr/layout_compositor.h"
#include "pr/layout_query.h"
#include "pr/layout_tree.h"
#include "pr/net_select.h"
#include "pr/print.h"
#include "pr/resource_select.h"
#include "pr/string.h"
#include "pr/string_view.h"
#include "pr/svg_glyph.h"
#include "pr/syntax.h"
#include "pr/syntax_select.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/text_editor.h"
#include "pr/text_font.h"
#include "pr/text_select.h"
#include "pr/texture_cache.h"
#include "pr/time.h"
#include "pr/ui.h"
#include "pr/ui_command.h"

#include "apps/merge/merge.h"

using namespace merge;

namespace {

// The height of the status line, in px, and the times of a frame that --trace reports, in milliseconds.
constexpr float kStatusHeight = 24;
constexpr double kTraceSlowFrame = 16;
constexpr double kTraceLongGap = 100;

// A menu of the menu bar: the ids of its commands in order, with an empty id for a separator.
struct Menu {
    PrStringView title;
    Array<PrStringView> items;
};

// The GPU objects that the window renders with: the device, its renderer, the display shader and the window's
// presenter. They are created once the device is ready. If the device is lost, all of them are destroyed and created
// again on a new device. The texture cache realizes textures on the device while the device exists.
struct Gpu {
    PrGpuDevice* PR_NULLABLE device = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrDrawDisplay* PR_NULLABLE display = nullptr;
    PrDrawPresenter* PR_NULLABLE presenter = nullptr;
};

// The merge and everything main composes for its window. `chrome` holds the title bar, safe area and backdrop that the
// last frame reported, for the round that builds the window's root (prKitWindow). `pool` creates the GPU device, so
// that the window shows before the device is ready. For --trace, `lastFrame` is when the last frame ended, and
// `firstEvent` is when the oldest event that no frame has taken arrived.
struct MergeApp {
    Invocation invocation;

    PrApp* app = nullptr;
    PrCommandRegistry* commands = nullptr;
    PrNet* PR_NULLABLE net = nullptr;           // only while automation is asked for
    PrAppHost* host = nullptr;
    PrFileSystem* PR_NULLABLE files = nullptr;
    PrResources* PR_NULLABLE resources = nullptr;
    PrAppWindow* PR_NULLABLE window = nullptr;
    PrTaskPool* PR_NULLABLE pool = nullptr;
    PrCompressCodecSet* PR_NULLABLE compress = nullptr;
    PrImageCodecSet* PR_NULLABLE images = nullptr;
    PrFontSet* PR_NULLABLE fonts = nullptr;
    PrFontSystem* PR_NULLABLE system = nullptr;
    PrTextShaper* shaper = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrDrawList* list = nullptr;
    PrTextureCache* textures = nullptr;
    PrDrawGlyphDecoder* glyphs = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    Gpu gpu;
    PrKitWindow chrome{};
    PrVec2 extent{};                            // the viewport extent of the last frame, in px
    PrTimePerf lastFrame{};
    PrTimePerf firstEvent{};

    PrTextFont* PR_NULLABLE font = nullptr;
    PrSyntaxRegistry* languages = nullptr;
    PrAppKeymap* keymap = nullptr;
    PrTextEditor* PR_NULLABLE editor = nullptr;
    PrTextEditorDocument* result = nullptr;     // the result document of a merge, or null for a comparison

    Array<Menu> menus;
    PrLayoutNode menuBar = kPrLayoutNodeNone;
    float menuHeight = 0;                       // the menu bar's height at the last layout
    bool menuOpen = false;                      // true if a menu was open in the last round
};

MergeApp& appOf(void* context) {
    return *static_cast<MergeApp*>(context);
}

// A menu of `items`.
template <uint32_t N>
Menu menuOf(PrStringView title, const PrStringView (&items)[N]) {
    return Menu{title, Array<PrStringView>(items)};
}

// A default binding of a chord to a command, the merge's own or the application's.
struct DefaultBinding {
    const char* chord;
    const char* command;
};

// The merge's default bindings, beside the editor's.
constexpr DefaultBinding kBindings[] = {{"Cmd Enter", "merge.finish"}, {"Cmd Q", "app.quit"}};

// Adds one of the merge's own commands.
void addCommand(MergeApp& m, const char* id, const char* title, PrCommandRunFn run, PrCommandStateFn state = nullptr) {
    PrCommandDesc desc{.id = id, .title = title, .category = "Merge", .run = run, .state = state, .context = &m};
    prCommandRegistryAdd(m.commands, &desc);
}

// Returns true if the merge's result marks no conflicts, as of the last frame.
bool resolved(const MergeApp& m) {
    PrTextEditorDiff* diff = prTextEditorShownDiff(m.editor);
    return m.result != nullptr && diff != nullptr && prTextEditorDiffConflictCount(diff) == 0;
}

// Makes the editor with the languages and the commands of the merge, and the menus.
void openEditor(MergeApp& m) {
    m.compress = prCompressCodecSetCreateDefault();
    m.keymap = prAppKeymapCreate();
    m.languages = prSyntaxRegistryCreateDefault();
    PrTextEditorDesc desc{
        .ui = m.ui,
        .font = m.font,
        .app = m.app,
        .fs = m.files,
        .languages = m.languages,
        .commands = m.commands,
        .keymap = m.keymap,
    };
    m.editor = prTextEditorCreate(&desc);
    addCommand(m, "merge.finish", "Save and Finish", [](void* c, PrCommandCall*) {
        MergeApp& app = appOf(c);
        if (resolved(app) && prTextEditorDocumentSave(app.result) == PrStatus_Ok)
            prAppStop(app.app);
    }, [](void* c) -> PrCommandStateFlags { return resolved(appOf(c)) ? 0 : PrCommandStateFlag_Disabled; });
    for (const DefaultBinding& binding : kBindings)
        prAppKeymapBind(m.keymap, binding.chord, binding.command, "", PrAppKeyBindingKind_Normal);
    m.menus.push(menuOf("File", {"file.save", "merge.finish", "", "app.quit"}));
    m.menus.push(menuOf("Edit", {
        "edit.undo", "edit.redo", "", "edit.cut", "edit.copy", "edit.paste", "", "edit.selectAll",
    }));
    m.menus.push(menuOf("Compare", {
        "diff.nextChange", "diff.previousChange", "", "diff.toggleSync", "diff.clearSyncs",
    }));
    if (m.invocation.task == Task_Merge) {
        m.menus.push(menuOf("Merge", {
            "merge.nextConflict", "merge.previousConflict", "", "merge.takeLeft", "merge.takeRight",
            "merge.takeLeftThenRight", "merge.takeRightThenLeft", "merge.takeBase", "", "merge.toggleBase",
        }));
    }
}

void closeEditor(MergeApp& m) {
    prTextEditorDestroy(m.editor);
    prSyntaxRegistryDestroy(m.languages);
    prAppKeymapDestroy(m.keymap);
    m.editor = nullptr;
}

// Opens a file as a document, which the user may edit unless `readOnly`.
PrTextEditorDocument* openFile(MergeApp& m, PrStringView path, bool readOnly) {
    PrTextEditorDocumentDesc desc{.path = path, .readOnly = readOnly};
    PrTextEditorDocument* document = nullptr;
    if (prTextEditorDocumentCreate(m.editor, &desc, &document) != PrStatus_Ok)
        printError("merge: cannot read {}\n", path);
    return document;
}

// Opens the documents of the invocation and shows their comparison. Returns false if a file cannot be read or written.
bool openTask(MergeApp& m) {
    const Invocation& task = m.invocation;
    if (task.task == Task_Compare) {
        PrTextEditorDocument* old = openFile(m, task.old, false);
        PrTextEditorDocument* young = old != nullptr ? openFile(m, task.young, false) : nullptr;
        if (young == nullptr)
            return false;
        prTextEditorDiffCreate(m.editor, old, young);
        return true;
    }
    MergedText merged;
    if (!mergeFiles(m.files, task.base, task.left, task.right, &merged)) {
        printError("merge: cannot read {}, {} or {}\n", task.base, task.left, task.right);
        return false;
    }
    PrStringView text = merged.text;
    if (!prFileWrite(m.files, task.result, prStringBytes(text))) {
        printError("merge: cannot write {}\n", task.result);
        return false;
    }
    PrTextEditorDocument* base = openFile(m, task.base, true);
    PrTextEditorDocument* left = base != nullptr ? openFile(m, task.left, true) : nullptr;
    PrTextEditorDocument* right = left != nullptr ? openFile(m, task.right, true) : nullptr;
    m.result = right != nullptr ? openFile(m, task.result, false) : nullptr;
    if (m.result == nullptr)
        return false;
    PrTextEditorDiffMergeDesc desc{.base = base, .left = left, .right = right, .result = m.result};
    prTextEditorDiffCreateMerge(m.editor, &desc);
    return true;
}

// The status line: the shown document's file and state, the caret, the conflicts that remain, and what the editor last
// had to say.
String statusLine(MergeApp& m) {
    PrTextEditorDocument* document = prTextEditorShown(m.editor);
    if (document == nullptr)
        return "no document";
    PrTextEditorDocumentInfo info = prTextEditorDocumentInfo(document);
    PrTextViewInfo view = prTextViewInfo(prTextEditorDocumentView(document));
    PrStringView state = info.edited ? "edited" : "saved";
    if (info.loading)
        state = "loading";
    String line = format("{}   {}  Ln {}, Col {}", prTextEditorDocumentPath(document), state, view.caret.line + 1,
        view.caret.column + 1);
    PrTextEditorDiff* diff = prTextEditorShownDiff(m.editor);
    if (diff != nullptr && prTextEditorDiffIsMerge(diff)) {
        uint32_t conflicts = prTextEditorDiffConflictCount(diff);
        formatTo(line, "   {} {}", conflicts, conflicts == 1 ? "conflict" : "conflicts");
    }
    PrStringView said = prTextEditorStatus(m.editor);
    if (!said.isEmpty())
        formatTo(line, "   {}", said);
    return line;
}

// Declares a round: the window's root, and the menu bar, the editor below it, and the status line in its content.
void build(void* context, PrUi*, const PrUiRound*) {
    MergeApp& m = appOf(context);
    PrLayoutNode root = prKitWindow(m.kit, &m.chrome).content;
    PrVec2 extent = m.extent;
    prUiCommandScope(m.ui, root, m.commands, m.keymap, "");
    m.menuBar = prKitMenuBar(m.kit, root, {});
    bool menuOpen = false;
    for (const Menu& menu : m.menus) {
        PrLayoutNode title = prKitMenuBarItem(m.kit, m.menuBar, {.text = menu.title});
        PrLayoutNode popover = prKitPopover(m.kit, title, {}, {});
        if (popover == kPrLayoutNodeNone)
            continue;
        menuOpen = true;
        PrLayoutNode list = prKitMenu(m.kit, popover, {}, {.minWidth = 240});
        for (PrStringView id : menu.items) {
            if (id.isEmpty())
                prKitMenuSeparator(m.kit, list, {});
            else
                prKitRegistryMenuItem(m.kit, list, m.commands, m.keymap, id, {});
        }
    }
    float height = extent.y - kStatusHeight - m.menuHeight;
    PrUiPalette palette = prKitUiPalette(&m.kit->theme.palette);
    prTextEditorFrame(m.editor, root, PrVec2{extent.x, height > 0 ? height : 0}, &palette);
    // A command runs on the text, so typing goes on there once a menu closes.
    PrLayoutNode text = prTextEditorTextNode(m.editor);
    if (text != kPrLayoutNodeNone && m.menuOpen && !menuOpen)
        prUiSetFocus(m.ui, text);
    m.menuOpen = menuOpen;
    prKitLabel(m.kit, root, {.text = statusLine(m)}, {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted});
}

// Gives the editor the layout of the frame, and keeps the menu bar's height. Returns true if another frame would show
// something different.
bool afterLayout(MergeApp& m) {
    bool again = prTextEditorLaidOut(m.editor);
    PrRect bar = prLayoutRectToPx(prLayoutNodeBounds(prUiTree(m.ui), m.menuBar, PrLayoutCoordinates_Viewport));
    if (bar.bottom - bar.top != m.menuHeight) {
        m.menuHeight = bar.bottom - bar.top;
        again = true;
    }
    return again;
}

// Prints `message` and stops the application with a failure.
void fail(MergeApp& m, PrStringView message) {
    printError("merge: {}\n", message);
    prAppExit(m.app, 1);
}

// Detaches the texture cache from the device, then destroys the device and every object created on it.
void closeGpu(MergeApp& m) {
    prTextureCacheSetDevice(m.textures, nullptr);
    prDrawPresenterDestroy(m.gpu.presenter);
    prDrawDisplayDestroy(m.gpu.display);
    prDrawRendererDestroy(m.gpu.renderer);
    prGpuDeviceDestroy(m.gpu.device);
    m.gpu = Gpu{};
}

// Returns true if the window can render. Creates the device on the pool if there is none, or replaces a lost one. Once
// the device is ready, creates the renderer, the display shader and the presenter, and attaches the texture cache. The
// device's ready callback wakes the application, whose Wake event requests a frame. A device that fails before the
// window rendered with it, or that cannot render to the window, stops the application.
bool openGpu(MergeApp& m) {
    Gpu& gpu = m.gpu;
    if (gpu.device != nullptr && prGpuDeviceIsReady(gpu.device) && prGpuDeviceIsLost(gpu.device)) {
        if (gpu.presenter == nullptr) {
            fail(m, "no GPU device to render with");
            return false;
        }
        closeGpu(m);
    }
    if (gpu.device == nullptr) {
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.pool = m.pool;
        options.ready = [](void* PR_NULLABLE context, PrGpuDevice*) { prAppWake(static_cast<PrApp*>(context)); };
        options.readyContext = m.app;
        gpu.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
        if (gpu.device == nullptr) {
            fail(m, "no GPU device to render with");
            return false;
        }
    }
    if (!prGpuDeviceIsReady(gpu.device) || prGpuDeviceIsLost(gpu.device))
        return false;
    if (gpu.presenter != nullptr)
        return true;
    if (gpu.renderer == nullptr) {
        PrDrawRendererOptions options = prDrawRendererOptionsDefault();
        options.glyphDecoder = m.glyphs;
        if (prDrawRendererCreate(PrDrawRendererBackend_Default, gpu.device, &options, &gpu.renderer) != PrStatus_Ok) {
            fail(m, "the GPU device has no renderer");
            return false;
        }
        gpu.display = prDrawDisplayCreate(gpu.device);
        prTextureCacheSetDevice(m.textures, gpu.device);
    }
    PrDrawPresenterDesc desc{
        .renderer = gpu.renderer,
        .display = gpu.display,
        .surface = prAppWindowSurface(m.window),
        .swapChain = {.intent = PrGpuSwapChainIntent_Sdr},
    };
    PrStatus status = prDrawPresenterCreate(&desc, &gpu.presenter);
    if (status == PrStatus_NotSupported)
        fail(m, "the GPU device cannot render to the window");
    return status == PrStatus_Ok;
}

// Prints the times of a frame that took long, by its phases, or that came after a long gap or long after input arrived,
// in milliseconds.
void trace(const MergeApp& m, PrTimePerf started, PrTimePerf waited, uint32_t rounds, PrTimePerf built,
        PrTimePerf played, PrTimePerf ended) {
    double total = prTimePerfMilliseconds(started, ended);
    double gap = m.lastFrame.ticks != 0 ? prTimePerfMilliseconds(m.lastFrame, started) : 0;
    double input = m.firstEvent.ticks != 0 ? prTimePerfMilliseconds(m.firstEvent, started) : 0;
    if (total <= kTraceSlowFrame && gap <= kTraceLongGap && input <= kTraceLongGap)
        return;
    printError("frame {:.0f}x{:.0f}: total {:.1f} (wait {:.1f}, rounds {} {:.1f}, play {:.1f}, render {:.1f}), "
        "gap {:.1f}, input waited {:.1f}\n", m.extent.x, m.extent.y, total, prTimePerfMilliseconds(started, waited),
        rounds, prTimePerfMilliseconds(waited, built), prTimePerfMilliseconds(built, played),
        prTimePerfMilliseconds(played, ended), gap, input);
}

// Runs the UI's rounds, records the compositor's frame at the display's pixel ratio, and renders it into the window
// cleared to the scene's canvas color. Each window frame is also a frame of the texture cache, and an animated image
// requests a frame for its next picture.
PrAppOutput frame(void* context, PrAppWindow* window, const PrAppFrame* f) {
    MergeApp& m = appOf(context);
    PrTimePerf started = prTimePerfNow();
    // Until its device is ready, the window shows nothing of the application.
    if (!openGpu(m))
        return PrAppOutput{.settling = true};
    // Waits for the swap chain before building the frame, so that the frame reflects the latest input.
    prDrawPresenterWait(m.gpu.presenter);
    PrTimePerf waited = prTimePerfNow();
    prTextureCacheSetTime(m.textures, f->time);
    prKitSetStudioPalette(m.kit, f->preferences.colorScheme);
    m.chrome = prKitWindowFromAppFrame(f, window, PrAppWindowDecoration_System);
    m.extent = f->extent;
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(f);
    uint32_t rounds = prUiFrame(m.ui, &desc, build, &m);
    if (afterLayout(m))
        prUiRequestFrame(m.ui);
    PrTimePerf built = prTimePerfNow();
    float ratio = f->display.pixelRatio;
    prDrawListClear(m.list);
    PrColor16 canvas = prLayoutCompositorPlay(m.compositor, 0, prAffine2Scale(PrVec2{ratio, ratio}), m.list);
    PrTimePerf played = prTimePerfNow();
    PrDrawPresentDesc present{
        .list = m.list,
        .extent = prAppFrameTargetExtent(f),
        .clear = canvas,
        .display = f->display.color,
    };
    prDrawPresenterPresent(m.gpu.presenter, &present);
    // Ends the cache's frame. The trim may evict a texture that no frame drew since the previous trim and that nothing
    // else holds.
    prTextureCacheTrim(m.textures);
    PrTimePerf ended = prTimePerfNow();
    if (m.invocation.trace)
        trace(m, started, waited, rounds, built, played, ended);
    m.lastFrame = ended;
    m.firstEvent = PrTimePerf{};
    PrAppOutput output = prUiOutput(m.ui);
    double next = prTextureCacheNextFrame(m.textures);
    if (next != 0 && (output.frameTime == 0 || next < output.frameTime))
        output.frameTime = next;
    return output;
}

bool open(void*, PrAppWindow* window, const PrAppFrame*) {
    prAppWindowRequestFrame(window);
    return true;
}

// Passes the event to the UI context. A request to close the window ends the merge.
void event(void* context, PrAppWindow* window, const PrAppEvent* e) {
    MergeApp& m = appOf(context);
    if (m.firstEvent.ticks == 0)
        m.firstEvent = prTimePerfNow();
    if (e->kind == PrAppEventKind_CloseRequested) {
        prAppStop(m.app);
        return;
    }
    prUiPushEvent(m.ui, kPrUiViewportMain, e);
    prAppWindowRequestFrame(window);
}

// Captures the window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    PrDrawPresenter* presenter = static_cast<MergeApp*>(context)->gpu.presenter;
    if (presenter != nullptr)
        prDrawPresenterRequestCapture(presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

// Creates the file system and the resources, the host, the pool, the texture cache, the codecs and the glyph decoder,
// the fonts, the layout tree, the compositor, the UI context, the kit, and the editor in the monospace font. Opens the
// documents of the invocation and creates the window, whose first frame creates the GPU device. Returns false if a file
// cannot be read or the result cannot be written.
bool start(void* context, PrApp* app) {
    MergeApp& m = appOf(context);
    m.app = app;
    m.files = prFileSystemCreate(PrFileBackend_Default);
    if (m.files == nullptr) {
        printError("merge: the build has no file system\n");
        prAppExit(app, 1);
        return false;
    }
    m.resources = prResourcesCreate(PrResourceBackend_Default);
    if (m.resources == nullptr) {
        printError("merge: the program has no resources\n");
        prAppExit(app, 1);
        return false;
    }
    m.commands = prCommandRegistryCreate();
    m.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default) : nullptr;
    PrAppHostDesc hostDesc{
        .app = app,
        .name = "merge",
        .commands = m.commands,
        .net = m.net,
        .files = m.files,
        .compress = m.compress,
    };
    m.host = prAppHostCreate(&hostDesc);
    m.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    // If an image arrives after a frame was drawn without it, the cache wakes the application, and the Wake event
    // requests a frame.
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(nullptr);
    texturesDesc.arrived = [](void* PR_NULLABLE context) { prAppWake(static_cast<PrApp*>(context)); };
    texturesDesc.arrivedContext = m.app;
    m.textures = prTextureCacheCreate(&texturesDesc);
    // The program decodes every format that Prax has.
    m.images = m.compress != nullptr ? prImageCodecSetCreateDefault(m.compress) : nullptr;
    m.glyphs = prSvgGlyphDecoderCreate(m.images, m.compress, m.textures);
    // The text is set in Noto Sans Mono. Everything else uses the system's fonts.
    m.fonts = prFontSetCreate(nullptr);
    const PrFontBundle bundles[] = {PrFontBundle_NotoMono};
    if (prFontBundleInstall(m.fonts, m.resources, bundles, uint32_t(countOf(bundles))) == 0) {
        printError("merge: the font bundles among its resources could not be installed\n");
        prAppExit(m.app, 1);
        return false;
    }
    m.system = prFontSystemCreate(PrFontSystemBackend_Default, m.files);
    prFontSetSetSystem(m.fonts, m.system);
    m.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc treeDesc{.shaper = m.shaper};
    m.tree = prLayoutTreeCreate(&treeDesc);
    // The compositor's clock is the monotonic clock in milliseconds, the clock that PrAppFrame::time counts in seconds.
    PrLayoutCompositorDesc compositorDesc{.canvasFilled = true};
    m.compositor = prLayoutCompositorCreate(&compositorDesc);
    m.list = prDrawListCreate();
    PrUiDesc contextDesc{.tree = m.tree, .compositor = m.compositor};
    m.ui = prUiCreate(&contextDesc);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, m.fonts);
    m.kit = prKitCreate(m.ui, &theme);
    prKitSetTextures(m.kit, m.textures);
    PrFontFamily mono{.generic = PrFontGeneric_Monospace};
    PrFontStyle style = prFontStyleDefault();
    style.size = 13;
    PrTextFontDesc font{.set = m.fonts, .families = &mono, .familyCount = 1, .style = style};
    m.font = prTextFontCreate(&font);
    openEditor(m);
    if (!openTask(m)) {
        prAppExit(m.app, 1);
        return false;
    }
    PrStringView title = "Prax Merge: Compare";
    if (m.invocation.task == Task_Merge)
        title = "Prax Merge";
    PrAppWindowDesc desc{
        .title = title,
        .extent = {1400, 900},
        .handler = {.context = &m, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &m.window) != PrStatus_Ok) {
        printError("merge: the window could not be created\n");
        prAppExit(m.app, 1);
        return false;
    }
    prAppWindowSetCapture(m.window, capture, &m);
    prUiSetWindow(m.ui, m.window);
    prAppWindowSetSemantics(m.window, prUiWindowSemantics, prUiWindowAct, m.ui);
    return true;
}

// Requests a frame of the window on a Wake event, which the device's ready callback and the texture cache's arrival
// callback send.
void wake(void* context, PrApp*, const PrAppEvent* e) {
    MergeApp& m = appOf(context);
    if (prAppHostEvent(m.host, e))
        return;
    if (e->kind == PrAppEventKind_Wake && m.window != nullptr)
        prAppWindowRequestFrame(m.window);
}

// Destroys what start and the frames created, in reverse order of creation. The device goes first, because nothing else
// holds its objects. A merge whose result's file still marks conflicts, whatever the window held when it closed, ends
// with a failure.
void shutdown(void* context, PrApp*) {
    MergeApp& m = appOf(context);
    if (m.files != nullptr && m.invocation.task == Task_Merge && fileConflicts(m.files, m.invocation.result) != 0)
        prAppExit(m.app, 1);
    closeGpu(m);
    if (m.editor != nullptr)
        closeEditor(m);
    prTextFontRelease(m.font);
    prKitDestroy(m.kit);
    prUiDestroy(m.ui);
    prAppWindowDestroy(m.window);
    m.window = nullptr;
    prDrawListRelease(m.list);
    prLayoutCompositorDestroy(m.compositor);
    prLayoutTreeDestroy(m.tree);
    prTextShaperDestroy(m.shaper);
    prFontSetDestroy(m.fonts);
    prFontSystemDestroy(m.system);
    prDrawGlyphDecoderDestroy(m.glyphs);
    prTextureCacheDestroy(m.textures);
    prImageCodecSetDestroy(m.images);
    prTaskPoolDestroy(m.pool);
    prAppHostDestroy(m.host);
    prCompressCodecSetDestroy(m.compress);
    prNetDestroy(m.net);
    prCommandRegistryDestroy(m.commands);
    prResourcesDestroy(m.resources);
    prFileSystemDestroy(m.files);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    static MergeApp m;
    Array<PrStringView> arguments;
    for (int i = 1; i < argc; ++i)
        arguments.push(argv[i]);
    if (!parseArguments(arguments.span().asConst(), &m.invocation)) {
        printError("{}", kUsage);
        return 2;
    }
    PrApp* app = prAppCreate(PrAppBackend_Default, nullptr);
    if (app == nullptr) {
        printError("merge: the build has no platform application\n");
        return 1;
    }
    return prAppRun(app, PrAppHandler{.context = &m, .start = start, .event = wake, .shutdown = shutdown});
}
