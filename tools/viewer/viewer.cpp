// A viewer for what the engine draws: collections of documents, each shown in one pane or compared across two.
//
// A pane shows a pipeline (pipeline.h): one of the document's inputs, the files that represent it (Input); a converter,
// None, Prax into PDF or SVG, or the system's browser printing into PDF; and a renderer of the converter's output:
// Prax, in a configuration of its renderers, a text shaper and a font hinting, the system's browser, or a Lottie player
// in the browser. The panes are alike, and nothing in a pane depends on the collection beyond the documents and the
// pipelines that it opens with, so any two pipelines compare: Prax against the browser, Prax's PDF of a page against
// another program's, a reftest against its reference, an animation against a player's snapshots. A pane offers only the
// stages that the stage before it allows, by format, and a choice that the shown document does not offer shows the
// collection's pipeline instead, so that a choice survives a turn to a document of another format. A page renders, or
// Prax converts it, for a media: the screen, or print, as the pages that a printed document holds; each collection
// chooses the media that its pages open in. Conversions are made once for an input, a converter and the settings that
// the input's format reads, into the viewer's cache (conversions.h), off the viewer's thread; a pane shows nothing
// while its conversion runs, and a failed stage shows as the pane's failure. lib/pdf draws every PDF that Prax renders.
//
// Each collection declares the viewport that its documents are written for, and each pane lays its document out in that
// viewport, in either view. A viewport smaller than its pane is centered in it, the pane shows as much of a larger one
// as fits, and the document scrolls through its own overflow in both axes. A document that has an extent of its own and
// no viewport, an image or a Lottie animation, is fitted to the viewport and centered. A document of pages shows its
// pages as the engine's paged view does: down the viewport with a gap between them, centered across it. The zoom is
// page zoom: the viewport is drawn at the zoom, and its target pixels per CSS pixel are the display's times the zoom.
// It starts at 100%, or at `--zoom <percent>`, and changes only by the zoom commands, and Fit width zooms the first
// pane's document so that what its viewport scrolls through is as wide as the pane. A document opens at its top left,
// and a change of what a pane loads opens it there again. In comparison, the pane that was last scrolled leads, the
// browser's by the offset that its page reports, and the other pane's document, or the browser's by scrollTo, scrolls
// to the same offset. The browser shows a PDF's pages as Prax does, each page the image of a PDF of that page alone,
// since its own viewer of PDFs fits them to its width, with margins and gaps of its own, and scrolls where no script
// reaches.
//
// The documents' area shows one of three views: Single, the first pane alone; Compare, both panes, side by side,
// flipped between, or as their difference; and Semantic, the first pane beside a panel docked at the area's right that
// lists its document's semantic tree.
//
// The sidebar beside the documents chooses what the panes share: the collection, the document, the view and its look,
// the zoom and the clock. Each pane's own choices are in a panel that the strip at its top opens, which names its
// pipeline and shows its figures (ui.h); the panel closes on Escape or a press outside it. The viewer is a Desktop
// application, so that its panels and menus float in windows of their own, above a page that shows live over the
// window.
//
// The semantic view lists the semantic tree of the document that Prax draws in the first pane (semantics.h): a page's
// document's tree, those of the formats that show as pages, and a PDF's (pr/pdf_semantics.h), with each node's role,
// name and states. The pane makes the tree again only once its page changed, as the pane's version says
// (Pane::version), while the view lists it. The node selected in the list is highlighted over the pane, where it or its
// content shows, and the pointer over the pane selects the deepest node under it and reveals it in the list
// (prSemanticTreeNodeAt). A pane that another renderer draws has no tree, nor does an animation. The window's semantic
// tree (app.inspect) holds the tree of each shown pane's document below the pane's node, placed where the pane shows
// it, as a scope of the document's keys, so that app.act acts on the document's nodes as a user's input would.
//
// Keys: the arrows move through the tree of documents, opening and closing its directories. [ and ] turn the document.
// 1 through 9 make the first pane's renderer Prax in a family of its renderers, returning to the configuration that it
// last showed. V turns through the family's configurations. T turns through the shapers, which reloads the document. P
// switches the first pane's page between the screen and print, which reloads it too; where its pipeline has no media,
// Prax renders the page itself. X swaps the panes. C switches between the single view and the comparison view, and A
// between the single view and the semantic view. S, F and D show a comparison side by side, flipping between the two
// panes, or as their difference. Command = and Command - zoom in and out through the standard steps, and Command 0
// shows the actual size. Every document renders again at each of the display's refreshes, so that its figures are
// steady. B renders back to back instead, as fast as the device allows, to measure; the figures say which. H presents
// in half floats, so that colors past SDR white and past sRGB's gamut show on a display that can show them; the panes
// then render in half floats, tone mapped to the display's headroom. Space plays and pauses the document's clock. Q
// quits, and so does Escape while no panel or menu is open. The pointer and the wheel over a document go to the
// document, and after a click on a page, so do keys other than Command chords, until a click elsewhere. A wheel that a
// page cannot take at its scroll limit stays with the page.
//
// `--document <which>` opens the window at the first of the documents that it names, by number or by a word of the
// name.
//
// The window opens on `--collection <word>`, the collection whose name contains the word, with the panes on the
// collection's pipelines, or on `--first <pipeline>` and `--second <pipeline>`, which name a pipeline by its stages
// (parsePipeline): `[input/][converter/]renderer`, as `prax-pdf/prax`, `browser-pdf/prax` or `reference/prax`. A
// renderer that names one of Prax's renderer configurations, as `fragment-tiles`, is Prax in that configuration.
// `--view single`, `compare` or `semantic` opens in that view, and otherwise the single view does. The first pane, and
// the renders, shape text with `--shaper <name>`, or with the default shaper, and hint fonts as `--hinting <name>`
// says, or not at all. They render pages for `--media screen` or `--media print`, or for the collection's media. The
// comparison is at `--zoom <percent>` of the natural size, shown as `--look side`, `flip` or `difference`. While the
// figures are not settled, the viewer's frames are settling (PrAppOutput::settling), so that automation's commands
// answer once they are, and app.screenshot then takes the settled frame, the controls included. Under `prax run`, which
// caps the window model at Multiple (PR_APP_WINDOW_MODEL), the panels and menus draw in the window, and so in the
// frame. A page that plays live over a browser's pane is not in the frame; while the viewer's clock is paused, by space
// or Pause, the pane draws the page's capture, which is. A frame settles once every conversion that a pane waits for is
// done and each pane shows a render of the clock's time: while the clock plays, the render of the frame's time, and
// while it stands, as `--time` stands it, the render that the comparison's figures are of. `--tour <passes>` turns
// through every document that many times, one per frame, and quits. `--rendering back-to-back` opens rendering back to
// back, as B does, and `--rendering paced` paced by the display. `--present hdr` opens presenting in half floats, as H
// does, and `--present sdr` in 8 bits. `--wpt-server <http port> <https port>` loads WPT's reftests over HTTP from
// WPT's server (tools/suite/wpt/wpt_serve.py), which `./dev.sh viewer` starts, and the WPT collection is listed only
// with it. `--third-party-server <http port>` loads the other pages of third_party from an HTTP server that serves the
// directory at its root, which `./dev.sh viewer` starts too. With PR_VIEWER_PROFILE set, which prints each frame's
// phases, the tour measures what moving between documents costs.

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_select.h"
#include "pr/assert.h"
#include "pr/command.h"
#include "pr/compress_select.h"
#include "pr/draw.h"
#include "pr/draw_display.h"
#include "pr/gpu_select.h"
#include "pr/image_select.h"
#include "pr/layout_page.h"
#include "pr/net_select.h"
#include "pr/text_select.h"
#include "pr/vec.h"
#include "pr/webview.h"
#include "pr/webview_select.h"

#include "tools/harness/compare.h"
#include "tools/harness/draw_renderers.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/harness_gpu.h"
#include "tools/viewer/conversions.h"
#include "tools/viewer/documents.h"
#include "tools/viewer/panes.h"
#include "tools/viewer/pipeline.h"
#include "tools/viewer/semantics.h"
#include "tools/viewer/source_html.h"
#include "tools/viewer/ui.h"
#include "tools/viewer/zoom.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace harness;
using namespace pr;
using namespace viewer;

namespace {

// The window's initial size, in logical pixels.
constexpr float kWindowWidth = 1400;
constexpr float kWindowHeight = 800;

// The renderer configuration that Prax's conversions rasterize with. It is the cpu renderer, which is the first
// configuration. Their inputs' images realize in this configuration's texture cache.
constexpr uint32_t kReferenceConfig = 0;

// Returns the swap chain that the viewer presents with, for SDR or for HDR.
PrGpuSwapChainDesc swapChainDesc(bool hdr) {
    return {
        .intent = PrGpuSwapChainIntent(hdr ? PrGpuSwapChainIntent_Hdr : PrGpuSwapChainIntent_Sdr),
        .flags = PrGpuSwapChainFlag_Threaded,
    };
}

// Returns the index of the renderer configuration that `name` names (names), or -1.
int indexOf(const std::vector<RendererConfig>& configs, const std::string& name) {
    for (uint32_t b = 0; b < uint32_t(configs.size()); ++b)
        if (names(name, configs[b].name))
            return int(b);
    return -1;
}

// ---------------------------------------------------------------------------------------------------------------------
// The app

// Compares renders on its own thread, so that no frame waits for it. Each side's pixels arrive as the device reads them
// back, on the device's thread, tagged with what was rendered. A comparison runs once both sides hold what the viewer
// last asked for. Its result, which a later frame takes, wakes the app.
class Comparer {
public:
    struct Result {
        std::string shown[2];           // what each side's pixels show
        uint32_t width = 0;
        uint32_t height = 0;
        ImageDifference difference{};
        std::vector<uint8_t> diff;      // opaque BGRA
    };

    explicit Comparer(PrApp* app) : app_(app), thread_([this] { run(); }) {}

    ~Comparer() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_one();
        thread_.join();
    }

    // Requests the comparison of the renders shown as `rendered` and `reference`.
    void want(const std::string& rendered, const std::string& reference) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (wanted_[0] == rendered && wanted_[1] == reference)
                return;
            wanted_[0] = rendered;
            wanted_[1] = reference;
            compared_ = false;
        }
        wake_.notify_one();
    }

    // Delivers side 0's pixels (the render) or side 1's pixels (the reference) as premultiplied BGRA, from any thread.
    void deliver(uint32_t side, const std::string& shown, PrPixelView texels) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            Side& s = sides_[side];
            s.shown = shown;
            s.width = texels.extent.x;
            s.height = texels.extent.y;
            s.pixels.resize(size_t(texels.extent.x) * texels.extent.y * 4);
            for (uint32_t y = 0; y < texels.extent.y; ++y)
                std::copy_n(static_cast<const uint8_t*>(texels.data) + y * texels.stride,
                    size_t(texels.extent.x) * 4, s.pixels.data() + size_t(y) * texels.extent.x * 4);
            compared_ = false;
        }
        wake_.notify_one();
    }

    // Moves the latest result into `out`. Returns true if there was a new one.
    bool take(Result& out) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!ready_)
            return false;
        std::swap(out, result_);
        ready_ = false;
        return true;
    }

private:
    struct Side {
        std::string shown;
        uint32_t width = 0;
        uint32_t height = 0;
        std::vector<uint8_t> pixels;
    };

    // Returns true if both sides hold what was requested and have not been compared.
    bool due() const {
        return !compared_ && !wanted_[0].empty() && sides_[0].shown == wanted_[0] &&
            sides_[1].shown == wanted_[1] && sides_[0].width == sides_[1].width && sides_[0].height == sides_[1].height;
    }

    void run() {
        Side rendered;
        Side reference;
        Result result;
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock, [this] { return due() || stopping_; });
                if (stopping_)
                    return;
                rendered = sides_[0];
                reference = sides_[1];
                compared_ = true;
            }
            uint32_t width = rendered.width;
            uint32_t height = rendered.height;
            size_t stride = size_t(width) * 4;
            straightenBgra(reference.pixels.data(), width, height, stride);
            straightenBgra(rendered.pixels.data(), width, height, stride);
            result.shown[0] = rendered.shown;
            result.shown[1] = reference.shown;
            result.width = width;
            result.height = height;
            result.diff.resize(rendered.pixels.size());
            result.difference = compareImages(reference.pixels.data(), rendered.pixels.data(),
                width, height, stride, ImageComparison{}, result.diff.data());
            // The difference is opaque, so its straight RGBA, once swapped, is the BGRA that the texture takes.
            for (size_t i = 0; i < result.diff.size(); i += 4)
                std::swap(result.diff[i], result.diff[i + 2]);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                std::swap(result_, result);
                ready_ = true;
            }
            prAppWake(app_);
        }
    }

    PrApp* app_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::string wanted_[2];
    Side sides_[2];
    Result result_;
    bool compared_ = false;
    bool ready_ = false;
    bool stopping_ = false;
    std::thread thread_;
};

// A pane's own load of the source that Prax draws for it, and the key of what it was loaded for: the source, the text
// renderers, the renderer configuration and the media.
struct PaneLoad {
    std::string key;
    std::shared_ptr<Loaded> loaded;
};

// The system's browser printing a page into a PDF, the browser's conversion (ConverterKind_Browser). The browser loads
// the page, waits for its fonts, and prints on the paper that the engine's prints start from (prLayoutPageBoxDefault).
// Its callbacks run on the application's thread, so no frame waits for the print. The print ends with its browser,
// which calls nothing more once destroyed.
struct BrowserPrint {
    PrWebView* PR_NULLABLE browser = nullptr;
    std::shared_ptr<Conversion> conversion;

    BrowserPrint() = default;
    BrowserPrint(const BrowserPrint&) = delete;
    BrowserPrint& operator=(const BrowserPrint&) = delete;
    ~BrowserPrint() { prWebViewDestroy(browser); }
};

// The system's browser of a pane that shows a page, created when the pane first shows one. It is shown live over the
// pane and plays on its own. The fields hold the page it has, whether a command is pending, what it was last told, and
// how fast it reports drawing. It was told either to play from the clock's setting or to stand at a time.
struct PaneBrowser {
    PrWebView* PR_NULLABLE browser = nullptr;
    std::string url;
    bool loaded = false;
    bool busy = false;
    bool playing = false;
    uint64_t playedFrom = 0;            // the clock setting that it plays from
    double time = -1;                   // the time that it stands at, negative for none
    std::chrono::steady_clock::time_point asked;
    Rendered figures;

    // The scroll offset that it was last told or last reported, negative for none, and when it was last asked for its
    // offset, which a user's scroll of the live page moves.
    PrVec2 scrolled{-1, -1};
    std::chrono::steady_clock::time_point polled;

    // Incremented on each load. A reply tagged with an older value is dropped. The next load is sent without waiting
    // for replies from earlier pages.
    uint64_t generation = 0;
};

// The semantic tree of what a pane's engine draws, as the semantic view lists it: the source that it is of, and the
// pane's version that it was made at (Pane::version), which a change of the page moves on, so that the tree is made
// again only once the page changed.
struct PaneSemantics {
    std::shared_ptr<Loaded> loaded;
    uint64_t version = 0;
    SemanticOutline outline;
};

struct Viewer {
    PrGpuDevice* device = nullptr;
    PrGpuSwapChain* swapChain = nullptr;
    bool swapChainHdr = false;                  // true if the swap chain is for HDR

    // The display that the panes render for, and the user's preferences, at the last frame. Without HDR, the display is
    // SDR in sRGB's gamut, which is all that an 8-bit swap chain shows.
    PrAppDisplay display = prAppDisplayDefault();
    PrAppUserPreferences preferences = prAppUserPreferencesDefault();
    std::vector<RendererConfig> configs;

    // A renderer is used by one thread at a time. The viewer thread and the panes hold these locks while they use a
    // renderer.
    std::vector<std::unique_ptr<std::mutex>> configLocks;

    // The number of frames that the device has finished. A pane waits on this before it writes a texture that one of
    // those frames drew.
    uint64_t frames = 0;
    std::atomic<uint64_t> framesDone{0};
    std::mutex framesMutex;
    std::condition_variable framesDoneChanged;

    Ui* ui = nullptr;
    PrGpuTexture frame{};           // rests in the accesses of shader reads

    // What maps the frame, which holds lib/draw's colors, to the display in a swap chain of HDR, made on first use.
    PrDrawDisplay* PR_NULLABLE displayShader = nullptr;

    std::unique_ptr<Pane> panes[2];     // as Choices::panes
    PaneBrowser browsers[2];            // the browser of each pane
    PrGpuTexture difference{};
    PrApp* PR_NULLABLE app = nullptr;
    PrCommandRegistry* commands = nullptr;
    PrNet* PR_NULLABLE net = nullptr;           // only while automation is asked for
    PrCompressCodecSet* compress = nullptr;
    PrAppHost* host = nullptr;
    PrAppWindow* PR_NULLABLE window = nullptr;
    PrAppCapturedFn PR_NULLABLE captured = nullptr;     // what the swap chain's capture hands its frame to
    void* PR_NULLABLE capturedContext = nullptr;
    std::unique_ptr<Comparer> comparer;
    Comparer::Result result;
    Choices choices;
    Figures figures;
    FpsMeter presents;          // counts the frames that the window presents
    PaneAreas areas{};          // where the panes' documents go, in logical pixels
    PaneSemantics trees[2];     // as Choices::panes
    float zoomed = 1;           // the zoom that the panes last showed, which a change of zoom scrolls from

    // The engine's render of a page takes input as the browser's live page does: a press on it gives it the keyboard,
    // and a press elsewhere takes the keyboard back. A press that started on it keeps the pointer until its release.
    // `pagePane` is the pane whose page has the keyboard and, while pressed, the pointer.
    bool pageKeys = false;
    bool pagePressed = false;
    uint32_t pagePane = 0;
    float pointerX = 0;
    float pointerY = 0;
    uint32_t touring = 0;       // frames left to turn through, two for each document

    // The command line's pipelines for the panes, if it names them, and its collection.
    std::optional<Pipeline> pipelines[2];
    const char* collectionName = nullptr;

    // The pane whose document the wheel or a zoom last scrolled, and when, which the other pane follows.
    uint32_t scrolledPane = 0;
    std::chrono::steady_clock::time_point scrolledAt;

    // The document whose stages the panes loaded, and each pane's load of what Prax draws for it. Another document
    // replaces them.
    bool opened = false;
    uint32_t openCollection = 0;
    uint32_t openDocument = 0;
    PaneLoad loads[2];

    // The conversions that the pipelines make, kept for as long as the viewer runs, and the browser's prints that make
    // its conversions, until each is done. A conversion of an animation is of the time that each pane's clock last
    // stood at.
    std::unique_ptr<Conversions> conversions;
    std::vector<std::unique_ptr<BrowserPrint>> browserPrints;
    double convertedAt[2] = {0, 0};

    SharedClock clock;
    uint64_t clockSets = 0;             // the number of times the clock was set, each a start to play from

    // The document the clock runs for. A change restarts the clock from zero.
    uint32_t timedCollection = 0;
    uint32_t timedDocument = 0;

    bool profile = std::getenv("PR_VIEWER_PROFILE") != nullptr;
};

// Returns a pane's rectangle in logical pixels, as the controls lay it out (PaneAreas).
PrRect paneRect(const Viewer& v, uint32_t index) {
    return v.areas.panes[index];
}

// Returns true if the view shows the pane's own render: alone, side by side, or flipped to it. A difference shows
// neither.
bool paneShown(const Viewer& v, uint32_t index) {
    if (v.choices.view != View_Compare)
        return index == 0;
    if (v.choices.look == Look_SideBySide)
        return true;
    if (v.choices.look == Look_Flip)
        return index == (v.choices.showingSecond ? 1u : 0u);
    return false;
}

// Draws the texture where the slot's render goes, clipped to the rectangle. The texture's texels are the window's
// target pixels.
void showTexture(const Viewer& v, const Slot& slot, PrGpuTexture texture, PrRect rect) {
    if (texture.id != 0)
        uiImage(v.ui, texture, rect, slot.at, true);
}

// What a pane's pipeline shows: a source that Prax draws in a renderer configuration, a page that the browser loads, or
// neither, while the conversion before the renderer runs or once a stage failed. `stage` names what the pipeline's
// stages made, so that a pane renders again once they change.
struct Shown {
    std::shared_ptr<Loaded> loaded;
    uint32_t config = 0;
    std::string url;
    std::string stage;
    bool converting = false;
    PrStatus status = PrStatus_Ok;
    std::string reason;         // why the stage that failed failed, or empty to say no more than its status
};

// Returns what a pane shows, except the time: the document, its pipeline and what its stages made, and the view of it
// that the source renders.
std::string paneStem(const Viewer& v, const Document& document, const PaneChoice& pane, const Resolved& pipeline,
        const Shown& shown, const PaneSource& source) {
    char view[320];
    const PaneOutput& output = source.output;
    std::snprintf(view, sizeof(view), "%u %u %u %u %u %u %d %u %ux%u %gx%g %g %g %g %u %g %u %u",
        v.choices.collection, v.choices.document, shown.config, uint32_t(pane.text.shaper),
        uint32_t(pane.text.hinting), uint32_t(pane.media), int(shown.status), uint32_t(shown.converting),
        source.width, source.height, double(source.docWidth), double(source.docHeight), double(source.pixelRatio),
        double(source.scroll.x), double(source.scroll.y), uint32_t(output.format),
        double(output.display.color.headroom), uint32_t(output.display.color.gamut),
        uint32_t(output.preferences.colorScheme));
    return pipelineName(document, pipeline) + "\n" + shown.stage + "\n" + view;
}

// ---------------------------------------------------------------------------------------------------------------------
// The browser

// Returns the number after `"key":` in the JSON, or `fallback` if there is none.
double jsonNumberOf(PrStringView json, const char* key, double fallback) {
    std::string text(json.data != nullptr ? json.data : "", json.size);
    std::string quoted = std::string("\"") + key + "\":";
    size_t at = text.find(quoted);
    if (at == std::string::npos)
        return fallback;
    return std::strtod(text.c_str() + at + quoted.size(), nullptr);
}

// A command to a pane's browser, whose answer is for the page it was sent to.
struct BrowserCommand {
    Viewer* v;
    uint32_t pane;
    uint64_t generation;
};

// Returns the browser that the command's answer is for, or null if the command's page is no longer the one loaded.
PaneBrowser* PR_NULLABLE answered(void* context) {
    BrowserCommand* command = static_cast<BrowserCommand*>(context);
    Viewer* v = command->v;
    PaneBrowser& b = v->browsers[command->pane];
    bool current = command->generation == b.generation;
    delete command;
    if (!current)
        return nullptr;
    b.busy = false;
    prAppWindowRequestFrame(v->window);
    return &b;
}

void browserLoaded(void* context, PrStatus status) {
    PaneBrowser* b = answered(context);
    if (b == nullptr)
        return;
    b->loaded = status == PrStatus_Ok;
    if (!b->loaded)
        b->url.clear();
    b->scrolled = PrVec2{-1, -1};
    b->playing = false;
    b->time = -1;
}

void browserPlays(void* context, PrStatus, PrStringView) {
    answered(context);
}

// Handles the page's scroll offset, as [x, y]. An offset other than the last that it was told or reported is the user's
// scroll of the live page, which makes the browser's pane the one that leads (followScroll).
void browserScrolled(void* context, PrStatus status, PrStringView json) {
    BrowserCommand* command = static_cast<BrowserCommand*>(context);
    Viewer* v = command->v;
    uint32_t pane = command->pane;
    PaneBrowser* b = answered(context);
    if (b == nullptr || status != PrStatus_Ok || json.size == 0)
        return;
    std::string text(json.data, json.size);
    PrVec2 offset{};
    if (std::sscanf(text.c_str(), "[%f,%f]", &offset.x, &offset.y) != 2)
        return;
    if (offset.x == b->scrolled.x && offset.y == b->scrolled.y)
        return;
    b->scrolled = offset;
    v->scrolledPane = pane;
    v->scrolledAt = std::chrono::steady_clock::now();
}

void browserStats(void* context, PrStatus status, PrStringView json) {
    PaneBrowser* b = answered(context);
    if (b == nullptr)
        return;
    if (status == PrStatus_Ok && b->playing) {
        b->figures.fps = jsonNumberOf(json, "fps", 0);
        b->figures.frame = jsonNumberOf(json, "frame", -1);
    }
}

// The page standing at the time, captured into the pane for the comparer and the difference.
struct BrowserCapture {
    Viewer* v;
    uint32_t index;
    uint64_t generation;
    PaneSource source;
    uint64_t version;
    double time;
    double frame;                       // the frame that the page was set to, or negative for none
    std::chrono::steady_clock::time_point begin;
};

void browserCaptured(void* context, PrStatus status, PrPixelView pixels) {
    BrowserCapture* c = static_cast<BrowserCapture*>(context);
    Viewer& v = *c->v;
    PaneBrowser& b = v.browsers[c->index];
    if (c->generation != b.generation) {
        delete c;
        return;
    }
    b.busy = false;
    Pane& pane = *v.panes[c->index];
    if (pane.source().stem == c->source.stem && pane.source().url == c->source.url) {
        uint32_t index = pane.begin();
        Slot& slot = pane.slot(index);
        Rendered r{};
        r.captured = true;
        r.status = status;
        r.time = c->time;
        r.frame = c->frame;
        std::string shown = shownAt(c->source.stem, c->time);
        if (status == PrStatus_Ok) {
            if (sizeSlot(v.device, slot, pixels.extent.x, pixels.extent.y) == PrStatus_Ok) {
                prGpuTextureWrite(slot.device, slot.texture, PrIVec2{0, 0}, pixels);
                if (c->source.compare != nullptr)
                    c->source.compare(shown, pixels);
            }
            r.width = pixels.extent.x;
            r.height = pixels.extent.y;
        }
        r.ms = millisSince(c->begin);
        slot.rendered = r;
        slot.shown = shown;
        slot.at = c->source.at;
        pane.publish(index, c->version);
    }
    delete c;
    prAppWindowRequestFrame(v.window);
}

// Handles the answer once the page stands at the time. If the answer is a number, it is the frame that the page's
// player was set to.
void browserStood(void* context, PrStatus status, PrStringView json) {
    BrowserCapture* c = static_cast<BrowserCapture*>(context);
    if (json.size > 0) {
        std::string text(json.data, json.size);
        char* end = nullptr;
        double frame = std::strtod(text.c_str(), &end);
        if (end != text.c_str())
            c->frame = frame;
    }
    if (status != PrStatus_Ok) {
        browserCaptured(context, status, PrPixelView{});
        return;
    }
    const PaneSource& source = c->source;
    // The capture holds the part of the viewport that the pane's texture holds.
    PrRect region{0, 0, float(source.width) / source.pixelRatio, float(source.height) / source.pixelRatio};
    prWebViewCapture(c->v->browsers[c->index].browser, region, PrUVec2{source.width, source.height}, browserCaptured, c);
}

// How often a pane's browser is asked for its page's scroll offset, in milliseconds.
constexpr double kScrollPollMs = 50;

// Reports how fast the page draws, as {fps, frame}: the page's own report (window.prStats), as a player's, or else the
// rate of its rendering updates, each of which runs its animation frame callbacks, over the last second. The first
// report of a page without its own starts counting, and is of no frames.
constexpr const char* kBrowserStats = "(window.prStats || (window.prStats = (function() { var times = [];"
    " function tick(t) { times.push(t); while (t - times[0] > 1000) times.shift(); requestAnimationFrame(tick); }"
    " requestAnimationFrame(tick); return function() {  var span = times.length > 1 ? times[times.length - 1] - times[0] : 0;"
    "  return {fps: span > 0 ? (times.length - 1) * 1000 / span : 0}; };})()))()";

// Tells the browser of pane `index`, which shows a page, the next thing that the pane needs, if nothing is pending.
// That is loading the page. While the clock runs, it is playing from the clock's setting, then reporting how fast it
// draws once a second. While the clock stands, it is standing at its time and capturing.
void browserNext(Viewer& v, uint32_t index, bool running) {
    Pane& pane = *v.panes[index];
    PaneBrowser& b = v.browsers[index];
    const PaneSource& source = pane.source();
    if (b.browser == nullptr)
        return;
    auto viewport = [](float size) { return uint32_t(std::lround(size)); };
    // Another page loads immediately, regardless of what the last page is doing, and the last page's answers no longer
    // count.
    if (b.url != source.url) {
        prWebViewResize(b.browser, PrUVec2{viewport(source.docWidth), viewport(source.docHeight)});
        b.url = source.url;
        b.loaded = false;
        b.busy = true;
        ++b.generation;
        prWebViewLoad(b.browser, source.url, browserLoaded, new BrowserCommand{&v, index, b.generation});
        return;
    }
    if (b.busy)
        return;
    prWebViewResize(b.browser, PrUVec2{viewport(source.docWidth), viewport(source.docHeight)});
    if (!b.loaded)
        return;
    char script[2048];
    if (b.scrolled.x != source.scroll.x || b.scrolled.y != source.scroll.y) {
        b.scrolled = source.scroll;
        std::snprintf(script, sizeof(script), "window.scrollTo(%g, %g)", double(source.scroll.x),
            double(source.scroll.y));
        b.busy = true;
        prWebViewEvaluate(b.browser, script, browserPlays, new BrowserCommand{&v, index, b.generation});
        return;
    }
    // The user may scroll the live page, which then leads.
    if (millisSince(b.polled) >= kScrollPollMs) {
        b.polled = std::chrono::steady_clock::now();
        b.busy = true;
        prWebViewEvaluate(b.browser, "[window.scrollX, window.scrollY]", browserScrolled,
            new BrowserCommand{&v, index, b.generation});
        return;
    }
    if (running) {
        if (!b.playing || b.playedFrom != v.clockSets) {
            b.playing = true;
            b.playedFrom = v.clockSets;
            b.time = -1;
            b.figures = Rendered{};
            b.figures.captured = true;
            b.figures.time = -1;
            b.asked = std::chrono::steady_clock::now();
            std::snprintf(script, sizeof(script), "window.prPlay && window.prPlay(%.6f)", v.clock.now());
            b.busy = true;
            prWebViewEvaluate(b.browser, script, browserPlays, new BrowserCommand{&v, index, b.generation});
        } else if (millisSince(b.asked) >= 1000) {
            b.asked = std::chrono::steady_clock::now();
            b.busy = true;
            prWebViewEvaluate(b.browser, kBrowserStats, browserStats, new BrowserCommand{&v, index, b.generation});
        }
        return;
    }
    double time = v.clock.now();
    if (!b.playing && b.time == time && pane.holds(shownAt(source.stem, time)))
        return;
    b.playing = false;
    b.time = time;
    BrowserCapture* c = new BrowserCapture{
        &v,   index, b.generation, source, pane.version(),
        time, -1,    std::chrono::steady_clock::now(),
    };
    b.busy = true;
    std::snprintf(script, sizeof(script), "(function(t) { if (window.prSetTime) return window.prSetTime(t);"
        " var root = document.documentElement;"
        " if (root && root.pauseAnimations) { root.pauseAnimations(); root.setCurrentTime(t); }"
        " if (document.getAnimations)"
        " for (var a of document.getAnimations()) { a.pause(); a.currentTime = t * 1000; }})(%.6f)", time);
    prWebViewEvaluate(b.browser, script, browserStood, c);
}

// Shows the page of pane `index` live where the view shows the pane, placed where its texture would be. Otherwise,
// takes the page out of the window.
void browserShow(Viewer& v, uint32_t index) {
    PaneBrowser& b = v.browsers[index];
    if (b.browser == nullptr)
        return;
    const PaneSource& source = v.panes[index]->source();
    if (source.url.empty() || !paneShown(v, index)) {
        prWebViewHide(b.browser);
        return;
    }
    float zoom = v.choices.zoom;
    PrRect viewport{
        source.at.left,
        source.at.top,
        source.at.left + source.docWidth * zoom,
        source.at.top + source.docHeight * zoom,
    };
    PrSurface host = prAppWindowSurface(v.window);
    prWebViewShow(b.browser, &host, source.at, viewport);
}

// ---------------------------------------------------------------------------------------------------------------------
// The panes

// Returns the document that the choices show. A change of document drops the panes' loads of the last one's stages, and
// opens the new one at its top left.
const Document& shownDocument(Viewer& v) {
    if (!v.opened || v.openCollection != v.choices.collection || v.openDocument != v.choices.document) {
        v.opened = true;
        v.openCollection = v.choices.collection;
        v.openDocument = v.choices.document;
        for (PaneLoad& load : v.loads)
            load = PaneLoad{};
        v.choices.scroll = PrVec2{0, 0};
    }
    return allCollections()[v.openCollection].documents()[v.openDocument];
}

// Returns the pipeline that pane `index` shows the shown document through: its choice, where the document offers it,
// and otherwise the collection's (resolve).
Resolved panePipeline(Viewer& v, uint32_t index) {
    const Pipeline& fallback = allCollections()[v.choices.collection].panes[index];
    return resolve(shownDocument(v), v.choices.panes[index].pipeline, fallback);
}

void browserPrintDone(void* context, PrStatus status) {
    BrowserPrint* print = static_cast<BrowserPrint*>(context);
    if (status != PrStatus_Ok)
        std::fprintf(stderr, "viewer: the browser did not print %s\n", print->conversion->path().string().c_str());
    print->conversion->finish(status);
}

void browserPrintReady(void* context, PrStatus, PrStringView) {
    BrowserPrint* print = static_cast<BrowserPrint*>(context);
    PrLayoutVec paper = prLayoutPageBoxDefault().extent;
    PrStatus status = prWebViewPrint(print->browser, print->conversion->path().string(), prLayoutVecToPx(paper),
        browserPrintDone, print);
    if (status != PrStatus_Ok)
        print->conversion->finish(status);
}

void browserPrintLoaded(void* context, PrStatus status) {
    BrowserPrint* print = static_cast<BrowserPrint*>(context);
    if (status != PrStatus_Ok) {
        print->conversion->finish(status);
        return;
    }
    prWebViewEvaluate(print->browser, "document.fonts.ready.then(() => 0)", browserPrintReady, print);
}

// Starts the browser's print of the page at `url` for the conversion.
void startBrowserPrint(Viewer& v, std::shared_ptr<Conversion> conversion, const std::string& url) {
    std::unique_ptr<BrowserPrint> print = std::make_unique<BrowserPrint>();
    print->conversion = std::move(conversion);
    std::error_code error;
    std::filesystem::create_directories(print->conversion->path().parent_path(), error);
    PrVec2 px = prLayoutVecToPx(prLayoutPageBoxDefault().extent);
    PrWebViewDesc desc{.viewport = PrUVec2{uint32_t(std::lround(px.x)), uint32_t(std::lround(px.y))}};
    PrStatus status = prWebViewCreate(PrWebViewBackend_Default, &desc, &print->browser);
    if (status != PrStatus_Ok) {
        print->conversion->finish(status);
        return;
    }
    prWebViewLoad(print->browser, url, browserPrintLoaded, print.get());
    v.browserPrints.push_back(std::move(print));
}

// Returns the time that pane `index` converts an animation at: the clock's while it stands, and while it runs, the time
// that it last stood at, so that a conversion is not made again for each frame.
double conversionTime(Viewer& v, uint32_t index) {
    if (!v.clock.running())
        v.convertedAt[index] = v.clock.now();
    return v.convertedAt[index];
}

// Returns the key of a pane's load of the source.
std::string loadKey(const Source& source, TextBackends text, uint32_t config, Media media) {
    char settings[64];
    std::snprintf(settings, sizeof(settings), " %u %u %u %u %u %u", uint32_t(source.format), uint32_t(source.fitted),
        uint32_t(text.shaper), uint32_t(text.hinting), config, uint32_t(media));
    return source.path.string() + "?" + source.query + settings + " " + source.password;
}

// Returns what pane `index` shows of the shown document through its pipeline. The input converts, unless it is shown
// itself, by its converter for the pane's text renderers and media, in the collection's viewport. Prax draws the stage
// in the pane's configuration, and the browser's renderers load its page.
Shown paneShows(Viewer& v, uint32_t index, const Resolved& pipeline) {
    const Document& document = shownDocument(v);
    const PaneChoice& choice = v.choices.panes[index];
    const Collection& collection = allCollections()[v.choices.collection];
    const Source& input = document.inputs[pipeline.input].source;
    Shown shown;
    Source stage = input;
    Media media = paneMedia(choice, pipeline, document);
    switch (pipeline.converter.kind) {
        case ConverterKind_None:
            break;
        case ConverterKind_Prax:
        case ConverterKind_Browser: {
            PrVec2 viewport{collection.width, collection.height};
            ConversionSettings settings{choice.text, media, conversionTime(v, index), viewport};
            bool created = false;
            std::shared_ptr<Conversion> conversion = v.conversions->get(input, pipeline.converter, settings, &created);
            if (created)
                startBrowserPrint(v, conversion, browserUrl(input));
            shown.stage = conversion->path().string() + "\n";
            if (!conversion->done()) {
                shown.converting = true;
                return shown;
            }
            if (conversion->status() != PrStatus_Ok) {
                shown.status = conversion->status();
                return shown;
            }
            // The conversion's file is laid out already, for its own media.
            stage = conversion->output();
            media = Media_Screen;
            break;
        }
    }
    if (pipeline.renderer.kind == RendererKind_Prax) {
        TextBackends text = choice.text;
        shown.config = choice.config;
        std::string key = loadKey(stage, text, shown.config, media);
        PaneLoad& load = v.loads[index];
        if (load.loaded == nullptr || load.key != key) {
            const RendererConfig& config = v.configs[shown.config];
            PageRenderers pages{config.content, config.rasterizer, config.rasterizerTextures};
            load = PaneLoad{key, viewer::load(stage, text, media, config.renderer, pages, config.textures)};
            // A load opens at the top of the document, and the other pane follows it there.
            v.choices.scroll = PrVec2{0, 0};
        }
        const LoadFailure& failure = loadFailure(*load.loaded);
        if (failure.status != PrStatus_Ok) {
            shown.status = failure.status;
            shown.reason = failure.reason;
        } else {
            shown.loaded = load.loaded;
        }
        shown.stage += key;
        return shown;
    }
    v.loads[index] = PaneLoad{};
    shown.url = rendererUrl(pipeline.renderer, stage);
    if (shown.url.empty())
        shown.status = PrStatus_NotSupported;
    shown.stage += shown.url;
    return shown;
}

// Gives pane `index` what its pipeline shows (paneShows), at the view's zoom, in target pixels of a display of
// `pixelRatio`, laid out in the viewport that its collection declares. The viewport is centered in the pane, and the
// pane shows as much of it as fits. In comparison, the pane's renders go to the comparer while the clock stands.
// Returns true while the pane waits for a conversion.
bool showPane(Viewer& v, uint32_t index, float pixelRatio) {
    Resolved pipeline = panePipeline(v, index);
    Shown shown = paneShows(v, index, pipeline);
    float zoom = v.choices.zoom;
    PrRect rect = paneRect(v, index);
    const Collection& collection = allCollections()[v.choices.collection];
    PrVec2 visible{
        std::min(collection.width, prRectWidth(rect) / zoom),
        std::min(collection.height, prRectHeight(rect) / zoom),
    };
    PaneSource source;
    // A viewport smaller than the pane is centered in it. A larger one fills the pane and scrolls.
    float left = rect.left + (prRectWidth(rect) - visible.x * zoom) / 2;
    float top = rect.top + (prRectHeight(rect) - visible.y * zoom) / 2;
    source.at = PrRect{left, top, left + visible.x * zoom, top + visible.y * zoom};
    source.docWidth = collection.width;
    source.docHeight = collection.height;
    source.pixelRatio = zoom * pixelRatio;
    source.width = uint32_t(std::lround(visible.x * source.pixelRatio));
    source.height = uint32_t(std::lround(visible.y * source.pixelRatio));
    if (source.width == 0 || source.height == 0) {
        v.panes[index]->show(PaneSource{});
        return shown.converting;
    }
    PrPixelFormat format = v.choices.hdr ? PrPixelFormat_RgbaF16 : PrPixelFormat_Bgra8;
    source.output = PaneOutput{format, v.display, v.preferences};
    source.background = kBackdrop;
    source.backToBack = v.choices.backToBack;
    source.config = shown.config;
    source.loaded = shown.loaded;
    source.url = shown.url;
    source.converting = shown.converting;
    source.status = shown.status;
    source.reason = shown.reason;
    source.scroll = v.choices.scroll;
    source.stem = paneStem(v, shownDocument(v), v.choices.panes[index], pipeline, shown, source);
    if (v.choices.view == View_Compare && !v.clock.running()) {
        Comparer* comparer = v.comparer.get();
        source.compare = [comparer, index](const std::string& shown, PrPixelView texels) {
            comparer->deliver(index, shown, texels);
        };
    }
    v.panes[index]->show(std::move(source));
    return shown.converting;
}

// Asks the comparer for the difference of the shown panes, and takes its result if it is of those panes, keeping the
// difference as a texture to show. The controls show it from the next frame.
void updateDifference(Viewer& v, const std::string& first, const std::string& second) {
    v.comparer->want(first, second);
    bool current = v.figures.compared && v.result.shown[0] == first && v.result.shown[1] == second;
    v.figures.comparing = !current;
    if (!v.comparer->take(v.result))
        return;
    if (v.result.shown[0] != first || v.result.shown[1] != second)
        return;
    v.figures.difference = v.result.difference;
    v.figures.compared = true;
    v.figures.comparing = false;
    if (sizeTexture(v.device, v.difference, v.result.width, v.result.height) == PrStatus_Ok) {
        PrPixels texels{v.result.diff.data(), size_t(v.result.width) * 4, {v.result.width, v.result.height}};
        prGpuTextureWrite(v.device, v.difference, PrIVec2{0, 0}, prPixelsView(texels));
    }
}

// Returns why a pane of `pipeline` has no semantic tree, for its panel to say while it shows none: a renderer other
// than Prax draws it, or its format has none that the engine makes. Returns empty for a pane that has one once it
// loads.
std::string semanticsAbsent(const Resolved& pipeline) {
    if (pipeline.renderer.kind != RendererKind_Prax)
        return pipeline.renderer.name + " draws this pane, so it has no semantic tree.";
    if (pipeline.converter.output == Format_Lottie)
        return "A Lottie animation has no semantic tree.";
    return std::string();
}

// Makes pane `index`'s semantic tree again while the semantic view lists it and its page changed since the tree was
// made, and forgets the tree of a source that the pane no longer shows.
void refreshSemantics(Viewer& v, uint32_t index) {
    PaneSemantics& semantics = v.trees[index];
    const PaneSource& source = v.panes[index]->source();
    if (source.loaded != semantics.loaded) {
        semantics.outline.clear();
        semantics.loaded = source.loaded;
        semantics.version = 0;
    }
    if (!v.areas.trees[index] || semantics.loaded == nullptr)
        return;
    uint64_t version = v.panes[index]->version();
    if (version == semantics.version && semantics.outline.tree() != nullptr)
        return;
    semantics.outline.show(viewer::semantics(*semantics.loaded));
    semantics.version = version;
}

// Returns where a rectangle of pane `index`'s document, in its viewport's CSS pixels, shows in the window, in logical
// pixels, as pageAt maps the window to the document.
PrRect windowRectOf(const Viewer& v, uint32_t index, PrRect rect) {
    const PaneSource& source = v.panes[index]->source();
    float zoom = v.choices.zoom;
    return PrRect{
        source.at.left + rect.left * zoom, source.at.top + rect.top * zoom, source.at.left + rect.right * zoom,
        source.at.top + rect.bottom * zoom,
    };
}

// Highlights the node of pane `index`'s semantic tree that its panel selected, where the pane shows it.
void highlightSemantics(Viewer& v, uint32_t index) {
    const PaneSemantics& semantics = v.trees[index];
    const PrSemanticTree* tree = semantics.outline.tree();
    if (!v.areas.trees[index] || tree == nullptr || !paneShown(v, index) ||
            semantics.outline.selected() == kPrSemanticNodeNone)
        return;
    // A node without bounds of its own, as a PDF's element, shows where its content does.
    PrRect bounds = semantics.outline.semantics().bounds(semantics.outline.selected());
    if (!prRectIsEmpty(bounds))
        uiHighlight(v.ui, paneRect(v, index), windowRectOf(v, index, bounds));
}

// Makes the window's semantic tree: the controls', from the UI context, and below the node of each pane's document that
// the engine draws, its document's tree, placed where the pane shows it, as a scope whose keys are the document's.
void windowSemantics(void* PR_NULLABLE context, PrAppSemanticsFn done, void* PR_NULLABLE doneContext) {
    Viewer& v = *static_cast<Viewer*>(context);
    PrSemanticNodeDesc root = prSemanticNodeDescDefault(PrSemanticRole_Application);
    root.name = "Prax draw viewer";
    OwnedSemanticTree tree(prSemanticTreeCreate(&root));
    uiSemanticAppend(v.ui, tree.get(), kPrSemanticRoot);
    for (uint32_t i = 0; i < 2; ++i) {
        const PaneSource& source = v.panes[i]->source();
        if (v.areas.keys[i] == 0 || source.loaded == nullptr || !paneShown(v, i))
            continue;
        PrSemanticTree* controls = tree.get();
        PrSemanticNode box = kPrSemanticNodeNone;
        for (PrSemanticNode node = 0; node < prSemanticTreeNodeCount(controls); ++node) {
            if (prSemanticTreeNodeDesc(controls, node).key == v.areas.keys[i])
                box = node;
        }
        SourceSemantics page = semantics(*source.loaded);
        if (box == kPrSemanticNodeNone || !page)
            continue;
        // The document shows within its pane.
        PrSemanticPlacement placement{
            .offset = PrVec2{source.at.left, source.at.top},
            .scale = v.choices.zoom,
            .clip = paneRect(v, i),
        };
        page.appendTo(controls, box, placement);
    }
    done(doneContext, tree.get());
}

// Acts on a node of the controls, or through a pane's document's scope on a node of its document.
void windowAct(void* PR_NULLABLE context, const PrSemanticAddress* address, PrSemanticActionFlags action,
        PrStringView value, PrAppActedFn done, void* PR_NULLABLE doneContext) {
    Viewer& v = *static_cast<Viewer*>(context);
    if (address->scopeCount == 0) {
        done(doneContext, uiSemanticAct(v.ui, address->key, action, value));
        return;
    }
    for (uint32_t i = 0; i < 2 && address->scopeCount == 1; ++i) {
        const PaneSource& source = v.panes[i]->source();
        if (address->scopes[0] != v.areas.keys[i] || source.loaded == nullptr || !paneShown(v, i))
            continue;
        bool acted = act(*source.loaded, address->key, action, value, prClockNow(prAppClock(v.app)));
        if (acted)
            v.panes[i]->touch();
        done(doneContext, acted);
        return;
    }
    done(doneContext, false);
}

// Makes the device that the viewer presents with, its swap chain over the window, and what renders on the device.
// Returns false if there is no device to present with.
bool openViewer(Viewer& v) {
    PrApp* app = v.app;
    PrAppWindow* window = v.window;
    PrSurface surface = prAppWindowSurface(window);
    PrGpuSwapChainDesc desc = swapChainDesc(false);
    if (gpuDeviceCreate(PrGpuBackend_Default, nullptr, &v.device) != PrStatus_Ok ||
            prGpuSwapChainCreate(v.device, surface, &desc, &v.swapChain) != PrStatus_Ok) {
        std::fprintf(stderr, "viewer: no GPU device to present with\n");
        return false;
    }
    PrGpuDeviceInfo info = prGpuDeviceInfo(v.device);
    PrStringView api = info.backend;
    std::printf("viewer: %.*s on %.*s\n", int(api.size), api.data, int(info.adapter.size), info.adapter.data);
    v.configs = createConfigs(v.device);
    for (PaneChoice& pane : v.choices.panes) {
        pane.shown.assign(familyCount(v.configs), 0);
        for (uint32_t b = uint32_t(v.configs.size()); b-- > 0;)
            pane.shown[v.configs[b].family] = b;
        pane.config = defaultConfig(v.configs);
    }
    v.comparer = std::make_unique<Comparer>(app);
    // A pipeline's renderer that names one of Prax's renderer configurations is Prax in that configuration. The second
    // pane sets its text and its media as the first does.
    v.choices.panes[1].text = v.choices.panes[0].text;
    v.choices.panes[1].media = v.choices.panes[0].media;
    for (PaneChoice& pane : v.choices.panes) {
        int config = indexOf(v.configs, pane.pipeline.renderer);
        if (config >= 0) {
            pane.config = uint32_t(config);
            pane.pipeline.renderer = "Prax";
        }
    }
    for (size_t b = 0; b < v.configs.size(); ++b)
        v.configLocks.push_back(std::make_unique<std::mutex>());
    const RendererConfig& rasterizer = v.configs[kReferenceConfig];
    v.conversions = std::make_unique<Conversions>(
        Rasterizer{rasterizer.renderer, rasterizer.textures, v.configLocks[kReferenceConfig].get()});
    PaneContext shared{
        app,      v.device,      &v.configs,    &v.configLocks,
        &v.clock, &v.framesDone, &v.framesMutex, &v.framesDoneChanged,
    };
    for (std::unique_ptr<Pane>& pane : v.panes)
        pane = std::make_unique<Pane>(shared, true);
    v.ui = uiCreate(app, v.device, window);
    prAppWindowSetSemantics(window, windowSemantics, windowAct, &v);
    return true;
}

bool open(void*, PrAppWindow*, const PrAppFrame*) {
    return true;
}

void frameDone(void* PR_NULLABLE context, PrGpuOutcome, double) {
    Viewer* v = static_cast<Viewer*>(context);
    std::lock_guard<std::mutex> lock(v->framesMutex);
    v->framesDone.fetch_add(1);
    v->framesDoneChanged.notify_all();
}

// The viewer thread's frame: the controls, and each pane's latest render, taken as it is, because the panes render
// independently. The display paces the frames, and taking a pane's render lets the pane start its next.
bool inside(PrRect r, float x, float y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

// Scrolls the other pane's document to the offset of the document that was last scrolled, so that the panes show the
// same part of the document. A browser's document follows by its source (browserNext), and leads by the offset that it
// reports (browserScrolled). A page reports its scroll once its rendering update takes the scroll, so the panes follow
// for a while after the last scroll.
void followScroll(Viewer& v) {
    if (millisSince(v.scrolledAt) > 2000)
        return;
    const PaneSource& leader = v.panes[v.scrolledPane]->source();
    const PaneBrowser& browser = v.browsers[v.scrolledPane];
    PrVec2 offset;
    if (leader.loaded != nullptr)
        offset = scroll(*leader.loaded);
    else if (!leader.url.empty() && browser.scrolled.x >= 0)
        offset = browser.scrolled;
    else
        return;
    if (offset.x == v.choices.scroll.x && offset.y == v.choices.scroll.y)
        return;
    v.choices.scroll = offset;
    const PaneSource& other = v.panes[1 - v.scrolledPane]->source();
    if (other.loaded != nullptr) {
        scrollTo(*other.loaded, offset);
        v.panes[1 - v.scrolledPane]->touch();
    }
}

// Applies a change of the zoom since the panes last showed it. Fitting the width zooms the first pane's document so
// that what its viewport scrolls through is as wide as the pane. Each pane's document then scrolls to keep the point at
// the pane's center fixed.
void applyZoom(Viewer& v) {
    const PaneSource& first = v.panes[0]->source();
    if (v.choices.fitWidth && first.loaded != nullptr) {
        float width = contentWidth(*first.loaded);
        if (width > 0)
            v.choices.zoom = prRectWidth(paneRect(v, 0)) / width;
    }
    v.choices.fitWidth = false;
    if (v.choices.zoom == v.zoomed)
        return;
    PrRect shown = paneRect(v, 0);
    PrVec2 offset{
        anchoredScroll(v.choices.scroll.x, prRectWidth(shown), v.zoomed, v.choices.zoom),
        anchoredScroll(v.choices.scroll.y, prRectHeight(shown), v.zoomed, v.choices.zoom),
    };
    v.zoomed = v.choices.zoom;
    v.choices.scroll = offset;
    for (std::unique_ptr<Pane>& pane : v.panes) {
        if (pane->source().loaded != nullptr) {
            scrollTo(*pane->source().loaded, offset);
            pane->touch();
        }
    }
}

// Returns the controls' output with the frames that the shown pages want, and with the output of the page that holds
// the keyboard, where its pane shows it.
PrAppOutput pageOutput(Viewer& v, const PrAppOutput& controls, PrClockTime time) {
    // Each page that a pane shows runs on the app's clock, and wants frames as it loads and changes. Its pane renders
    // it again then.
    PrAppOutput panel = controls;
    for (uint32_t i = 0; i < 2; ++i) {
        const PaneSource& shown = v.panes[i]->source();
        if (shown.loaded == nullptr || !paneShown(v, i))
            continue;
        PrAppOutput page = output(*shown.loaded, v.window, time);
        if (page.wantsFrame || !prClockTimeIsNone(page.frameTime))
            v.panes[i]->advance();
        panel.wantsFrame = panel.wantsFrame || page.wantsFrame;
        panel.frameTime = prClockTimeEarliest(panel.frameTime, page.frameTime);
    }
    uint32_t index = v.pagePane;
    if (!v.pageKeys)
        return panel;
    const PaneSource& source = v.panes[index]->source();
    if (source.loaded == nullptr || !paneShown(v, index))
        return panel;
    PrAppOutput page = prAppOutputPlaced(output(*source.loaded, v.window, time), PrVec2{source.at.left, source.at.top},
        v.choices.zoom);
    // A caret that blinks changes the page's render.
    if (page.wantsFrame || !prClockTimeIsNone(page.frameTime))
        v.panes[index]->advance();
    return prAppOutputMerge(panel, page, inside(source.at, v.pointerX, v.pointerY));
}

PrAppOutput frame(void* context, PrAppWindow* window, const PrAppFrame* frame) {
    Viewer& v = *static_cast<Viewer*>(context);
    PrApp* app = v.app;
    // Until its swap chain is made, the window shows nothing of the viewer.
    if (v.swapChain == nullptr || !(frame->extent.x > 0 && frame->extent.y > 0))
        return PrAppOutput{.settling = true};
    // The panes render on their own threads and share the configurations' texture caches, so a frame of the caches is a
    // frame of the viewer. A document holds its images while it is open, so a trim takes only what closed documents
    // leave behind.
    trimConfigs();
    // A browser's print that is done goes, outside its own callbacks.
    std::erase_if(v.browserPrints, [](const std::unique_ptr<BrowserPrint>& print) { return print->conversion->done(); });
    float pixelRatio = frame->display.pixelRatio;
    uint32_t width = uint32_t(std::lround(frame->extent.x * pixelRatio));
    uint32_t height = uint32_t(std::lround(frame->extent.y * pixelRatio));
    // A switch to or from HDR replaces the swap chain once each pane holds a render in the chosen format. The panes
    // render for the controls' choice (showPane), and the swap chain changes on the frame that first shows those
    // renders, so that no frame shows a render through a swap chain of the other format, which would clip its colors.
    PrPixelFormat chosen = v.choices.hdr ? PrPixelFormat_RgbaF16 : PrPixelFormat_Bgra8;
    bool ready = v.panes[0]->rendersIn(chosen) && v.panes[1]->rendersIn(chosen);
    if (v.choices.hdr != v.swapChainHdr && ready) {
        PrSurface surface = prAppWindowSurface(window);
        PrGpuSwapChain* swapChain = nullptr;
        PrGpuSwapChainDesc desc = swapChainDesc(v.choices.hdr);
        if (prGpuSwapChainCreate(v.device, surface, &desc, &swapChain) == PrStatus_Ok) {
            prGpuSwapChainDestroy(v.swapChain);
            v.swapChain = swapChain;
            v.swapChainHdr = v.choices.hdr;
        } else {
            v.choices.hdr = v.swapChainHdr;
        }
    }
    // The headroom is kept in quarters, so that the panes render again only when it changes visibly.
    v.display = frame->display;
    if (v.choices.hdr) {
        v.display.color.headroom = std::max(1.0f, std::round(frame->display.color.headroom * 4) / 4);
    } else {
        v.display.color.headroom = 1;
        v.display.color.gamut = PrColorSpace_Srgb;
    }
    v.preferences = frame->preferences;
    PrPixelFormat format = v.swapChainHdr ? PrPixelFormat_RgbaF16 : PrPixelFormat_Bgra8;
    if (sizeTexture(v.device, v.frame, width, height, format) != PrStatus_Ok)
        return {};
    std::chrono::steady_clock::time_point begin = std::chrono::steady_clock::now();
    // The frame shows the panes' latest renders, which are taken before the controls are laid out, so that the figures
    // that the controls show are those of the renders shown. Panes that the running clock drives each show their own
    // time, so they are not compared.
    ++v.frames;
    const Slot* slots[2] = {&v.panes[0]->take(v.frames, format), &v.panes[1]->take(v.frames, format)};
    bool compared = v.choices.view == View_Compare;
    bool played = v.clock.running();
    v.figures.playing = compared && played;
    if (compared && !played) {
        updateDifference(v, slots[0]->shown, slots[1]->shown);
    } else {
        v.figures.compared = false;
        v.figures.comparing = false;
    }
    for (uint32_t i = 0; i < 2; ++i) {
        bool browsed = (i == 0 || compared) && !v.panes[i]->source().url.empty();
        v.figures.panes[i] = browsed && played ? v.browsers[i].figures : slots[i]->rendered;
    }
    const Resolved pipelines[2] = {panePipeline(v, 0), panePipeline(v, 1)};
    PaneTree trees[2];
    for (uint32_t i = 0; i < 2; ++i)
        trees[i] = PaneTree{.outline = &v.trees[i].outline, .absent = semanticsAbsent(pipelines[i])};
    v.areas = uiLayout(v.ui, frame, v.pageKeys, v.configs, pipelines, v.figures, trees, v.choices);
    double layoutMs = millisSince(begin);

    // The clock starts from zero on each document that the controls or keys turn to, and runs with the frames' time
    // while it plays. When stepped, it stands.
    v.clock.tick(frame->time);
    bool running = v.choices.playing;
    if (v.timedCollection != v.choices.collection || v.timedDocument != v.choices.document) {
        v.timedCollection = v.choices.collection;
        v.timedDocument = v.choices.document;
        v.choices.time = 0;
        v.clock.set(0, running);
        ++v.clockSets;
    } else if (running != v.clock.running() || (!running && v.choices.time != v.clock.now())) {
        v.clock.set(v.choices.time, running);
        ++v.clockSets;
    }
    if (running)
        v.choices.time = v.clock.now();
    shownDocument(v);

    // What each pane shows, which the pane renders on its own. A pane's browser fills the pane of a page, and plays
    // live over the pane where the view shows it.
    bool compare = v.choices.view == View_Compare;
    uint32_t paneCount = compare ? 2 : 1;
    followScroll(v);
    applyZoom(v);
    // A pane that waits for a conversion shows nothing yet, which is not its settled render.
    bool converting = false;
    for (uint32_t i = 0; i < paneCount; ++i)
        converting = showPane(v, i, pixelRatio) || converting;
    if (!compare)
        v.panes[1]->show(PaneSource{});
    for (uint32_t i = 0; i < 2; ++i)
        refreshSemantics(v, i);
    bool live[2] = {};
    bool liveShown[2] = {};
    for (uint32_t i = 0; i < 2; ++i) {
        const PaneSource& page = v.panes[i]->source();
        live[i] = i < paneCount && !page.url.empty();
        if (live[i] && v.browsers[i].browser == nullptr) {
            PrWebViewDesc desc{
                .viewport = PrUVec2{uint32_t(std::lround(page.docWidth)), uint32_t(std::lround(page.docHeight))},
            };
            prWebViewCreate(PrWebViewBackend_Default, &desc, &v.browsers[i].browser);
        }
        if (live[i])
            browserNext(v, i, running);
        // A browser that shows no page forgets the last, so that a page shown again loads again, as a printed PDF must
        // once it is printed again.
        if (!live[i])
            v.browsers[i].url.clear();
        browserShow(v, i);
        // Under the page, its capture while the clock stands. The capture shows the page as it stands, and is what a
        // snapshot of the frame shows. Nothing is under the page while it plays.
        liveShown[i] = live[i] && running && paneShown(v, i);
    }

    PrGpuCommands* commands = nullptr;
    if (!prGpuCommandsBegin(v.device, nullptr, &commands)) {
        // The viewer shares its device with every pane's thread, and stops instead of making it again.
        std::fprintf(stderr, "viewer: the GPU device was lost\n");
        prAppStop(app);
        return {};
    }
    if (compare && v.choices.look == Look_Difference) {
        if (v.figures.compared)
            showTexture(v, *slots[0], v.difference, paneRect(v, 0));
    } else {
        for (uint32_t i = 0; i < paneCount; ++i)
            if (paneShown(v, i) && !liveShown[i])
                showTexture(v, *slots[i], slots[i]->texture, paneRect(v, i));
        for (uint32_t i = 0; i < paneCount; ++i)
            highlightSemantics(v, i);
    }
    // One pass clears the frame to the backdrop, then draws the panes' renders and the controls.
    uiPrepare(v.ui, commands, PrUVec2{width, height}, format);
    PrGpuSubresources all{};
    prGpuCommandsTextureBarrier(commands, v.frame, all, PrGpuAccessFlag_ShaderRead, PrGpuAccessFlag_ColorAttachment);
    PrGpuPassDesc controls = prGpuPassDescColor(v.frame, PrGpuLoad_Clear, PrColor{kBackdrop.r, kBackdrop.g, kBackdrop.b, 1});
    PrGpuPass* pass = prGpuPassBegin(commands, &controls);
    uiEncode(v.ui, pass);
    prGpuPassEnd(pass);
    prGpuCommandsTextureBarrier(commands, v.frame, all, PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_ShaderRead);
    prGpuCommandsOnDone(commands, frameDone, &v);

    // The drawable waits on the display, which paces the frames.
    PrGpuSwapChainFrame swapFrame{};
    PrStatus acquired = prGpuSwapChainAcquire(v.swapChain, PrUVec2{width, height}, &swapFrame);
    if (acquired == PrStatus_Ok) {
        PrGpuTexture drawable = swapFrame.color;
        PrGpuSwapChainInfo info = prGpuSwapChainInfo(v.swapChain);
        prGpuCommandsTextureBarrier(commands, drawable, all, PrGpuAccessFlag_Discard, PrGpuAccessFlag_ColorAttachment);
        // The swap chain's textures are only render targets, so the frame is drawn into them and mapped to the display.
        // A swap chain of 8-bit sRGB takes the frame's values unchanged.
        if (v.displayShader == nullptr)
            v.displayShader = prDrawDisplayCreate(v.device);
        PrGpuPassDesc shown = prGpuPassDescColor(drawable, PrGpuLoad_Clear, kBackdrop);
        PrGpuPass* mapPass = prGpuPassBegin(commands, &shown);
        // A format that encodes sRGB takes linear values.
        bool encodes = info.space == PrColorSpace_Srgb && prGpuFormatIsSrgb(info.format);
        PrColorSpace target = encodes ? PrColorSpace(PrColorSpace_SrgbLinear) : info.space;
        PrDrawDisplayDesc mapping{
            .target = target,
            .headroom = v.display.color.headroom,
            .gamut = v.display.color.gamut,
            .sdrWhite = prGpuSdrWhite(info, v.display.color.sdrWhite),
        };
        prDrawDisplayDraw(v.displayShader, mapPass, v.frame, &mapping);
        prGpuPassEnd(mapPass);
        prGpuCommandsTextureBarrier(commands, drawable, all, PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_Present);
        prGpuSwapChainPresent(v.swapChain, commands);
        v.figures.presented = v.presents.done();
    } else {
        v.figures.presented = v.presents.rate();
    }
    // A pane whose page is still loading shows the page as it loads, which is not its settled render either.
    bool loading = false;
    for (uint32_t i = 0; i < paneCount; ++i) {
        const std::shared_ptr<Loaded>& page = v.panes[i]->source().loaded;
        loading = loading || (page != nullptr && !loaded(*page));
    }
    // While the clock runs, the panes show it running, and a frame is settled once each shows a render of what it shows
    // at any time: content that changes with time is settled when it shows its time. While the clock stands, each shows
    // a render at its time.
    auto paneSettled = [&](uint32_t i) {
        if (running)
            return live[i] || v.panes[i]->current();
        return v.panes[i]->settled();
    };
    bool settled = !converting && !loading && paneSettled(0) && (!compare || paneSettled(1)) && !v.browsers[0].busy &&
        !v.browsers[1].busy;
    prGpuCommandsSubmit(commands);
    if (v.profile)
        std::fprintf(stderr, "frame %llu: layout %.2f ms, whole %.2f ms, %.1f FPS presented; first %.1f FPS %s, %.2f ms, "
            "GPU %.3f ms, at %.3f s, frame %.2f; second %.1f FPS, %.2f ms, GPU %.3f ms, at frame %.2f\n",
            static_cast<unsigned long long>(v.frames), layoutMs, millisSince(begin), v.figures.presented,
            v.figures.panes[0].fps, v.figures.panes[0].backToBack ? "back to back" : "paced", v.figures.panes[0].ms,
            v.figures.panes[0].gpuMs, v.figures.panes[0].time, v.figures.panes[0].frame,
            v.figures.panes[1].fps, v.figures.panes[1].ms, v.figures.panes[1].gpuMs, v.figures.panes[1].frame);
    // A tour moves on once the panes show the document.
    if (v.touring != 0 && settled) {
        if (--v.touring == 0) {
            prAppStop(app);
            return {};
        }
        uint32_t count = uint32_t(allCollections()[v.choices.collection].documents().size());
        v.choices.document = (v.choices.document + 1) % count;
    }
    // Every refresh shows the panes' latest renders and takes them, which paces the panes' continuous rendering. The
    // frame is settling until the figures settle.
    PrAppOutput panel = uiOutput(v.ui);
    panel.wantsFrame = true;
    PrAppOutput output = pageOutput(v, panel, frame->time);
    output.settling = output.settling || !settled || v.figures.comparing;
    return output;
}

void keyDown(Viewer& v, PrApp* app, PrAppKey key, PrAppModifierFlags modifiers) {
    Choices& c = v.choices;
    PaneChoice& first = c.panes[0];
    uint32_t count = uint32_t(allCollections()[c.collection].documents().size());
    // Command =, Command + and Command - zoom in and out, and Command 0 shows the actual size.
    if ((modifiers & PrAppModifierFlag_Super) != 0) {
        if (key == '=' || key == '+')
            c.zoom = zoomIn(c.zoom);
        else if (key == '-')
            c.zoom = zoomOut(c.zoom);
        else if (key == '0')
            c.zoom = 1;
        return;
    }
    if (key == 'Q' || key == PrAppKey_Escape) {
        prAppStop(app);
    } else if (key == ']') {
        c.document = (c.document + 1) % count;
        c.documentChanged = true;
    } else if (key == '[') {
        c.document = (c.document + count - 1) % count;
        c.documentChanged = true;
    } else if (key >= '1' && key <= '9' && uint32_t(key - '1') < first.shown.size()) {
        first.pipeline.renderer = "Prax";
        chooseFamily(first, v.configs, uint32_t(key - '1'));
    } else if (key == 'V') {
        first.pipeline.renderer = "Prax";
        first.config = nextInFamily(v.configs, first.config);
    } else if (key == 'T') {
        // The next shaper that the build has, Default among them.
        do
            first.text.shaper = PrTextShaperBackend((first.text.shaper + 1) % PrTextShaperBackend_Count);
        while (!prBackendIsBuilt(prTextShaperSelectInterface(), first.text.shaper));
    } else if (key == 'P') {
        // Where the media does not apply to the first pane's pipeline, Prax renders the document itself instead.
        Resolved pipeline = panePipeline(v, 0);
        if (!mediaApplies(pipeline, shownDocument(v)) && pipeline.converter.kind != ConverterKind_Prax) {
            first.pipeline.converter = "None";
            first.pipeline.renderer = "Prax";
        }
        first.media = first.media == Media_Print ? Media_Screen : Media_Print;
    } else if (key == 'X') {
        std::swap(c.panes[0], c.panes[1]);
    } else if (key == 'C') {
        c.view = c.view == View_Compare ? View_Single : View_Compare;
    } else if (key == 'A') {
        c.view = c.view == View_Semantic ? View_Single : View_Semantic;
    } else if (key == 'S') {
        c.view = View_Compare;
        c.look = Look_SideBySide;
    } else if (key == 'F') {
        if (c.view == View_Compare && c.look == Look_Flip)
            c.showingSecond = !c.showingSecond;
        c.view = View_Compare;
        c.look = Look_Flip;
    } else if (key == 'D') {
        c.view = View_Compare;
        c.look = Look_Difference;
    } else if (key == 'B') {
        c.backToBack = !c.backToBack;
    } else if (key == 'H') {
        c.hdr = !c.hdr;
    } else if (key == ' ') {
        c.playing = !c.playing;
    } else if (key == ',' || key == '.') {
        c.playing = false;
        c.time = key == '.' ? c.time + kFrame : std::fmax(c.time - kFrame, 0.0);
    } else if (key == PrAppKey_Home) {
        c.playing = false;
        c.time = 0;
    }
}

// Returns the engine's render of a page in pane `index` if it takes input and the view shows it, and sets `out` to
// where `window`, in the window's logical pixels, is in the document's units. Returns null for a point that is not on
// the document, unless the page holds the pointer.
Loaded* PR_NULLABLE pageAt(Viewer& v, uint32_t index, PrVec2 window, PrVec2* out) {
    const PaneSource& source = v.panes[index]->source();
    if (source.loaded == nullptr || source.docWidth <= 0 || source.docHeight <= 0 || !paneShown(v, index))
        return nullptr;
    float zoom = v.choices.zoom;
    *out = PrVec2{(window.x - source.at.left) / zoom, (window.y - source.at.top) / zoom};
    bool onPage = inside(source.at, window.x, window.y);
    return onPage || (v.pagePressed && v.pagePane == index) ? source.loaded.get() : nullptr;
}

// Selects the deepest node of a shown pane's semantic tree under the pointer, at `window` in the window's logical
// pixels, while the semantic view lists the tree, and reveals it in the list.
void hoverSemantics(Viewer& v, PrVec2 window) {
    for (uint32_t i = 0; i < 2; ++i) {
        PaneSemantics& semantics = v.trees[i];
        PrVec2 position{};
        if (!v.areas.trees[i] || semantics.outline.tree() == nullptr || pageAt(v, i, window, &position) == nullptr ||
                v.panes[i]->source().loaded != semantics.loaded)
            continue;
        semantics.outline.selectAt(position);
    }
}

// Sends the event to the engine's render of the page under it, as the browser's live page takes it. Returns true if the
// page took it. A Command chord stays the viewer's.
bool toPage(Viewer& v, const PrAppEvent& event) {
    switch (event.kind) {
        case PrAppEventKind_PointerMove:
        case PrAppEventKind_PointerDown:
        case PrAppEventKind_PointerUp:
        case PrAppEventKind_Scroll: {
            PrVec2 window =
                event.kind == PrAppEventKind_Scroll ? PrVec2{v.pointerX, v.pointerY} : event.pointer.position;
            PrAppEvent local = event;
            PrVec2 position{};
            Loaded* page = nullptr;
            uint32_t index = 0;
            for (uint32_t i = 0; i < 2 && page == nullptr; ++i) {
                index = v.pagePressed ? v.pagePane : i;
                page = pageAt(v, index, window, &position);
            }
            prAppEventSetPosition(&local, position);
            if (event.kind == PrAppEventKind_PointerDown) {
                v.pageKeys = page != nullptr;
                v.pagePane = index;
            }
            if (page == nullptr)
                return false;
            if (event.kind == PrAppEventKind_PointerDown)
                v.pagePressed = true;
            else if (event.kind == PrAppEventKind_PointerUp)
                v.pagePressed = false;
            input(*page, local);
            v.panes[index]->touch();
            if (event.kind == PrAppEventKind_Scroll) {
                v.scrolledPane = index;
                v.scrolledAt = std::chrono::steady_clock::now();
            }
            return true;
        }
        case PrAppEventKind_KeyDown:
        case PrAppEventKind_KeyUp:
        case PrAppEventKind_Text:
        case PrAppEventKind_Paste:
        case PrAppEventKind_CompositionUpdate:
        case PrAppEventKind_CompositionEnd: {
            const PaneSource& source = v.panes[v.pagePane]->source();
            if (!v.pageKeys || (event.modifiers & PrAppModifierFlag_Super) != 0 || source.loaded == nullptr)
                return false;
            input(*source.loaded, event);
            v.panes[v.pagePane]->touch();
            // A key may scroll the page, which the other pane follows.
            v.scrolledPane = v.pagePane;
            v.scrolledAt = std::chrono::steady_clock::now();
            return true;
        }
        default:
            return false;
    }
}

void event(void* context, PrAppWindow* window, const PrAppEvent* event) {
    Viewer& v = *static_cast<Viewer*>(context);
    if (event->kind == PrAppEventKind_CloseRequested) {
        prAppStop(v.app);
        return;
    }
    if (v.ui == nullptr)
        return;
    prAppWindowRequestFrame(window);
    // Each input has one owner. The keys go to a page that holds the keyboard and to nothing else, apart from Command
    // chords, which stay the viewer's.
    bool key = event->kind == PrAppEventKind_KeyDown || event->kind == PrAppEventKind_KeyUp ||
        event->kind == PrAppEventKind_Text || event->kind == PrAppEventKind_CompositionUpdate ||
        event->kind == PrAppEventKind_CompositionEnd;
    if (key && toPage(v, *event))
        return;
    bool taken = uiEvent(v.ui, *event);
    if (taken && event->kind == PrAppEventKind_PointerDown)
        v.pageKeys = false;
    if (event->kind == PrAppEventKind_PointerDown || event->kind == PrAppEventKind_PointerMove) {
        v.pointerX = event->pointer.position.x;
        v.pointerY = event->pointer.position.y;
    }
    // The pointer over a document selects the node of its semantic tree under it, while the semantic view lists the
    // tree.
    if (!taken && event->kind == PrAppEventKind_PointerMove)
        hoverSemantics(v, event->pointer.position);
    // The pointer and the wheel over a document go to the document.
    if (!taken && !key && toPage(v, *event))
        return;
    if (event->kind == PrAppEventKind_KeyDown && !taken)
        keyDown(v, v.app, event->keyboard.key, event->modifiers);
}

// Captures the window's next frame through its swap chain, or answers with no pixels before it has one. A second
// request before that frame replaces the first.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    Viewer& v = *static_cast<Viewer*>(context);
    if (v.swapChain == nullptr) {
        captured(capturedContext, PrPixelView{});
        return;
    }
    v.captured = captured;
    v.capturedContext = capturedContext;
    prGpuSwapChainRequestCapture(v.swapChain, [](void* PR_NULLABLE context, PrPixelView texels, PrGpuSwapChainInfo info) {
        Viewer& v = *static_cast<Viewer*>(context);
        prDrawDisplayCaptureConvert(texels, info, v.captured, v.capturedContext);
    }, &v);
}

// Opens the host, the viewer's window and its device. The window's close stops the application.
bool start(void* context, PrApp* app) {
    htmlUseApp(app);
    Viewer& v = *static_cast<Viewer*>(context);
    v.app = app;
    v.commands = prCommandRegistryCreate();
    v.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default, systemClock()) : nullptr;
    v.compress = prCompressCodecSetCreateDefault();
    PrAppHostDesc host{
        .app = app,
        .clock = systemClock(),
        .name = "viewer",
        .commands = v.commands,
        .net = v.net,
        .files = systemFiles(),
        .compress = v.compress,
    };
    v.host = prAppHostCreate(&host);
    PrAppWindowDesc desc{
        .title = "Prax draw viewer",
        .extent = {uint32_t(kWindowWidth), uint32_t(kWindowHeight)},
        .handler = {.context = &v, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &v.window) != PrStatus_Ok)
        return false;
    prAppWindowSetCapture(v.window, capture, &v);
    return openViewer(v);
}

// A wake asks for a frame, which takes what woke the app: a page's task that another thread posted, as the network's
// responses are, or a comparison's result.
void appEvent(void* context, PrApp*, const PrAppEvent* event) {
    Viewer& v = *static_cast<Viewer*>(context);
    if (prAppHostEvent(v.host, event))
        return;
    if (event->kind == PrAppEventKind_Wake && v.window != nullptr)
        prAppWindowRequestFrame(v.window);
}

// Stops the panes, then frees the device with everything made on it.
void closeDevice(Viewer& v) {
    // The panes stop first, then the device finishes its work. Browser captures still in flight return nothing more.
    for (std::unique_ptr<Pane>& pane : v.panes)
        pane->stop();
    prGpuDeviceWaitIdle(v.device);
    for (std::unique_ptr<Pane>& pane : v.panes)
        pane.reset();
    for (PaneBrowser& b : v.browsers) {
        prWebViewDestroy(b.browser);
        b.browser = nullptr;
    }
    v.browserPrints.clear();
    // The conversions stop before the renderer that they rasterize with goes.
    v.conversions.reset();
    v.comparer.reset();
    prDrawDisplayDestroy(v.displayShader);
    prGpuTextureRelease(v.device, v.difference);
    prGpuTextureRelease(v.device, v.frame);
    uiDestroy(v.ui);
    // The documents are released before the device, because a page's canvases keep their bitmaps on it. The panes'
    // semantic trees hold their documents too.
    for (PaneSemantics& semantics : v.trees) {
        semantics.outline.clear();
        semantics.loaded.reset();
    }
    for (PaneLoad& load : v.loads)
        load = PaneLoad{};
    destroyConfigs(v.configs);
    prGpuSwapChainDestroy(v.swapChain);
    prGpuDeviceDestroy(v.device);
}

// Frees what start and the frames made: the device and everything on it, if it opened, then the host.
void shutdown(void* context, PrApp*) {
    Viewer& v = *static_cast<Viewer*>(context);
    if (v.device != nullptr)
        closeDevice(v);
    prAppHostDestroy(v.host);
    prCompressCodecSetDestroy(v.compress);
    prNetDestroy(v.net);
    prCommandRegistryDestroy(v.commands);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    const char* which = nullptr;
    bool mediaChosen = false;
    Viewer viewer;
    auto usage = [](FILE* to) {
        std::fprintf(to, "usage: viewer [--document <which>]"
            " [--first <pipeline>] [--second <pipeline>] [--shaper <name>] [--hinting <name>] [--media screen|print]"
            " [--view single|compare|semantic] [--look side|flip|difference] [--tour <passes>] [--collection <word>]"
            " [--zoom <percent>]"
            " [--time <seconds>] [--rendering paced|back-to-back] [--present sdr|hdr] [--wpt-server <http port> <https port>]"
            " [--third-party-server <http port>]\n");
    };
    for (int i = 1; i < argc; i += 2) {
        if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            usage(stdout);
            return 0;
        }
        if (std::strcmp(argv[i], "--wpt-server") == 0 && i + 2 < argc) {
            serveWptFrom(uint16_t(std::atoi(argv[i + 1])));
            ++i;
            continue;
        }
        if (std::strcmp(argv[i], "--third-party-server") == 0 && i + 1 < argc) {
            serveThirdPartyFrom(uint16_t(std::atoi(argv[i + 1])));
            continue;
        }
        if (i + 1 == argc) {
            std::fprintf(stderr, "%s takes a value\n", argv[i]);
            usage(stderr);
            return 2;
        }
        const char* value = argv[i + 1];
        Pipeline pipeline;
        if (std::strcmp(argv[i], "--document") == 0) {
            which = value;
        } else if ((std::strcmp(argv[i], "--first") == 0 || std::strcmp(argv[i], "--second") == 0) &&
                parsePipeline(value, &pipeline)) {
            viewer.pipelines[argv[i][2] == 's' ? 1 : 0] = pipeline;
        } else if (std::strcmp(argv[i], "--view") == 0 && std::strcmp(value, "single") == 0) {
            viewer.choices.view = View_Single;
        } else if (std::strcmp(argv[i], "--view") == 0 && std::strcmp(value, "compare") == 0) {
            viewer.choices.view = View_Compare;
        } else if (std::strcmp(argv[i], "--view") == 0 && std::strcmp(value, "semantic") == 0) {
            viewer.choices.view = View_Semantic;
        } else if (std::strcmp(argv[i], "--shaper") == 0 &&
                prBackendIsBuilt(prTextShaperSelectInterface(), prBackendFromName(prTextShaperSelectInterface(), value))) {
            viewer.choices.panes[0].text.shaper = PrTextShaperBackend(prBackendFromName(prTextShaperSelectInterface(), value));
        } else if (std::strcmp(argv[i], "--hinting") == 0 && prFontHintingFromName(value) != PrFontHinting_Count) {
            viewer.choices.panes[0].text.hinting = prFontHintingFromName(value);
        } else if (std::strcmp(argv[i], "--media") == 0 && std::strcmp(value, "screen") == 0) {
            viewer.choices.panes[0].media = Media_Screen;
            mediaChosen = true;
        } else if (std::strcmp(argv[i], "--media") == 0 && std::strcmp(value, "print") == 0) {
            viewer.choices.panes[0].media = Media_Print;
            mediaChosen = true;
        } else if (std::strcmp(argv[i], "--look") == 0 && std::strcmp(value, "side") == 0) {
            viewer.choices.look = Look_SideBySide;
        } else if (std::strcmp(argv[i], "--look") == 0 && std::strcmp(value, "flip") == 0) {
            viewer.choices.look = Look_Flip;
        } else if (std::strcmp(argv[i], "--look") == 0 && std::strcmp(value, "difference") == 0) {
            viewer.choices.look = Look_Difference;
        } else if (std::strcmp(argv[i], "--zoom") == 0 && std::strtof(value, nullptr) > 0) {
            viewer.choices.zoom = std::strtof(value, nullptr) / 100;
            viewer.zoomed = viewer.choices.zoom;
        } else if (std::strcmp(argv[i], "--collection") == 0) {
            viewer.collectionName = value;
        } else if (std::strcmp(argv[i], "--time") == 0) {
            viewer.choices.time = std::strtod(value, nullptr);
            viewer.choices.playing = false;
        } else if (std::strcmp(argv[i], "--rendering") == 0 && std::strcmp(value, "paced") == 0) {
            viewer.choices.backToBack = false;
        } else if (std::strcmp(argv[i], "--rendering") == 0 && std::strcmp(value, "back-to-back") == 0) {
            viewer.choices.backToBack = true;
        } else if (std::strcmp(argv[i], "--present") == 0 && std::strcmp(value, "sdr") == 0) {
            viewer.choices.hdr = false;
        } else if (std::strcmp(argv[i], "--present") == 0 && std::strcmp(value, "hdr") == 0) {
            viewer.choices.hdr = true;
        } else if (std::strcmp(argv[i], "--tour") == 0) {
            viewer.touring = uint32_t(std::strtoul(value, nullptr, 10));
        } else {
            usage(stderr);
            return 2;
        }
    }
    const std::vector<Collection>& collections = allCollections();
    for (uint32_t c = 0; viewer.collectionName != nullptr && c < collections.size(); ++c) {
        if (fileNameOf(collections[c].name).find(fileNameOf(viewer.collectionName)) != std::string::npos) {
            viewer.choices.collection = c;
            break;
        }
    }
    const Collection& opened = collections[viewer.choices.collection];
    // The panes open on the collection's pipelines, unless the command line names others, and the engine renders the
    // collection's pages for its media, unless the command line chooses another.
    for (uint32_t p = 0; p < 2; ++p)
        viewer.choices.panes[p].pipeline = viewer.pipelines[p].value_or(opened.panes[p]);
    if (!mediaChosen)
        viewer.choices.panes[0].media = opened.media;
    // The list opens scrolled to the chosen document.
    viewer.choices.documentChanged = true;
    // A tour's passes cover the collection that it opens.
    viewer.touring *= uint32_t(opened.documents().size());
    for (uint32_t d = 0; d < uint32_t(opened.documents().size()); ++d) {
        if (documentNamed(opened, d, which)) {
            viewer.choices.document = d;
            break;
        }
    }
    // The clock starts where the command line puts it, on the document that the viewer opens.
    viewer.timedCollection = viewer.choices.collection;
    viewer.timedDocument = viewer.choices.document;
    // The panels and menus show in windows of their own, as a Desktop application's do, which float above the pages
    // that show live over the window.
    PrAppOptions options = prAppOptionsDefault();
    options.windowModel = PrAppWindowModel_Desktop;
    PrApp* app = prAppCreate(PrAppBackend_Default, &options);
    return prAppRun(app, {.context = &viewer, .start = start, .event = appEvent, .shutdown = shutdown});
}
