// The document benchmark: measures what a long document costs to load, scroll, hover, navigate and resize when it is
// presented the way a browser presents it, through a view and a compositor (pr/html_view.h), and prints the rows as
// JSON.
//
// ./dev.sh bench long-doc runs this and records its rows, and ./dev.sh bench pdf-doc runs it on long PDFs: a page whose
// file ends in .pdf loads as a PDF, which shows in the PDF viewer's document that the engine builds for it. The page
// loads in one piece and parses in the event loop's slices. The compositor's frames are paced at 60 per second, like a
// window's frames, and each presents through the platform's GPU into a texture the size of the window. Between them,
// the page's thread runs its event loop: the load's tasks, and the rendering updates that the window runs at its own
// pace, each of which commits its frame to the compositor. No scripts run.
//
// A measure is a number of samples. Its row gives what a typical sample cost on the process's CPUs, as harnessCounters
// counts it, which is comparable from run to run. The row also gives the median and the worst time that a sample took,
// which show what a user waits for but vary with the machine. A frame after the load runs its rendering update before
// it presents, so that each sample's cost is its own. The rows that time the load as it paces with the frames have only
// the times:
//   - load: the whole load's cost and its end; the first frame presented; the longest time the page's thread took
//     between two of the compositor's frames; the longest time the compositor's frame took; the longest rendering
//     update, which a change made meanwhile, such as a hover, waits for; the total time of the rendering updates; and
//     the hovers made during the load, each timed to the committed frame that shows it
//   - scroll: frames presented across the document after the load, visiting each position once and then again
//   - hover: hit testing a point, and a frame after the hovered element changes; and hit testing a point after an
//     element's opacity changed, as a transition on hover changes it
//   - navigate: a click on a link to a fragment of the document, through the frame that shows the target
//   - geometry: a script's read of the bounding rectangle of an element at the end of the document, after the script
//     changed the paint or the layout of an element in the middle, or the viewport's scroll
//   - restyle: a change to the root's font size, which restyles every element, through a read of a computed style at
//     the end of the document, as a script that waits on a restyle of the document would do
//   - resize: a frame in a viewport of another width, and back
//   - select: a drag that selects across the window, each move with the frame that shows what it selected, and then
//     a select all and its frame
//   - semantics: the page's semantic tree made, with bounds, as a reader of the tree asks for it, with its node count
//     and the memory that the process holds once it is made (harnessMemory)
//
// `--restyle-threads` sets the number of threads that a restyle divides its work among
// (PrDomAgentOptions::restyleThreads).
//
// Usage: doc_bench <page.html | page.pdf> [--pixel-ratio <pixels per px>] [--restyle-threads N]

#include "pr/app_keymap.h"
#include "pr/assert.h"
#include "pr/compress_select.h"
#include "pr/css_presentation.h"
#include "pr/css_view.h"
#include "pr/draw_gpu.h"
#include "pr/draw_renderer.h"
#include "pr/draw_renderer_backend.h"
#include "pr/fetch.h"
#include "pr/fetch_select.h"
#include "pr/font_bundle.h"
#include "pr/font_select.h"
#include "pr/font_set.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/html.h"
#include "pr/html_page.h"
#include "pr/html_semantics.h"
#include "pr/html_view.h"
#include "pr/image_select.h"
#include "pr/layout_compositor.h"
#include "pr/layout_query.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/net_null.h"
#include "pr/semantic.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/text_builtin.h"
#include "pr/thread.h"

#include "tools/harness/harness.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/harness_gpu.h"
#include "tools/harness/harness_resources.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace harness;
using namespace pr;

namespace {

// The time in milliseconds that the device has spent executing the frames presented so far.
double gpuMillis = 0;

// The window the page presents in, in CSS pixels, and the frames' pacing.
constexpr float kWidth = 1024;
constexpr float kHeight = 768;
constexpr double kFrameMillis = 1000.0 / 60;

// The longest time that a load may take before the benchmark gives up on it.
constexpr double kLoadLimit = 120000;

// The number of frames between the load's hovers, once the page presents.
constexpr uint32_t kLoadHoverFrames = 12;

// The number of samples of each measure after the load. A sample's counts barely vary, so a few samples cover what the
// measure visits.
constexpr uint32_t kScrollSamples = 40;
constexpr uint32_t kHoverSamples = 50;
constexpr uint32_t kLinkSamples = 10;
constexpr uint32_t kGeometrySamples = 10;
constexpr uint32_t kRestyleSamples = 2;
constexpr uint32_t kResizeSamples = 2;
constexpr uint32_t kDragSamples = 30;
constexpr uint32_t kSelectAllSamples = 2;

// Where a drag that selects starts and ends in the window: from the first point that holds text below the top left of a
// typical page's content, looking a step at a time down, to the bottom right of the window.
constexpr PrVec2 kSelectFrom{120, 120};
constexpr float kSelectStep = 8;
constexpr PrVec2 kSelectTo{900, 740};

// The milliseconds since the bench's first reading, on the system's clock, which the page runs on.
double now() {
    static const PrClockTime kFirst = prClockNow(systemClock());
    return prClockElapsed(systemClock(), kFirst);
}

std::string readFile(const std::filesystem::path& path, bool* ok) {
    std::ifstream file(path, std::ios::binary);
    std::stringstream text;
    text << file.rdbuf();
    *ok = file.good() || file.eof();
    return text.str();
}

// The samples of a measure: the time that each took, and what each cost.
struct Measure {
    std::vector<double> times;
    std::vector<HarnessCounters> costs;

    // Takes a sample of `run`.
    template <typename Run>
    void sample(Run run) {
        HarnessCounters from = harnessCounters();
        from.gpu = gpuMillis;
        run();
        HarnessCounters to = harnessCounters();
        to.gpu = gpuMillis;
        add(harnessSpent(from, to));
    }

    void add(const HarnessCounters& cost) {
        times.push_back(cost.millis);
        costs.push_back(cost);
    }

    // Returns the mean cost of the samples, excluding the fifth with the most instructions and the fifth with the
    // least. A one-off cost in one sample, such as filling a cache, does not move it.
    HarnessCounters typical() const {
        std::vector<HarnessCounters> sorted = costs;
        std::sort(sorted.begin(), sorted.end(),
            [](const HarnessCounters& a, const HarnessCounters& b) { return a.instructions < b.instructions; });
        size_t trim = sorted.size() / 5;
        HarnessCounters sum{};
        for (size_t i = trim; i < sorted.size() - trim; ++i)
            sum = harnessSum(sum, sorted[i]);
        return harnessEach(sum, double(sorted.size() - 2 * trim));
    }
};

struct Bench {
    PrFontSet* fonts = nullptr;
    PrFontSystem* system = nullptr;
    PrTextShaper* shaper = nullptr;
    PrTextFont* font = nullptr;     // the page's default text font
    PrCompressCodecSet* compress = nullptr;
    PrImageCodecSet* images = nullptr;  // decodes the page's images
    PrDomAgent* agent = nullptr;

    // The loop of the page's fetches, which the page's thread runs before it looks for a task, and the built-in
    // fetcher, which reads the page's file: URLs.
    PrNet* net = nullptr;
    PrFetchNetwork* fetcher = nullptr;

    PrHtmlPage* page = nullptr;
    PrHtmlView* view = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrGpuDevice* device = nullptr;
    PrDrawRenderer* renderer = nullptr;
    PrDrawFrame* frame = nullptr;
    PrGpuTexture target{};
    uint32_t width = 0;
    uint32_t height = 0;
    float pixelRatio = 2;           // target pixels per CSS pixel
    uint32_t restyleThreads = 0;    // in the form that PrDomAgentOptions takes
    PrTaskPool* workers = nullptr;  // the threads that share the agent's work with the page's thread, such as restyles
    double presented = 0;           // how long the last present took, up to the device finishing it

    // The frames that the view committed: how many, the time of the last that changed what the page shows, the longest
    // and the total time of their rendering updates.
    uint32_t frames = 0;
    double lastChange = 0;
    double longestFrame = 0;
    double framesTook = 0;
};

// Returns true if a frame's layout changed what the page shows.
bool changedBy(const PrHtmlViewFrameStats& frame) {
    const PrLayoutTreeStats& laid = frame.layout;
    return frame.laidOut && (laid.blocksLaidOut != 0 || laid.linesLaidOut != 0 || laid.layersRecorded != 0);
}

// Counts a frame that the view committed (PrHtmlViewDesc::presented).
void framePresented(void* PR_NULLABLE context, const PrHtmlViewFrameStats* frame) {
    Bench& b = *static_cast<Bench*>(context);
    ++b.frames;
    if (changedBy(*frame))
        b.lastChange = now();
    b.longestFrame = std::max(b.longestFrame, frame->millis);
    b.framesTook += frame->millis;
}

// Presents a frame into the target and waits for the device, as a window's present would before the next frame. The
// pass clears to the frame's canvas color, which fills the canvas in place of the play.
void present(void* PR_NULLABLE context, const PrDrawPlay* play, PrColor16 canvasColor) {
    Bench& b = *static_cast<Bench*>(context);
    double started = now();
    PrGpuCommands* commands = nullptr;
    if (!prGpuCommandsBegin(b.device, nullptr, &commands))
        return;
    PrDrawTarget target{.extent = {b.width, b.height}, .format = PrPixelFormat_Bgra8, .commands = commands};
    if (prDrawFramePrepare(b.frame, play, &target) == PrStatus_Ok) {
        PrColor canvas = prColorFromColor16(canvasColor);
        PrColor clear{canvas.r * canvas.a, canvas.g * canvas.a, canvas.b * canvas.a, canvas.a};
        prGpuCommandsTextureBarrier(commands, b.target, PrGpuSubresources{}, PrGpuAccessFlag_ShaderRead,
            PrGpuAccessFlag_ColorAttachment);
        PrGpuPassDesc pass = prGpuPassDescColor(b.target, PrGpuLoad_Clear, clear);
        PrGpuPass* encoder = prGpuPassBegin(commands, &pass);
        prDrawFrameRender(b.frame, encoder, PrIVec2{0, 0});
        prGpuPassEnd(encoder);
        prGpuCommandsTextureBarrier(commands, b.target, PrGpuSubresources{},
            PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_ShaderRead);
    }
    gpuMillis += gpuSubmitAndWait(commands) * 1000;
    b.presented = now() - started;
}

bool setUp(Bench& b) {
    b.fonts = prFontSetCreate(nullptr);
    PrFontBundle bundle = PrFontBundle_Complete;
    prFontBundleInstall(b.fonts, programResources(), &bundle, 1);
    b.system = prFontSystemCreate(PrFontSystemBackend_Default, systemFiles());
    prFontSetSetSystem(b.fonts, b.system);
    b.shaper = prTextBuiltinCreate();
    b.compress = prCompressCodecSetCreateDefault();
    b.images = prImageCodecSetCreateDefault(b.compress);
    PrTextFontDesc defaultFontDesc{.set = b.fonts, .style = prFontStyleDefault()};
    b.font = prTextFontCreate(&defaultFontDesc);

    PrDrawExecutor* executor = nullptr;
    if (gpuDeviceCreate(PrGpuBackend_Default, nullptr, &b.device) != PrStatus_Ok ||
            prDrawGpuCreate(b.device, nullptr, &executor) != PrStatus_Ok ||
            prDrawRendererCreate(executor, nullptr, &b.renderer) != PrStatus_Ok)
        return false;
    b.frame = prDrawFrameCreate(b.renderer);
    b.width = uint32_t(kWidth * b.pixelRatio);
    b.height = uint32_t(kHeight * b.pixelRatio);
    PrGpuTextureDesc textureDesc = prGpuTextureDesc2d(PrGpuFormat_Bgra8, PrUVec2{b.width, b.height},
        PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
    return prGpuTextureCreate(b.device, &textureDesc, &b.target) == PrStatus_Ok;
}

void tearDown(Bench& b) {
    prHtmlViewDestroy(b.view);
    prLayoutCompositorDestroy(b.compositor);
    prHtmlPageDestroy(b.page);
    prNetNullRun(b.net);
    prFetchNetworkDestroy(b.fetcher);
    prDomAgentDestroy(b.agent);
    prTaskPoolDestroy(b.workers);
    prNetDestroy(b.net);
    prTextFontRelease(b.font);
    prImageCodecSetDestroy(b.images);
    prCompressCodecSetDestroy(b.compress);
    prTextShaperDestroy(b.shaper);
    prFontSetDestroy(b.fonts);
    prFontSystemDestroy(b.system);
    if (b.device != nullptr)
        prGpuTextureRelease(b.device, b.target);
    prDrawFrameDestroy(b.frame);
    prDrawRendererDestroy(b.renderer);
    prGpuDeviceDestroy(b.device);
}

// Runs a frame after the load: runs the rendering update in a viewport of `extent`, which commits the frame, then
// presents it.
void frameNow(Bench& b, PrVec2 extent) {
    prHtmlViewSetViewport(b.view, extent);
    prHtmlViewFlush(b.view);
    prLayoutCompositorFrame(b.compositor);
}

// Prints a row: the comma before it unless it is the first row, its name, the time, the fields in `rest`, and the cost
// of a sample of `measure` if there is one.
void row(bool& first, const char* name, double time, const char* rest, const Measure* PR_NULLABLE measure) {
    PrTextBuffer out{};
    harnessAppendFormat(&out, "%s\n  {\"name\": \"%s\", \"time\": %.4f%s", first ? "" : ",", name, time, rest);
    if (measure != nullptr && !measure->costs.empty()) {
        HarnessCounts counts{};
        harnessCountsAdd(&counts, "time", measure->typical());
        harnessCountsWrite(&counts, &out);
    }
    prTextBufferAppend(&out, "}");
    fwrite(out.data, 1, out.size, stdout);
    prTextBufferReset(&out);
    first = false;
}

// Prints a measure's row: the median and the worst time of its samples, the fields in `extra`, and what a sample cost.
void row(bool& first, const char* name, const Measure& measure, const char* extra = "") {
    std::vector<double> sorted = measure.times;
    std::sort(sorted.begin(), sorted.end());
    double median = sorted.empty() ? 0 : sorted[sorted.size() / 2];
    double worst = sorted.empty() ? 0 : sorted.back();
    char rest[192];
    std::snprintf(rest, sizeof(rest), ", \"worst\": %.4f, \"samples\": %zu%s", worst, sorted.size(), extra);
    row(first, name, median, rest, &measure);
}

// Prints a row with only a time.
void row(bool& first, const char* name, double time) {
    row(first, name, time, "", nullptr);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    const char* page = nullptr;
    Bench b;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--pixel-ratio") == 0 && i + 1 < argc)
            b.pixelRatio = std::strtof(argv[++i], nullptr);
        else if (std::strcmp(argv[i], "--restyle-threads") == 0 && i + 1 < argc)
            b.restyleThreads = uint32_t(std::strtoul(argv[++i], nullptr, 10));
        else
            page = argv[i];
    }
    if (page == nullptr) {
        fprintf(stderr, "usage: doc_bench <page.html> [--pixel-ratio <pixels per px>] [--restyle-threads N]\n");
        return 2;
    }
    bool ok = false;
    std::string source = readFile(page, &ok);
    if (!ok || !setUp(b)) {
        fprintf(stderr, "doc_bench: cannot read %s, or no GPU device\n", page);
        return 1;
    }
    uint32_t threads = b.restyleThreads != 0 ? b.restyleThreads : prThreadHardwareCount();
    if (threads > 1)
        b.workers = prTaskPoolCreate(PrTaskPoolBackend_Default, threads - 1);
    PrDomAgentOptions agentOptions = prDomAgentOptionsDefault();
    agentOptions.restyleThreads = b.restyleThreads;
    agentOptions.restylePool = b.workers;
    b.agent = prDomAgentCreate(systemClock(), &agentOptions);
    b.net = prNetNullCreate(manualClock());
    PrFetchNetworkDesc fetcherDesc{.net = b.net, .clock = systemClock(), .fs = systemFiles(), .compress = b.compress};
    b.fetcher = prFetchNetworkCreate(PrFetchNetworkBackend_Default, &fetcherDesc);
    PrHtmlHost host = prHtmlHostDefault(systemClock());
    host.context = &b;
    host.fetcher = b.fetcher;
    host.agent = b.agent;
    host.font = b.font;
    host.shaper = b.shaper;
    host.images = b.images;
    host.compress = b.compress;
    b.page = prHtmlPageCreate(&host);
    PrLayoutCompositorDesc compositorDesc{
        .context = &b,
        .clock = systemClock(),
        .present = present,
        .target = [](void* PR_NULLABLE context) {
            float ratio = static_cast<Bench*>(context)->pixelRatio;
            return prAffine2Scale(PrVec2{ratio, ratio});
        },
        .canvasFilled = true,
    };
    b.compositor = prLayoutCompositorCreate(&compositorDesc);
    PrHtmlViewDesc viewDesc{
        .page = b.page,
        .compositor = b.compositor,
        .presented = framePresented,
        .presentedContext = &b,
    };
    b.view = prHtmlViewCreate(&viewDesc);
    std::string url = "file://" + std::filesystem::absolute(page).lexically_normal().string();
    PrVec2 extent{kWidth, kHeight};
    PrAppDisplay display = prAppDisplayDefault();
    display.pixelRatio = b.pixelRatio;
    prHtmlViewSetDisplay(b.view, &display);
    prHtmlViewSetViewport(b.view, extent);

    // The load, frame by frame.
    HarnessCounters loadFrom = harnessCounters();
    double started = now();
    // A PDF loads as the PDF viewer's document, which the engine builds to show it.
    bool pdf = std::filesystem::path(page).extension() == ".pdf";
    PrHtmlResponseHeaders headers{.contentType = "application/pdf"};
    prHtmlPageBeginLoad(b.page, url, pdf ? &headers : nullptr);
    prHtmlPageAppendLoad(b.page, source);
    prHtmlPageEndLoad(b.page);
    PrCssPresentation* presentation = prHtmlPagePresentation(b.page);
    double firstFrame = 0;
    double longestPage = 0;
    double longestCompositor = 0;
    bool settled = false;
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(b.page));
    uint32_t seed = 1;
    auto random = [&](float range) {
        seed = seed * 1103515245u + 12345u;
        return float((seed >> 8) % 10000) / 10000.0f * range;
    };
    // A hover during the load: when it was made, and the frames committed before it, which do not show it.
    Measure loadHovers;
    double hoverMade = 0;
    uint32_t hoverFrames = 0;
    uint32_t presentedFrames = 0;  // the frames presented since the first, which pace the load's hovers

    // Runs the loop of the page's fetches, and returns the delay until a task of the page can run.
    auto taskDelay = [&] {
        prNetNullRun(b.net);
        return prDomAgentNextTaskDelay(b.agent);
    };
    while (!settled && now() - started < kLoadLimit) {
        double frameStart = now();
        // The pointer moves over the page as it loads, as a user's would. The next rendering update hovers it.
        if (firstFrame != 0 && hoverMade == 0 && ++presentedFrames % kLoadHoverFrames == 0) {
            hoverMade = now();
            PrAppEvent move{
                .kind = PrAppEventKind_PointerMove,
                .time = prClockNow(systemClock()),
                .pointer = {.position = PrVec2{random(kWidth), random(kHeight)}},
            };
            prHtmlViewEvent(b.view, &move);
            hoverFrames = b.frames;
        }
        // The page's thread runs its event loop until the compositor's next frame: the load's tasks, and the rendering
        // updates as they come due.
        double deadline = frameStart + kFrameMillis;
        for (double delay = taskDelay(); now() < deadline; delay = taskDelay()) {
            if (delay == 0) {
                prDomAgentRunTask(b.agent);
                continue;
            }
            double rest = deadline - now();
            prDomAgentWait(b.agent, delay > 0 && delay < rest ? delay : rest);
        }
        // The frame that shows a hover is the first committed after it.
        if (hoverMade != 0 && b.frames > hoverFrames) {
            loadHovers.times.push_back(now() - hoverMade);
            hoverMade = 0;
        }
        double pageDone = now();
        longestPage = std::max(longestPage, pageDone - frameStart);
        prLayoutCompositorFrame(b.compositor);
        double compositorDone = now();
        longestCompositor = std::max(longestCompositor, compositorDone - pageDone);
        if (firstFrame == 0 && prLayoutCompositorStats(b.compositor).frames != 0)
            firstFrame = compositorDone - started;
        bool loaded = prHtmlDocumentReadyState(document) == PrHtmlDocumentReadyState_Complete;
        settled = b.frames > 1 && loaded && taskDelay() != 0 && !prHtmlPageRendersNext(b.page);
    }
    Measure loaded;
    loaded.add(harnessSpent(loadFrom, harnessCounters()));
    bool first = true;
    printf("[");
    row(first, "load", b.lastChange - started, "", &loaded);
    row(first, "load first frame", firstFrame);
    row(first, "load longest page frame", longestPage);
    row(first, "load longest compositor frame", longestCompositor);
    row(first, "load longest rendering update", b.longestFrame);
    row(first, "load rendering updates", b.framesTook);
    row(first, "load hover", loadHovers);

    // Scrolls the viewport through the document on the compositor, to each position once and then again.
    PrLayoutScrollInfo info{};
    prLayoutNodeScrollInfo(prCssPresentationTree(presentation), kPrLayoutNodeNone, &info);
    Measure cold;
    Measure warm;
    for (uint32_t pass = 0; pass < 2; ++pass) {
        PrLayoutUnit at{0};
        for (uint32_t i = 0; i < kScrollSamples; ++i) {
            PrLayoutUnit to{int32_t(info.range.bottom * i / (kScrollSamples - 1))};
            prLayoutCompositorScroll(b.compositor, 0, kPrLayoutNodeNone, PrLayoutVec{PrLayoutUnit{0}, to - at});
            at = to;
            (pass == 0 ? cold : warm).sample([&] { prLayoutCompositorFrame(b.compositor); });
        }
        prLayoutCompositorScroll(b.compositor, 0, kPrLayoutNodeNone, PrLayoutVec{PrLayoutUnit{0}, -at});
    }
    // The page takes the offsets back at its next frame.
    frameNow(b, extent);
    row(first, "scroll frame first visit", cold);
    row(first, "scroll frame", warm);

    // Scrolls the page as a user's wheel does, by an event to the view, to each position once and then again. A sample
    // is the event and the frame that shows what the page painted where it scrolled to, once its job is done.
    Measure paintedCold;
    Measure paintedWarm;
    for (uint32_t pass = 0; pass < 2; ++pass) {
        float at = 0;
        for (uint32_t i = 1; i <= kScrollSamples; ++i) {
            float to = prLayoutScrollRangeToPx(info.range).bottom * float(i) / float(kScrollSamples);
            PrAppEvent wheel{
                .kind = PrAppEventKind_Scroll,
                .scroll = {.position = PrVec2{kWidth / 2, kHeight / 2}, .delta = PrVec2{0, to - at}},
            };
            at = to;
            (pass == 0 ? paintedCold : paintedWarm).sample([&] {
                wheel.time = prClockNow(systemClock());
                prHtmlViewEvent(b.view, &wheel);
                frameNow(b, extent);
            });
        }
        PrAppEvent home{
            .kind = PrAppEventKind_Scroll,
            .time = prClockNow(systemClock()),
            .scroll = {.position = PrVec2{kWidth / 2, kHeight / 2}, .delta = PrVec2{0, -at}},
        };
        prHtmlViewEvent(b.view, &home);
        frameNow(b, extent);
    }
    row(first, "scroll painted first visit", paintedCold);
    row(first, "scroll painted", paintedWarm);

    // Hovers points of the window, at the top of the document.
    Measure hits;
    Measure hovers;
    for (uint32_t i = 0; i < kHoverSamples; ++i) {
        PrLayoutVec point = prLayoutVecFromPx(PrVec2{random(kWidth), random(kHeight)});
        PrDomNode* node = nullptr;
        hits.sample([&] { node = prCssPresentationHitTest(presentation, point); });
        PrDomElement* element = node != nullptr ? prDomElementQuery(prDomNodeAsEventTarget(node)) : nullptr;
        if (element == nullptr && node != nullptr)
            element = prDomNodeParentElement(node);
        hovers.sample([&] {
            prHtmlDocumentSetHover(document, element);
            frameNow(b, extent);
        });
    }
    row(first, "hover hit test", hits);
    row(first, "hover frame", hovers);

    // Changes the opacity of a link in the window, and hit tests a point in the frame that shows it.
    PrDomHtmlCollection* links = prDomHtmlCollectionCreateByTagName(prDomDocumentAsNode(document), "a");
    Measure effectHits;
    if (prDomHtmlCollectionLength(links) != 0) {
        PrDomElement* faded = prDomHtmlCollectionElementAt(links, 0);
        for (uint32_t i = 0; i < kHoverSamples; ++i) {
            prDomElementSetAttribute(faded, "style", i % 2 == 0 ? "opacity: 0.5" : "opacity: 0.75");
            frameNow(b, extent);
            PrLayoutVec point = prLayoutVecFromPx(PrVec2{random(kWidth), random(kHeight)});
            effectHits.sample([&] { prCssPresentationHitTest(presentation, point); });
        }
        prDomElementRemoveAttribute(faded, "style");
        frameNow(b, extent);
    }
    row(first, "hit test after effect", effectHits);

    // Clicks links to fragments of the document, spread through it.
    Measure navigations;
    std::vector<PrDomElement*> fragments;
    for (uint32_t i = 0; i < prDomHtmlCollectionLength(links); ++i) {
        PrDomElement* link = prDomHtmlCollectionElementAt(links, i);
        PrStringView href = prDomElementGetAttribute(link, "href");
        if (href.size > 1 && href.data[0] == '#')
            fragments.push_back(link);
    }
    for (uint32_t i = 0; i < kLinkSamples && !fragments.empty(); ++i) {
        PrDomElement* link = fragments[size_t(i) * fragments.size() / kLinkSamples];
        PrDomMouseEventInit init = prDomMouseEventInitDefault();
        init.ui.event.bubbles = true;
        init.ui.event.cancelable = true;
        navigations.sample([&] {
            init.ui.event.timeStamp = prClockNow(systemClock());
            PrDomMouseEvent* click = prDomMouseEventCreate("click", &init);
            prDomEventTargetDispatchEvent(prDomNodeAsEventTarget(prDomElementAsNode(link)),
                prDomMouseEventAsEvent(click), nullptr);
            prDomEventRelease(prDomMouseEventAsEvent(click));
            frameNow(b, extent);
        });
    }
    prDomHtmlCollectionDestroy(links);
    row(first, "navigate", navigations);

    // Reads geometry after a change, as a script that writes and then reads does. Each read waits for what the change
    // needs.
    if (!fragments.empty()) {
        PrDomElement* written = fragments[fragments.size() / 2];
        PrDomElement* read = fragments.back();
        Measure afterPaint;
        Measure afterLayout;
        Measure afterScroll;
        auto sample = [&](Measure& measure) { measure.sample([&] { prCssElementGetBoundingClientRect(read); }); };
        for (uint32_t i = 0; i < kGeometrySamples; ++i) {
            prDomElementSetAttribute(written, "style", i % 2 == 0 ? "color: red" : "color: blue");
            sample(afterPaint);
            prDomElementSetAttribute(written, "style", i % 2 == 0 ? "padding-top: 3px" : "padding-top: 5px");
            sample(afterLayout);
            PrLayoutScrollVec scroll = prLayoutScrollVecFromPx(PrDVec2{0, double(100 + 50 * i)});
            prCssPresentationSetScroll(presentation, kPrLayoutNodeNone, scroll);
            sample(afterScroll);
        }
        prDomElementRemoveAttribute(written, "style");
        prCssPresentationSetScroll(presentation, kPrLayoutNodeNone, PrLayoutScrollVec{});
        frameNow(b, extent);
        row(first, "geometry after paint", afterPaint);
        row(first, "geometry after layout", afterLayout);
        row(first, "geometry after scroll", afterScroll);
    }

    // Restyles the whole document for a script that reads a style and waits for the restyle.
    Measure restyles;
    PrDomElement* root = prDomDocumentElement(document);
    PrDomElement* last = fragments.empty() ? root : fragments.back();
    PrCssDeclarationName color{};
    const PrCssStyleDeclaration* computed =
        prCssStylePropertiesAsCssStyleDeclaration(prCssElementComputedStyle(last, PrStringView{}));
    prCssStyleDeclarationNameFromText(computed, "color", &color);
    for (uint32_t i = 0; i < kRestyleSamples; ++i) {
        prDomElementSetAttribute(root, "style", i % 2 == 0 ? "font-size: 17px" : "font-size: 16px");
        restyles.sample([&] {
            PrRawString value = prCssStyleDeclarationGetPropertyValue(computed, &color);
            prRawStringReset(&value);
        });
        // The frame lays out the new styles before the next sample.
        frameNow(b, extent);
    }
    prDomElementRemoveAttribute(root, "style");
    frameNow(b, extent);
    row(first, "restyle", restyles);

    // Resizes the viewport and back.
    Measure resizes;
    for (uint32_t i = 0; i < kResizeSamples; ++i) {
        PrVec2 size = i % 2 == 0 ? PrVec2{kWidth - 124, kHeight} : extent;
        resizes.sample([&] { frameNow(b, size); });
    }
    row(first, "resize", resizes);

    // Selects text as a user drags down the window, a move a frame, from the first point down its left side where a
    // press places a caret, and then selects all of it. A sample is a move and the frame that shows what it selected.
    Measure drags;
    PrDomSelection* selection = prDomDocumentSelection(document);
    PrAppEvent pointer{.kind = PrAppEventKind_PointerMove, .pointer = {.clicks = 1}};
    auto send = [&](PrAppEventKind kind, PrVec2 position) {
        pointer.kind = kind;
        pointer.time = prClockNow(systemClock());
        pointer.pointer.position = position;
        prHtmlViewEvent(b.view, &pointer);
    };
    PrVec2 from{kSelectFrom.x, kSelectFrom.y};
    for (; from.y < kSelectTo.y; from.y += kSelectStep) {
        send(PrAppEventKind_PointerMove, from);
        send(PrAppEventKind_PointerDown, from);
        bool caret = prDomSelectionRangeCount(selection) != 0;
        send(PrAppEventKind_PointerUp, from);
        if (caret)
            break;
    }
    frameNow(b, extent);
    send(PrAppEventKind_PointerDown, from);
    frameNow(b, extent);
    for (uint32_t i = 1; i <= kDragSamples; ++i) {
        float t = float(i) / float(kDragSamples);
        PrVec2 to{from.x + (kSelectTo.x - from.x) * t, from.y + (kSelectTo.y - from.y) * t};
        drags.sample([&] {
            send(PrAppEventKind_PointerMove, to);
            frameNow(b, extent);
        });
    }
    send(PrAppEventKind_PointerUp, kSelectTo);
    frameNow(b, extent);
    PrRawString dragged = prCssSelectionToString(selection);
    char draggedText[64];
    std::snprintf(draggedText, sizeof(draggedText), ", \"selected\": %zu", prRawStringView(&dragged).size);
    prRawStringReset(&dragged);
    row(first, "select drag", drags, draggedText);
    Measure selectAll;
    for (uint32_t i = 0; i < kSelectAllSamples; ++i) {
        prDomSelectionRemoveAllRanges(selection);
        frameNow(b, extent);
        PrAppEvent key{.kind = PrAppEventKind_KeyDown, .modifiers = kPrAppPrimaryModifier, .keyboard = {.key = 'A'}};
        selectAll.sample([&] {
            key.time = prClockNow(systemClock());
            prHtmlViewEvent(b.view, &key);
            frameNow(b, extent);
        });
        key.kind = PrAppEventKind_KeyUp;
        key.time = prClockNow(systemClock());
        prHtmlViewEvent(b.view, &key);
    }
    PrRawString all = prCssSelectionToString(selection);
    char allText[64];
    std::snprintf(allText, sizeof(allText), ", \"selected\": %zu", prRawStringView(&all).size);
    prRawStringReset(&all);
    row(first, "select all", selectAll, allText);
    prDomSelectionRemoveAllRanges(selection);
    frameNow(b, extent);

    // Makes the page's semantic tree.
    PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
    Measure semantics;
    prHtmlViewFlush(b.view);
    semantics.sample([&] { prHtmlSemanticsAppend(b.page, tree, kPrSemanticRoot, PrHtmlSemanticsFlag_Bounds); });
    char counted[96];
    std::snprintf(counted, sizeof(counted), ", \"nodes\": %u, \"memory\": %llu", prSemanticTreeNodeCount(tree),
        static_cast<unsigned long long>(harnessMemory()));
    row(first, "semantics", semantics.times[0], counted, &semantics);
    prSemanticTreeDestroy(tree);
    printf("\n]\n");
    tearDown(b);
    return 0;
}
