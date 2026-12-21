// Command-line host for the engine's JavaScript APIs.
//
// Evaluates scripts, or loads HTML pages in a page host (tools/shell/page_host.h). --html loads a page by its URL, or
// by its path, which loads at its file: URL. --font installs a font for the pages, under the family that its name table
// gives.
//
// --network fetches over sockets, as a browser does, rather than answering each fetch on the shell's thread in a fixed
// order. --resolve <host> <address> resolves a host, or each subdomain of `*.<name>`, to an address, as a hosts file
// does, and --ca <pem> trusts a certificate authority besides the system's. --cache <directory> keeps the HTTP cache on
// disk in the directory, where it outlives the run, as a browser's does. Each implies --network. --virtual-time runs
// the pages on a virtual clock that advances only when they wait (PageHost::useVirtualTime). --server-control <port>
// asks the control of a server on the loopback at the port whether the pages' requests sleep on purpose, so that the
// virtual clock moves for those sleeps alone (PageHost::setServerControl), and tells it where the network's clock
// stands before each run answers (PageHost::settleNetwork).
//
// --screenshot writes the next page's rendering as a PNG once the run ends (PageHost::run), as WPT's reftests capture
// it: in the viewport, on white, with lib/draw's cpu renderer, or with `--renderer gpu` the renderer that lib/draw's
// selector creates for the platform's GPU device. --reference, which may repeat, names a page that the next page is
// compared with, as a reftest compares them. Once the run ends, each page is rendered as a screenshot is, and a line
// `REFTEST <json>` on stdout gives, for each reference in order, the figures of tools/suite/reftest.cpp's answer: the
// largest channel difference and the number of pixels that differ. --write <stem>, before the next page, writes what
// its screenshot and comparisons render, as tools/suite/reftest.py names a case's: the page at `<stem>.png`, each
// reference at `<stem>-ref.png` and its difference at `<stem>-diff.png`, numbered from the second reference on, as in
// `<stem>-ref2.png`. --viewport WxH sets the viewport that screenshots and --verify lay the pages out in. It is 800x600
// by default, the size that a window starts with and that WPT's reftests are captured in. The pages of suites/prax are
// laid out for 600x800. --pixel-ratio sets the target pixels per CSS pixel that pages render at and that screenshots
// and comparisons are taken at, 1 by default. A screenshot covers the viewport in target pixels, rounded up. A page
// that is captured, or compared with references, waits until it is ready to be captured, as WPT's reftest protocol has
// it wait: until its fonts are ready, it has rendered, and its root element no longer has the class `reftest-wait`
// (PageHost::setCaptureWait). When a screenshot or comparison is taken, a page whose root still has the class has not
// finished, which fails the run. --capture-wait <script> runs that script in each page that is captured in place of the
// protocol, once the page has loaded, and it calls stopRun() once the page is ready, as wptrunner's test-wait.js does.
// In a run served with --serve, a run's --capture-wait holds for that run alone. --wait, before a page, has it wait
// until it is ready as a captured page does, and captures nothing, as WPT's crashtests wait. A page that waits and
// never becomes ready ends the run as its timeout does.
//
// --draw-dump writes what the next page paints in the viewport as text, one item per line (prDrawPictureDump), once
// every page has settled, for a study of what pages draw. --plan-dump renders the next page on the device's renderer
// and writes the plan that it drew as text (prDrawPlanDump), for a study of what the renderer is asked to draw.
//
// --print, before the next page, renders the page and its references printed, as WPT's print reftests capture them
// (web-platform-tests docs, "Print Reftests"): each page of the printed document is rendered as its own image, of its
// page box's extent. A screenshot then writes the first page at its path and each later page n with `-page<n>` before
// the extension, and --write names the renders of a later page the same way, as in `<stem>-page2-ref.png`. --pages
// <ranges>, before the next page or reference, keeps only the pages of that document that the ranges name, numbered
// from 1, in the form of WPT's reftest-pages meta, as in `-2,4,6-`. The comparison of a printed page with a reference
// is a line `REFTEST <json>` that gives both documents' numbers of pages ("pageCounts"), and, if the numbers match, the
// figures of each pair of pages in order ("pages"). Two pages of different extents are compared over the extent that
// they share, from their top left.
//
// --pdf and --svg write the next page as a document of PDF or SVG (pr/draw_writer.h) once the run ends: the page
// printed for print media, as the pages of the page boxes that its @page rules give. --snapshot, before the next page,
// writes it instead as it renders in the viewport, as one page of the viewport's size. A PDF is tagged with the
// document's structure (pr/html_semantics.h), and its streams are compressed. --archival, before the next page, writes
// its documents for archiving (PrDrawWriterOptions::archival), a PDF as PDF/A-4. An SVG of several pages is a file for
// each page (documentFiles in tools/shell/document_files.h). The writer reads the page's images in memory, so a page
// that is written draws with a renderer in memory, as the cpu renderer is (prDrawRendererRendersInMemory).
//
// --content-language <tags>, before the next page, serves the page's file with that Content-Language, as a site's
// configuration gives the language of what it serves. It is the language of a document that declares none
// (html/#pragma-set-default-language), as Markdown without front matter does.
//
// --page-size WxH and --page-margin <px> set the page box that a printed document starts from before its @page rules
// apply, as a printer's paper and margins give it, in CSS pixels: a US letter page with no margins
// (prLayoutPageBoxDefault) unless they are given.
//
// --html also opens a page that tools/pages/pages.py captured, by its JSON file. The page is the HTML file beside the
// JSON, and loads at the URL that it was captured from. The resources that the capture saved are answered from their
// files, and those that it left out fail.
//
// --no-scripts loads the pages that follow without running their own scripts. --dark loads them for a user who prefers
// a dark color scheme.
//
// --shaper shapes the pages' text with the shaper of lib/text that it names, the default shaper otherwise, --hinting
// hints their fonts as the hinting that it names with the default hinter, none by default, and --media reads their
// media resources with the codec of lib/media that it names, the built-in codec otherwise, which decodes no frames.
// --audio plays their media elements' audio on the output of lib/audio that it names, and on none otherwise, and
// --audio-write writes what a memory output rendered to the WAVE file that it names when the run ends. Each sets the
// process's backend, so a served run (--serve) uses the backends that the process started with. A memory output in a
// process started with --virtual-time renders in step with the virtual clock (PageHost::paceAudio), so what it writes
// depends on nothing but the pages.
//
// --restyle-threads N restyles on N threads, including the event loop's own thread, as
// PrDomAgentOptions::restyleThreads describes: 0, the default, means one thread per core, and 1 means the event loop's
// thread alone. It must come before any page.
//
// --timeout stops the pages once that many milliseconds of the system's time have passed since it, interrupting a
// script that runs then, or, with --virtual-time, once they would wait on the virtual clock past that many milliseconds
// and a margin, as pages that wait on timers without end do (PageHost::setTimeout). The run then exits with status 124,
// as a run stopped by its deadline does, and answers what is asked of the pages as they stand. What the pages wrote is
// kept, which a run killed at its deadline may lose.
//
// --serve serves runs read from stdin in one process, which saves a process start for each run (serve).
//
// --timings reports on stderr how long each phase of a run took: loading the pages until the run ends, and, for each
// document written, its pagination and the file's write, and in a build that profiles (pr/perf.h), the paint of its
// pages, its structure and the writer.
//
// --draw-stats reports on stderr the work that a renderer on the device prepared for each page that it rendered
// (PrDrawStats), and the device's time on the frame's command buffer: its passes, the plan's splits, surfaces, draws
// and segments, what each pipeline drew, the surfaces that each cause made, and the surfaces that the frame keeps from
// one frame to the next.
//
// --render-again paints each page that it renders a second time, into a new list, and renders that list with the same
// renderer and frame, as a host's next frame of a page at rest would. --draw-stats then reports the second frame too. A
// second rendering whose pixels differ from the first's fails the run, saying so on stderr, and writes the second
// rendering beside the screenshot, as <stem>-again.png. The screenshot is the first rendering. With --repaint, the
// second paint records every box again, as the arrival of an image does during a page's load, instead of reusing what
// the first paint recorded.
//
// --scroll-frames N scrolls each page that it renders N times, after the second rendering if there is one, as a
// browser's compositor scrolls it between paints, and renders each frame from the scene that the last paint committed,
// both with the renderer that rendered the page, which reuses what its plans kept from the frames before, and with a
// new renderer of the same kind, made for that frame alone: a fresh plan. Each frame scrolls the viewport by
// --scroll-by X,Y, in CSS pixels, half the viewport's height down by default, or with --scroll-at X,Y, a point of the
// viewport, scrolls as a user's wheel there does, one gesture across the frames. A frame that differs from its fresh
// plan by more than a level in a channel, which the rounding of coordinates that the scroll moved makes, fails the run,
// saying so on stderr, and writes both beside the screenshot, as <stem>-scroll<frame>.png and
// <stem>-scroll<frame>-fresh.png. --draw-stats reports each frame too.
//
// --verify checks each page's presentation against a full recomputation (prCssPresentationVerify) after every rendering
// update and once the run ends, and writes each page's first failure to stderr as "<page>: presentation verify: ...".
// It checks the layout of each printed document's pages (prLayoutTreeVerify), which includes that no line crosses a
// page's edge, and writes a failure as "<page>: print verify: ...". A failure does not change the exit status, so a
// runner reads the pages' own results as it would without --verify.
//
// --gc-stress has lib/js collect at every safepoint, which in a build with assertions checks each collection's marks
// against a full mark from scratch and fails at a missing write barrier.

#include "pr/assert.h"
#include "pr/audio_memory.h"
#include "pr/audio_mixer.h"
#include "pr/audio_select.h"
#include "pr/compress.h"
#include "pr/compress_select.h"
#include "pr/draw_cpu.h"
#include "pr/draw_glyph.h"
#include "pr/draw_glyph_bitmap.h"
#include "pr/draw_glyph_svg.h"
#include "pr/draw_renderer.h"
#include "pr/draw_renderer_backend.h"
#include "pr/draw_writer_select.h"
#include "pr/file.h"
#include "pr/float.h"
#include "pr/font_hinter.h"
#include "pr/font_select.h"
#include "pr/gpu_select.h"
#include "pr/image.h"
#include "pr/image_select.h"
#include "pr/layout_page.h"
#include "pr/media.h"
#include "pr/media_select.h"
#include "pr/mem.h"
#include "pr/perf.h"
#include "pr/semantic.h"
#include "pr/string_ops.h"
#include "pr/task_select.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/thread.h"
#include "pr/time.h"

#include "tools/harness/compare.h"
#include "tools/harness/harness.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/harness_gpu.h"
#include "tools/harness/harness_png.h"
#include "tools/harness/harness_streams.h"
#include "tools/shell/device_render.h"
#include "tools/shell/page_host.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <utility>
#include <vector>

using namespace harness;
using namespace pr;
using namespace shell;
using page_host::Media;
using page_host::Page;
using page_host::PageHost;

namespace {

// The viewport that a window starts with (css_media.cpp), which WPT's reftests are captured in.
constexpr PrVec2 kDefaultViewport = {800, 600};

// The renderers that render screenshots and comparisons, as --renderer names them: lib/draw's CPU renderer, in memory,
// and the renderer that lib/draw's selector creates for the platform's GPU device.
enum { Renderer_Cpu, Renderer_Gpu };
typedef uint8_t Renderer;

// The renderers that captures are drawn with. A renderer on the device, and the device, are made on first use, and kept
// for the process, which a served shell renders many pages in.
struct Renderers {
    // The codecs that the renderers decode bitmap glyphs with. main owns them.
    const PrImageCodecSet* images = nullptr;
    const PrCompressCodecSet* compress = nullptr;

    // The cpu renderer, the decoders of its bitmap and SVG glyphs, and the texture cache on its device, which the
    // decoders realize the glyphs' images in. main owns the cache.
    PrDrawRenderer* cpu = nullptr;
    PrDrawGlyphDecoderSet* PR_NULLABLE cpuGlyphs = nullptr;
    PrDrawRendererOptions cpuOptions = prDrawRendererOptionsDefault();

    // What a cpu renderer is made of: its memory device, and the workers that its executor draws on. main owns them.
    PrGpuDevice* PR_NULLABLE memory = nullptr;
    PrTaskPool* PR_NULLABLE workers = nullptr;
    PrTextureCache* PR_NULLABLE cpuTextures = nullptr;

    DeviceRender* device = nullptr;
    bool deviceTried = false;   // true once `device` was created, or failed to be

    // Plays the pages that the renderers draw.
    PrLayoutPlayer* player = prLayoutPlayerCreate();

    // The renderers outlive the pages that they present, so they are destroyed after the page host. Each renderer is
    // destroyed before the glyph decoder that it uses.
    ~Renderers() {
        prLayoutPlayerDestroy(player);
        deviceRenderDestroy(device);
        prDrawRendererDestroy(cpu);
        prDrawGlyphDecoderSetDestroy(cpuGlyphs);
    }
};

// Returns the renderer on the platform's GPU device, or null if the build has no renderer for the device.
DeviceRender* PR_NULLABLE deviceRenderer(Renderers& r) {
    if (!r.deviceTried) {
        r.device = deviceRenderCreate(r.images, r.compress);
        r.deviceTried = true;
    }
    return r.device;
}

// Returns the texture cache on the device that `renderer` renders on, or null if there is none. A page realizes its
// images in the cache of the renderer that draws it, because a renderer draws only the textures of its own device.
PrTextureCache* PR_NULLABLE texturesOf(Renderers& r, Renderer renderer) {
    if (renderer == Renderer_Cpu)
        return r.cpuTextures;
    DeviceRender* device = deviceRenderer(r);
    return device != nullptr ? deviceRenderTextures(device) : nullptr;
}

// Returns `renderer`, or null if there is none.
PrDrawRenderer* PR_NULLABLE rendererOf(Renderers& r, Renderer renderer) {
    if (renderer == Renderer_Cpu)
        return r.cpu;
    DeviceRender* device = deviceRenderer(r);
    return device != nullptr ? deviceRenderRenderer(device) : nullptr;
}

// Sets `renderer` as the one that presents the pages that the host loads next. A page makes its canvas bitmaps on the
// device of the renderer that draws it, for the same reason. A renderer on a GPU draws the pages' content that the cpu
// renderer rasterizes.
void setRendererOf(PageHost& host, Renderers& r, Renderer renderer) {
    if (renderer == Renderer_Cpu) {
        host.setRenderer(r.cpu);
        return;
    }
    host.setRenderer(rendererOf(r, renderer), r.cpu, r.cpuTextures);
}

// Marks the end of a run in the renderers' texture caches, so that the images of the run's pages may be evicted once
// the pages are gone (prTextureCacheTrim).
void trimTextures(Renderers& r) {
    if (r.cpuTextures != nullptr)
        prTextureCacheTrim(r.cpuTextures);
    if (r.device != nullptr)
        prTextureCacheTrim(deviceRenderTextures(r.device));
}

// Renders `list` into `pixels`, `extent` of RGBA, with the renderer on the platform's GPU device, or if `fresh` with
// the one that plans each frame anew. Returns false if there is no renderer for the device.
bool renderOnDevice(Renderers& r, const PrDrawPlay* play, PrUVec2 extent, bool fresh, uint8_t* pixels) {
    DeviceRender* device = deviceRenderer(r);
    // A page draws its canvas opaque, so the device's premultiplied pixels are the same straight.
    if (device == nullptr)
        return false;
    return fresh ? deviceRenderFresh(device, play, extent, pixels) : deviceRenderPixels(device, play, extent, pixels);
}

// A page's rendering in the viewport, on white, as straight RGBA.
struct Render {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba;
};

// Creates a cpu renderer, as main creates the run's, or returns null if there is none.
PrDrawRenderer* PR_NULLABLE cpuRendererCreate(const Renderers& r) {
    PrDrawExecutor* executor = nullptr;
    PrDrawCpuOptions threads{.pool = r.workers};
    PrDrawRenderer* renderer = nullptr;
    if (r.memory != nullptr && prDrawCpuCreate(r.memory, &threads, &executor) == PrStatus_Ok)
        prDrawRendererCreate(executor, &r.cpuOptions, &renderer);
    return renderer;
}

// Renders `play`, in target pixels, into `out`, which covers `extent` CSS pixels at `pixelRatio`, rounded up, with the
// renderer, which reuses what its plans kept from earlier frames, or if `fresh` with a new renderer of the same kind,
// made for this render alone: a fresh plan of the play. Returns false, saying why on stderr with the page's name
// `file`, if the renderer cannot render.
bool renderPlay(const PrDrawPlay* play, PrVec2 extent, float pixelRatio, Renderer renderer, Renderers& renderers,
        bool fresh, const char* file, Render* out) {
    out->width = uint32_t(prF64Ceil(double(extent.x) * double(pixelRatio)));
    out->height = uint32_t(prF64Ceil(double(extent.y) * double(pixelRatio)));
    out->rgba.assign(size_t(out->width) * out->height * 4, 0);
    PrPixels into{out->rgba.data(), size_t(out->width) * 4, {out->width, out->height}};
    if (renderer == Renderer_Gpu) {
        bool ok = renderOnDevice(renderers, play, into.extent, fresh, out->rgba.data());
        if (!ok)
            fprintf(stderr, "%s: the gpu renderer could not render\n", file);
        return ok;
    }
    if (!fresh)
        return prDrawRendererRenderPixels(renderers.cpu, play, into, PrPixelFormat_Rgba8) == PrStatus_Ok;
    PrDrawRenderer* cpu = cpuRendererCreate(renderers);
    bool ok = cpu != nullptr && prDrawRendererRenderPixels(cpu, play, into, PrPixelFormat_Rgba8) == PrStatus_Ok;
    prDrawRendererDestroy(cpu);
    return ok;
}

// Returns true if the page has finished, as a capture requires. Says on stderr if it has not.
bool captureReady(Page* page) {
    if (PageHost::finished(page))
        return true;
    fprintf(stderr, "%s: reftest-wait was not removed\n", PageHost::pageName(page).c_str());
    return false;
}

// Paints the page in its current state, over its canvas, in target pixels, as WPT's reftests capture it, and writes its
// play, which `renderers`' player made, to `out`. Returns false, saying why on stderr, if the page has not finished or
// has no rendering.
bool paintPage(PageHost& host, Page* page, PrVec2 viewport, float pixelRatio, Renderers& renderers, PrDrawPlay* out) {
    if (!captureReady(page))
        return false;
    // The page paints in CSS pixels, which the transform maps to target pixels.
    PrAppDisplay display = prAppDisplayDefault();
    display.pixelRatio = pixelRatio;
    if (host.paint(page, page_host::Media_Screen, viewport, display, host.userPreferences(),
            prAffine2Scale(PrVec2{pixelRatio, pixelRatio}), renderers.player, out))
        return true;
    fprintf(stderr, "%s: no rendering to capture\n", PageHost::pageName(page).c_str());
    return false;
}

// Renders the page as paintPage paints it. Returns false, saying why on stderr, if the page cannot be painted or
// rendered.
bool renderPage(PageHost& host, Page* page, PrVec2 viewport, float pixelRatio, Renderer renderer,
        Renderers& renderers, Render* out) {
    PrDrawPlay play{};
    return paintPage(host, page, viewport, pixelRatio, renderers, &play) &&
        renderPlay(&play, viewport, pixelRatio, renderer, renderers, false, PageHost::pageName(page).c_str(), out);
}

// Writes what the page paints to `path` as text (prDrawPictureDump). Returns false, saying why on stderr, if it cannot.
bool writeDrawDump(PageHost& host, Page* page, PrVec2 viewport, float pixelRatio, Renderers& renderers,
        const std::string& path) {
    PrDrawPlay play{};
    if (!paintPage(host, page, viewport, pixelRatio, renderers, &play))
        return false;
    const PrDrawPicture* picture = prDrawPlayPicture(&play);
    PrRawString text = prDrawPictureDump(picture);
    prDrawPictureRelease(picture);
    bool ok = prFileWrite(systemFiles(), path, prStringBytes(prRawStringView(&text)));
    if (!ok)
        fprintf(stderr, "%s: cannot write the drawing %s\n", PageHost::pageName(page).c_str(), path.c_str());
    prRawStringReset(&text);
    return ok;
}

// Writes the plan that the device's renderer last drew for the page to `path` as text (prDrawPlanDump). Returns false,
// saying why on stderr, if the page did not render on the device or the file cannot be written.
bool writePlanDump(Page* page, Renderer renderer, Renderers& renderers, const std::string& path) {
    const PrDrawPlan* plan = renderer == Renderer_Gpu ? deviceRenderPlan(renderers.device) : nullptr;
    if (plan == nullptr) {
        fprintf(stderr, "%s: --plan-dump needs the page rendered on the device (--renderer gpu)\n",
            PageHost::pageName(page).c_str());
        return false;
    }
    PrRawString text = prDrawPlanDump(plan);
    bool ok = prFileWrite(systemFiles(), path, prStringBytes(prRawStringView(&text)));
    if (!ok)
        fprintf(stderr, "%s: cannot write the plan %s\n", PageHost::pageName(page).c_str(), path.c_str());
    prRawStringReset(&text);
    return ok;
}

// A range of the pages of a printed document, numbered from 1, both ends included. An end of 0 is open: the range
// starts at the first page or runs to the last.
struct PageRange {
    uint32_t first;
    uint32_t last;
};

// Parses `text` as the content of WPT's reftest-pages meta: ranges separated by commas, each a page or two pages,
// either of which may be absent, around a hyphen. Returns false, saying why on stderr, if it does not parse.
bool parsePageRanges(const std::string& text, std::vector<PageRange>* out) {
    // Reads a page's number at `at`, or 0 for none, and moves past it and the spaces around it.
    auto number = [&text](size_t& at, uint32_t* page) {
        while (at < text.size() && text[at] == ' ')
            ++at;
        uint64_t value = 0;
        size_t start = at;
        while (at < text.size() && text[at] >= '0' && text[at] <= '9' && value <= UINT32_MAX)
            value = value * 10 + uint64_t(text[at++] - '0');
        while (at < text.size() && text[at] == ' ')
            ++at;
        *page = uint32_t(value);
        return at == start || (value != 0 && value <= UINT32_MAX);
    };
    size_t at = 0;
    for (;;) {
        PageRange range{};
        bool ok = number(at, &range.first);
        if (ok && at < text.size() && text[at] == '-') {
            ++at;
            ok = number(at, &range.last);
        } else {
            ok = ok && range.first != 0;
            range.last = range.first;
        }
        if (!ok || (at < text.size() && text[at] != ',')) {
            fprintf(stderr, "--pages takes page ranges, as -2,4,6-: %s\n", text.c_str());
            return false;
        }
        out->push_back(range);
        if (at == text.size())
            return true;
        ++at;
    }
}

// Returns true if the page numbered `number` of `count` is in one of `ranges`, or if there are no ranges.
bool pageSelected(const std::vector<PageRange>& ranges, uint32_t number, uint32_t count) {
    if (ranges.empty())
        return true;
    for (const PageRange& range : ranges) {
        uint32_t first = range.first != 0 ? range.first : 1;
        uint32_t last = range.last != 0 ? range.last : count;
        if (first <= number && number <= last)
            return true;
    }
    return false;
}

// Prints the page in its current state from the page box `initial`, and renders each of its pages that `ranges` select,
// as WPT's print reftests capture them, appending one render for each. Returns false, saying why on stderr, if the page
// has not finished or has no rendering.
bool renderPrinted(PageHost& host, Page* page, const PrLayoutPageBox& initial, const std::vector<PageRange>& ranges,
        float pixelRatio, Renderer renderer, Renderers& renderers, std::vector<Render>* out) {
    if (!captureReady(page))
        return false;
    const std::string name = PageHost::pageName(page);
    std::vector<PageHost::PrintedPage> pages;
    // The pages lay out for the pixel ratio that they render at, as a screenshot does.
    PrAppDisplay display = prAppDisplayDefault();
    display.pixelRatio = pixelRatio;
    bool ok = host.print(page, initial, display, host.userPreferences(), pages);
    if (!ok)
        fprintf(stderr, "%s: no rendering to capture\n", name.c_str());
    for (size_t i = 0; ok && i < pages.size(); ++i) {
        if (!pageSelected(ranges, uint32_t(i + 1), uint32_t(pages.size())))
            continue;
        // The page is in CSS pixels, which a transform maps to target pixels.
        PrDrawRecorder* recorder = prDrawRecorderCreate();
        prDrawRecorderBegin(recorder);
        PrDrawTransform scale{.affine = prDAffine2FromAffine2(prAffine2Scale(PrVec2{pixelRatio, pixelRatio}))};
        prDrawPushTransform(recorder, scale);
        prDrawEmbed(recorder, pages[i].picture, PrDVec2{0, 0});
        prDrawPop(recorder);
        const PrDrawPicture* scaled = prDrawRecorderFinish(recorder);
        prDrawRecorderDestroy(recorder);
        out->emplace_back();
        PrDrawPlay play{.picture = scaled};
        ok = renderPlay(&play, pages[i].extent, pixelRatio, renderer, renderers, false, name.c_str(), &out->back());
        prDrawPictureRelease(scaled);
    }
    for (const PageHost::PrintedPage& printed : pages)
        prDrawPictureRelease(printed.picture);
    return ok;
}

// Writes the render as a PNG to `path`. Returns false, saying why on stderr, if it cannot.
bool writePng(const Render& render, Page* page, const std::string& path) {
    bool ok = harnessWritePng(path.c_str(), PrPixelView{
        render.rgba.data(), size_t(render.width) * 4,
        {render.width, render.height},
    });
    if (!ok)
        fprintf(stderr, "%s: cannot write the screenshot %s\n", PageHost::pageName(page).c_str(), path.c_str());
    return ok;
}

// The frames that a run renders as it scrolls a page, as a browser's compositor scrolls it between paints
// (--scroll-frames): how many, how far each scrolls, in CSS pixels, and where, as a user's wheel at that point of the
// viewport scrolls, or the viewport if `at` is false.
struct Scrolling {
    uint32_t frames;
    PrVec2 by;
    bool at;
    PrVec2 point;
};

// What is asked of a page loaded with --html once the run ends: a screenshot, the references that it is compared with,
// the stem of the renders to write (--write), and the documents to write.
struct Request {
    Page* page;
    std::string screenshot;         // empty for none
    std::string drawDump;           // empty for none
    std::string planDump;           // empty for none
    std::vector<Page*> references;
    std::string write;              // empty for none
    std::string pdf;                // empty for none
    std::string svg;                // empty for none
    Media media;
    bool archival;                  // true if the documents are written for archiving (--archival)
    bool timings;                   // true if the run reports how long each phase of the document's writing took
    bool wait;                      // true if the page must be ready, as a captured page is, by the run's end (--wait)
    bool drawStats;                 // true if the run reports what the renderer prepared for the page (--draw-stats)
    bool renderAgain;               // true if the run renders the page a second time and compares (--render-again)
    bool repaint;                   // true if that second time records every box again (--repaint)
    Scrolling scrolling;            // the frames rendered as the page scrolls (--scroll-frames)

    // Whether the page and its references are rendered printed (--print), and the pages of each that are rendered then,
    // or no ranges for all of them.
    bool print;
    std::vector<PageRange> pages;
    std::vector<std::vector<PageRange>> referencePages;     // by reference
};

// Writes the page as a document in `media` by the writer `backend`, to `path` (PageHost::writeDocument). A printed
// document starts from the page box `pageBox`. Reports how long each phase took if asked. Returns false, saying why on
// stderr, if it cannot.
bool writeDocument(PageHost& host, Page* page, PrVec2 viewport, const PrLayoutPageBox& pageBox, Media media,
        PrDrawWriterBackend backend, bool archival, const std::string& path, bool timings) {
    PageHost::DocumentTimings phases{};
    if (!host.writeDocument(page, media, pageBox, viewport, backend, archival, path, &phases))
        return false;
    if (timings && prPerfEnabled()) {
        fprintf(stderr, "%s: %u pages, %zu bytes. layout %.0f ms, paint %.0f ms, semantics %.0f ms, write %.0f ms, "
            "file %.0f ms\n", prBackendName(prDrawWriterSelectInterface(), backend).data, phases.pages,
            phases.bytes, phases.layout, phases.paint, phases.semantics, phases.write, phases.file);
    } else if (timings) {
        fprintf(stderr, "%s: %u pages, %zu bytes. layout %.0f ms, file %.0f ms\n",
            prBackendName(prDrawWriterSelectInterface(), backend).data, phases.pages, phases.bytes, phases.layout,
            phases.file);
    }
    return true;
}

// Returns the path of the render of the page numbered `number` of a printed document, from 1: `<stem><suffix>` for the
// first page, and `<stem>-page<number><suffix>` for a later one.
std::string pageFile(const std::string& stem, size_t number, const std::string& suffix) {
    return number == 1 ? stem + suffix : stem + "-page" + std::to_string(number) + suffix;
}

// Returns the part of `render` from its top left that is `width` by `height` pixels, which must lie inside it.
Render cropped(const Render& render, uint32_t width, uint32_t height) {
    PR_ASSERT(width <= render.width && height <= render.height);
    Render out{width, height, std::vector<uint8_t>(size_t(width) * height * 4)};
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* row = render.rgba.data() + size_t(y) * render.width * 4;
        std::copy(row, row + size_t(width) * 4, out.rgba.data() + size_t(y) * width * 4);
    }
    return out;
}

// Renders the request's page printed, writes its screenshot, and compares each of its pages with the pages of each
// reference in order. Returns false, saying why on stderr, if a page cannot be rendered or a file written.
bool answerPrinted(PageHost& host, const Request& request, const PrLayoutPageBox& pageBox, float pixelRatio,
        Renderer renderer, Renderers& renderers) {
    std::vector<Render> rendered;
    if (!renderPrinted(host, request.page, pageBox, request.pages, pixelRatio, renderer, renderers, &rendered))
        return false;
    std::string screenshot = request.screenshot;
    if (std::filesystem::path(screenshot).extension() == ".png")
        screenshot.resize(screenshot.size() - 4);
    for (size_t i = 0; i < rendered.size(); ++i) {
        if (!request.screenshot.empty() && !writePng(rendered[i], request.page, pageFile(screenshot, i + 1, ".png")))
            return false;
        if (!request.write.empty() && !writePng(rendered[i], request.page, pageFile(request.write, i + 1, ".png")))
            return false;
    }
    for (size_t r = 0; r < request.references.size(); ++r) {
        Page* reference = request.references[r];
        std::vector<Render> expected;
        if (!renderPrinted(host, reference, pageBox, request.referencePages[r], pixelRatio, renderer, renderers,
                &expected))
            return false;
        std::string number = r == 0 ? "" : std::to_string(r + 1);
        std::string figures;
        for (size_t i = 0; i < expected.size(); ++i) {
            const Render& want = expected[i];
            if (!request.write.empty() && !writePng(want, reference, pageFile(request.write, i + 1, "-ref" + number + ".png")))
                return false;
            if (expected.size() != rendered.size())
                continue;
            // wptrunner measures two images of different extents over the extent that they share.
            uint32_t width = rendered[i].width < want.width ? rendered[i].width : want.width;
            uint32_t height = rendered[i].height < want.height ? rendered[i].height : want.height;
            Render got = cropped(rendered[i], width, height);
            Render wanted = cropped(want, width, height);
            size_t stride = size_t(width) * 4;
            if (!request.write.empty()) {
                Render diff{width, height, std::vector<uint8_t>(got.rgba.size())};
                compareImages(wanted.rgba.data(), got.rgba.data(), width, height, stride, ImageComparison{},
                    diff.rgba.data());
                if (!writePng(diff, request.page, pageFile(request.write, i + 1, "-diff" + number + ".png")))
                    return false;
            }
            PixelDifference d = countDifferences(wanted.rgba.data(), got.rgba.data(), width, height, stride);
            figures += (i == 0 ? "" : ",") + std::string("{\"maxDifference\":") + std::to_string(d.maxDifference) +
                ",\"differingPixels\":" + std::to_string(d.differingPixels) + "}";
        }
        printf("REFTEST {\"pageCounts\":[%zu,%zu],\"pages\":[%s]}\n", rendered.size(), expected.size(),
            figures.c_str());
    }
    return true;
}

// Writes on stderr what the renderer prepared for the page `name`, whose target has `pixels` pixels, the seconds that
// the device spent on the frame, and the seconds that the CPU spent preparing it.
void printDrawStats(const std::string& name, const PrDrawStats& stats, uint64_t pixels, double gpuSeconds,
        double prepareSeconds) {
    double viewport = pixels != 0 ? double(pixels) : 1;
    const PrDrawPlanCounts& counts = stats.plan;
    fprintf(stderr, "%s: draw stats: %.3f ms on the GPU, %.3f ms preparing, %u passes (%u planned, %u splits), %u "
        "surfaces (%.2fx the target), %u draws (%u planned, %u culled, %u occluded), %u primitives, %u fragments (%u "
        "taken), %u atlas entries", name.c_str(), gpuSeconds * 1000, prepareSeconds * 1000,
        stats.devicePasses, counts.passes, counts.splits, counts.surfaces, double(counts.surfacePixels) / viewport,
        stats.deviceDraws, counts.draws, counts.culled, counts.occluded, stats.primitives, stats.fragmentsPlanned,
        stats.fragmentsTaken, stats.atlasRasterized);
    uint64_t shaded = 0;
    for (uint32_t i = 0; i < stats.pipelineCount; ++i)
        shaded += stats.pipelines[i].pixels;
    for (uint32_t i = 0; i < stats.pipelineCount; ++i) {
        const PrDrawPipelineStats& p = stats.pipelines[i];
        fprintf(stderr, ", %.*s %u in %u draws (%.1f%% of the pixels)", int(p.name.size), p.name.data, p.primitives,
            p.draws, shaded != 0 ? 100.0 * double(p.pixels) / double(shaded) : 0.0);
    }
    fprintf(stderr, "; %.2fx the target shaded; surfaces by cause:", double(shaded) / viewport);
    bool any = false;
    for (uint32_t c = 0; c < PrDrawSurfaceCause_Count; ++c) {
        const PrDrawSurfaceStats& surfaces = stats.plan.surfaceCauses[c];
        if (surfaces.count == 0)
            continue;
        PrStringView cause = prDrawSurfaceCauseName(PrDrawSurfaceCause(c));
        fprintf(stderr, "%s %.*s %u (%.2fx)", any ? "," : "", int(cause.size), cause.data, surfaces.count,
            double(surfaces.pixels) / viewport);
        any = true;
    }
    fprintf(stderr, "%s; kept surfaces: %u read, %u drawn, %llu texels held; %llu surface bytes held\n",
        any ? "" : " none", stats.plan.keptSurfaces, stats.plan.keptSurfacesDrawn,
        static_cast<unsigned long long>(stats.keptTexels), static_cast<unsigned long long>(stats.surfaceBytes));
}

// Returns how many pixels of two renders of the same extent differ by more than `tolerance` in a channel.
size_t differingPixels(const Render& a, const Render& b, uint8_t tolerance = 0) {
    size_t differing = 0;
    for (size_t i = 0; i < a.rgba.size(); i += 4) {
        bool differs = false;
        for (size_t k = i; k < i + 4; ++k)
            differs = differs || (a.rgba[k] > b.rgba[k] ? a.rgba[k] - b.rgba[k] : b.rgba[k] - a.rgba[k]) > tolerance;
        differing += differs ? 1 : 0;
    }
    return differing;
}

// How far a scrolled frame's channels may lie from its fresh plan's: the planner places what a scroll moves by whole
// pixels where a fresh plan computes it anew, at other coordinates, whose rounding moves anti-aliased edges by a level.
constexpr uint8_t kScrolledTolerance = 1;

// Returns the path of `screenshot` with `suffix` added to its stem.
std::string besideScreenshot(const std::string& screenshot, const std::string& suffix) {
    std::filesystem::path path(screenshot);
    path.replace_filename(path.stem().string() + suffix + path.extension().string());
    return path.string();
}

// Scrolls the request's page by its scrolling's step for each of its frames, as a browser's compositor does between
// paints, and renders each frame from the scene that the last paint committed, with the renderer that rendered the page
// before, which reuses what its plans kept, and with a new renderer, which plans it fresh. Returns false, saying why on
// stderr, if a frame cannot be rendered, or if it differs from its fresh plan, whose frames it then writes beside the
// screenshot, as <stem>-scroll<frame>.png and <stem>-scroll<frame>-fresh.png.
bool renderScrolled(PageHost& host, const Request& request, PrVec2 viewport, float pixelRatio, Renderer renderer,
        Renderers& renderers) {
    const Scrolling& scrolling = request.scrolling;
    const std::string name = PageHost::pageName(request.page);
    PrAffine2 transform = prAffine2Scale(PrVec2{pixelRatio, pixelRatio});
    for (uint32_t frame = 1; frame <= scrolling.frames; ++frame) {
        host.scroll(request.page, scrolling.by, scrolling.at ? &scrolling.point : nullptr, frame > 1);
        PrDrawPlay play{};
        host.play(request.page, transform, renderers.player, &play);
        Render kept;
        Render fresh;
        if (!renderPlay(&play, viewport, pixelRatio, renderer, renderers, false, name.c_str(), &kept) ||
                !renderPlay(&play, viewport, pixelRatio, renderer, renderers, true, name.c_str(), &fresh))
            return false;
        if (request.drawStats && renderer == Renderer_Gpu)
            printDrawStats(name + " (scrolled " + std::to_string(frame) + ")", deviceRenderStats(renderers.device),
                uint64_t(kept.width) * kept.height, deviceRenderGpuSeconds(renderers.device),
                deviceRenderPrepareSeconds(renderers.device));
        size_t differing = differingPixels(kept, fresh, kScrolledTolerance);
        if (differing == 0)
            continue;
        fprintf(stderr, "%s: scrolled frame %u differs from a fresh plan in %zu pixels\n", name.c_str(), frame,
            differing);
        if (!request.screenshot.empty()) {
            std::string stem = "-scroll" + std::to_string(frame);
            writePng(kept, request.page, besideScreenshot(request.screenshot, stem));
            writePng(fresh, request.page, besideScreenshot(request.screenshot, stem + "-fresh"));
        }
        return false;
    }
    return true;
}

// Writes the request's documents, renders its page and writes its screenshot, and compares it with each of its
// references. Returns false, saying why on stderr, if a page cannot be rendered or a file written.
bool answer(PageHost& host, const Request& request, PrVec2 viewport, const PrLayoutPageBox& pageBox, float pixelRatio,
        Renderer renderer, Renderers& renderers) {
    if (!request.pdf.empty() &&
            !writeDocument(host, request.page, viewport, pageBox, request.media, PrDrawWriterBackend_Pdf,
                request.archival, request.pdf, request.timings))
        return false;
    if (!request.svg.empty() &&
            !writeDocument(host, request.page, viewport, pageBox, request.media, PrDrawWriterBackend_Svg,
                request.archival, request.svg, request.timings))
        return false;
    if (!request.drawDump.empty() &&
            !writeDrawDump(host, request.page, viewport, pixelRatio, renderers, request.drawDump))
        return false;
    if (request.screenshot.empty() && request.references.empty() && request.write.empty() && request.planDump.empty())
        return true;
    if (request.print)
        return answerPrinted(host, request, pageBox, pixelRatio, renderer, renderers);
    Render render;
    if (!renderPage(host, request.page, viewport, pixelRatio, renderer, renderers, &render))
        return false;
    if (!request.planDump.empty() && !writePlanDump(request.page, renderer, renderers, request.planDump))
        return false;
    if (request.drawStats && renderer == Renderer_Gpu)
        printDrawStats(PageHost::pageName(request.page), deviceRenderStats(renderers.device),
            uint64_t(render.width) * render.height, deviceRenderGpuSeconds(renderers.device),
            deviceRenderPrepareSeconds(renderers.device));
    // The frames after the first are each checked, and the run fails once they are all rendered if one differs.
    bool matched = true;
    if (request.renderAgain) {
        if (request.repaint)
            host.repaint(request.page);
        Render again;
        if (!renderPage(host, request.page, viewport, pixelRatio, renderer, renderers, &again))
            return false;
        if (request.drawStats && renderer == Renderer_Gpu)
            printDrawStats(PageHost::pageName(request.page) + " (again)", deviceRenderStats(renderers.device),
                uint64_t(again.width) * again.height, deviceRenderGpuSeconds(renderers.device),
                deviceRenderPrepareSeconds(renderers.device));
        size_t differing = differingPixels(render, again);
        if (differing != 0) {
            fprintf(stderr, "%s: the second rendering differs from the first in %zu pixels\n",
                PageHost::pageName(request.page).c_str(), differing);
            if (!request.screenshot.empty())
                writePng(again, request.page, besideScreenshot(request.screenshot, "-again"));
            matched = false;
        }
    }
    if (request.scrolling.frames != 0 && !renderScrolled(host, request, viewport, pixelRatio, renderer, renderers))
        matched = false;
    if (!request.screenshot.empty() && !writePng(render, request.page, request.screenshot))
        return false;
    if (!matched)
        return false;
    if (!request.write.empty() && !writePng(render, request.page, request.write + ".png"))
        return false;
    size_t stride = size_t(render.width) * 4;
    for (size_t r = 0; r < request.references.size(); ++r) {
        Page* reference = request.references[r];
        Render expected;
        if (!renderPage(host, reference, viewport, pixelRatio, renderer, renderers, &expected))
            return false;
        if (!request.write.empty()) {
            std::string number = r == 0 ? "" : std::to_string(r + 1);
            Render diff{render.width, render.height, std::vector<uint8_t>(render.rgba.size())};
            compareImages(expected.rgba.data(), render.rgba.data(), render.width, render.height, stride,
                ImageComparison{}, diff.rgba.data());
            if (!writePng(expected, reference, request.write + "-ref" + number + ".png") ||
                    !writePng(diff, request.page, request.write + "-diff" + number + ".png"))
                return false;
        }
        PixelDifference d = countDifferences(expected.rgba.data(), render.rgba.data(), render.width, render.height, stride);
        printf("REFTEST {\"maxDifference\":%u,\"differingPixels\":%llu}\n", d.maxDifference,
            static_cast<unsigned long long>(d.differingPixels));
    }
    return true;
}

// What the arguments of one run ask for: the settings that apply to the whole process, and the pages, with what is
// asked of each once the run ends.
struct Run {
    bool ok = true;
    bool verify = false;
    bool serve = false;
    bool network = false;           // the host fetches over sockets
    double timeout = -1;            // in milliseconds of the system's time, or negative for none
    PrVec2 viewport = kDefaultViewport;
    float pixelRatio = 1;                                           // target pixels per CSS pixel of screenshots and
                                                                    // comparisons
    Renderer renderer = Renderer_Cpu;                               // what renders screenshots and comparisons
    PrLayoutPageBox pageBox = prLayoutPageBoxDefault();             // what a printed document starts from
    std::string screenshot;
    std::string drawDump;
    std::string planDump;
    std::vector<std::string> references;
    std::string write;
    std::string pdf;
    std::string svg;
    Media media = page_host::Media_Print;
    bool print = false;             // true if the next page is rendered printed (--print)
    bool archival = false;          // true if the next page's documents are written for archiving (--archival)
    std::string contentLanguage;    // the Content-Language that the next page is served with (--content-language)
    bool wait = false;              // true if the next page waits until it is ready, as a captured page does (--wait)

    // The pages that --pages selects of the next document named, and of each reference named since the last page, or no
    // ranges for all of them.
    std::vector<PageRange> pages;
    std::vector<std::vector<PageRange>> referencePages;     // by reference

    bool timings = false;           // true if the run reports how long each phase took (--timings)
    bool drawStats = false;         // true if the run reports what the renderer prepared for each page (--draw-stats)
    bool renderAgain = false;       // true if the run renders each page a second time and compares (--render-again)
    bool repaint = false;           // true if that second time records every box again (--repaint)
    Scrolling scrolling{};          // the frames rendered as each page scrolls (--scroll-frames)
    bool scrollBy = false;          // true if --scroll-by gave each frame's step, not the default
    PrClockTime started{};          // when the run began, on the system's clock
    std::vector<Request> requests;
};

// Has the host fetch over sockets, once. Returns false, saying why on stderr, if it cannot.
bool network(PageHost& host, Run& run) {
    if (run.network)
        return true;
    run.network = host.useNetwork();
    return run.network;
}

// The format that a run plays audio in.
constexpr uint32_t kAudioSampleRate = 48000;
constexpr uint32_t kAudioChannels = 2;

// Writes what a stopped memory output rendered to `path`, as a WAVE file of 32-bit floats. Returns false if the file is
// not written.
bool writeAudio(const PrAudioOutput* output, const std::string& path) {
    uint64_t frames = prAudioMemoryFrameCount(output);
    PrAudioFormat format = prAudioOutputFormat(output);
    uint32_t dataSize = uint32_t(frames * format.channels * sizeof(float));
    std::string file;
    auto text = [&file](const char* value) { file.append(value, 4); };
    auto word = [&file](uint32_t value, int bytes) {
        for (int i = 0; i < bytes; ++i)
            file.push_back(char((value >> (8 * i)) & 0xff));
    };
    text("RIFF");
    word(36 + dataSize, 4);
    text("WAVE");
    text("fmt ");
    word(16, 4);
    word(3, 2); // WAVE_FORMAT_IEEE_FLOAT
    word(format.channels, 2);
    word(format.sampleRate, 4);
    word(format.sampleRate * format.channels * uint32_t(sizeof(float)), 4);
    word(format.channels * uint32_t(sizeof(float)), 2);
    word(32, 2);
    text("data");
    word(dataSize, 4);
    if (dataSize != 0)
        file.append(reinterpret_cast<const char*>(prAudioMemorySamples(output)), dataSize);
    return prFileWrite(systemFiles(), path, prStringBytes(file));
}

// Applies the arguments of a run to the host, loading its pages and running its scripts in order. Each page realizes
// its images in the texture cache of the run's renderer, so --renderer comes before the run's pages.
void parse(PageHost& host, const std::vector<std::string>& args, Run& run, Renderers& renderers) {
    for (size_t i = 0; run.ok && i < args.size(); ++i) {
        const std::string& option = args[i];
        bool takesTwo = option == "--resolve";
        bool takesOne = option == "--prelude" || option == "--font" || option == "--screenshot" ||
            option == "--draw-dump" || option == "--plan-dump" || option == "--write" || option == "--reference" ||
            option == "--html" || option == "--viewport" || option == "--pixel-ratio" || option == "--renderer" ||
            option == "--timeout" || option == "--restyle-threads" || option == "--shaper" || option == "--media" ||
            option == "--audio" || option == "--audio-write" || option == "--hinting" || option == "--ca" ||
            option == "--capture-wait" || option == "--cache" || option == "--pdf" || option == "--svg" ||
            option == "--server-control" || option == "--pages" || option == "--page-size" || option == "--page-margin" ||
            option == "--content-language" || option == "--scroll-frames" || option == "--scroll-by" ||
            option == "--scroll-at";
        if ((takesOne && i + 1 >= args.size()) || (takesTwo && i + 2 >= args.size())) {
            fprintf(stderr, "%s needs %s\n", option.c_str(), takesTwo ? "two arguments" : "an argument");
            run.ok = false;
        } else if (option == "--network") {
            run.ok = network(host, run);
        } else if (takesTwo) {
            run.ok = network(host, run);
            host.addHostRule(args[i + 1], args[i + 2]);
            i += 2;
        } else if (option == "--virtual-time") {
            host.useVirtualTime();
        } else if (option == "--gc-stress") {
            host.collectAlways();
        } else if (option == "--no-scripts") {
            host.disableScripts();
        } else if (option == "--dark") {
            PrAppUserPreferences dark = prAppUserPreferencesDefault();
            dark.colorScheme = PrAppColorScheme_Dark;
            host.setUserPreferences(dark);
        } else if (option == "--verify") {
            host.verifyRendering();
            run.verify = true;
        } else if (option == "--serve") {
            run.serve = true;
        } else if (option == "--snapshot") {
            run.media = page_host::Media_Screen;
        } else if (option == "--timings") {
            run.timings = true;
        } else if (option == "--draw-stats") {
            run.drawStats = true;
        } else if (option == "--render-again") {
            run.renderAgain = true;
        } else if (option == "--repaint") {
            run.repaint = true;
        } else if (option == "--print") {
            run.print = true;
        } else if (option == "--archival") {
            run.archival = true;
        } else if (option == "--wait") {
            run.wait = true;
        } else if (!takesOne) {
            run.ok = host.runFile(option.c_str());
        } else {
            const std::string& value = args[++i];
            if (option == "--prelude") {
                host.addPrelude(value);
            } else if (option == "--font") {
                run.ok = host.addFont(value);
            } else if (option == "--cache") {
                run.ok = host.useDiskCache(value);
                run.network = run.ok;
            } else if (option == "--ca") {
                run.ok = network(host, run) && host.addTrustAnchor(value);
            } else if (option == "--capture-wait") {
                run.ok = host.setCaptureWait(value);
            } else if (option == "--screenshot") {
                run.screenshot = value;
            } else if (option == "--draw-dump") {
                run.drawDump = value;
            } else if (option == "--plan-dump") {
                run.planDump = value;
            } else if (option == "--write") {
                run.write = value;
            } else if (option == "--content-language") {
                run.contentLanguage = value;
            } else if (option == "--pdf") {
                run.pdf = value;
            } else if (option == "--svg") {
                run.svg = value;
            } else if (option == "--reference") {
                run.references.push_back(value);
                run.referencePages.push_back(std::move(run.pages));
                run.pages.clear();
            } else if (option == "--pages") {
                run.pages.clear();
                run.ok = parsePageRanges(value, &run.pages);
            } else if (option == "--page-size") {
                float width = 0;
                float height = 0;
                run.ok = sscanf(value.c_str(), "%fx%f", &width, &height) == 2 && width > 0 && height > 0;
                if (!run.ok)
                    fprintf(stderr, "--page-size takes WxH in CSS pixels, as 480x288\n");
                run.pageBox.extent = PrLayoutVec{prLayoutUnitFromPx(width), prLayoutUnitFromPx(height)};
            } else if (option == "--page-margin") {
                char* end = nullptr;
                float margin = strtof(value.c_str(), &end);
                run.ok = end != value.c_str() && *end == '\0' && margin >= 0;
                if (!run.ok)
                    fprintf(stderr, "--page-margin takes CSS pixels, as 48\n");
                for (PrLayoutUnit& side : run.pageBox.margin)
                    side = prLayoutUnitFromPx(margin);
            } else if (option == "--shaper" || option == "--hinting" || option == "--media" || option == "--audio" ||
                    option == "--audio-write") {
                // main reads these options, before the host is created.
            } else if (option == "--restyle-threads") {
                char* end = nullptr;
                unsigned long threads = strtoul(value.c_str(), &end, 10);
                run.ok = end != value.c_str() && *end == '\0';
                if (!run.ok)
                    fprintf(stderr, "--restyle-threads takes a count of threads\n");
                else
                    host.setRestyleThreads(uint32_t(threads));
            } else if (option == "--server-control") {
                char* end = nullptr;
                unsigned long port = strtoul(value.c_str(), &end, 10);
                run.ok = end != value.c_str() && *end == '\0' && port != 0 && port <= 65535;
                if (!run.ok)
                    fprintf(stderr, "--server-control takes a port\n");
                else if (!(run.ok = host.setServerControl(uint16_t(port))))
                    fprintf(stderr, "--server-control: no control answers at port %lu\n", port);
            } else if (option == "--timeout") {
                char* end = nullptr;
                run.timeout = strtod(value.c_str(), &end);
                run.ok = end != value.c_str() && *end == '\0' && run.timeout >= 0;
                if (run.ok)
                    host.setTimeout(run.timeout);
                else
                    fprintf(stderr, "--timeout takes milliseconds\n");
            } else if (option == "--scroll-frames") {
                char* end = nullptr;
                unsigned long frames = strtoul(value.c_str(), &end, 10);
                run.ok = end != value.c_str() && *end == '\0' && frames <= 10000;
                if (!run.ok)
                    fprintf(stderr, "--scroll-frames takes a count of frames, as 8\n");
                run.scrolling.frames = uint32_t(frames);
            } else if (option == "--scroll-by" || option == "--scroll-at") {
                PrVec2 v{};
                run.ok = sscanf(value.c_str(), "%f,%f", &v.x, &v.y) == 2 && prF64IsFinite(double(v.x)) &&
                    prF64IsFinite(double(v.y));
                if (!run.ok)
                    fprintf(stderr, "%s takes X,Y in CSS pixels, as 0,450\n", option.c_str());
                if (option == "--scroll-by") {
                    run.scrolling.by = v;
                    run.scrollBy = true;
                } else {
                    run.scrolling.at = true;
                    run.scrolling.point = v;
                }
            } else if (option == "--viewport") {
                unsigned width = 0;
                unsigned height = 0;
                run.ok = sscanf(value.c_str(), "%ux%u", &width, &height) == 2 && width != 0 && height != 0;
                if (!run.ok)
                    fprintf(stderr, "--viewport takes WxH, as 600x800\n");
                run.viewport = PrVec2{float(width), float(height)};
                host.setViewport(run.viewport);
            } else if (option == "--renderer") {
                Renderer renderer = value == "gpu" ? Renderer_Gpu : Renderer_Cpu;
                run.ok = value == "cpu" || value == "gpu";
                if (!run.ok) {
                    fprintf(stderr, "--renderer names no renderer of lib/draw: %s, where cpu and gpu are\n",
                        value.c_str());
                } else if (renderer != run.renderer && !run.requests.empty()) {
                    // The pages loaded so far hold textures on the device of the renderer that was chosen before.
                    fprintf(stderr, "--renderer must come before the pages of the run\n");
                    run.ok = false;
                }
                run.renderer = renderer;
            } else if (option == "--pixel-ratio") {
                char* end = nullptr;
                run.pixelRatio = strtof(value.c_str(), &end);
                run.ok = end != value.c_str() && *end == '\0' && run.pixelRatio > 0 && run.pixelRatio <= 8;
                if (!run.ok)
                    fprintf(stderr, "--pixel-ratio takes target pixels per CSS pixel, as 1.5\n");
            } else {
                // A capture loads at the URL that it was captured from.
                std::string page = value;
                if (std::filesystem::path(page).extension() == ".json")
                    run.ok = host.addCapture(value, &page);
                // The page and its references draw with the run's renderer, so their images realize on its device, and
                // their canvases are bitmaps there.
                PrDrawRenderer* renderer = rendererOf(renderers, run.renderer);
                host.setTextures(texturesOf(renderers, run.renderer));
                setRendererOf(host, renderers, run.renderer);
                if ((!run.pdf.empty() || !run.svg.empty()) && renderer != nullptr &&
                        !prDrawRendererRendersInMemory(renderer)) {
                    fprintf(stderr, "--pdf and --svg write a page that a renderer in memory draws, as cpu does\n");
                    run.ok = false;
                }
                // A page that is captured, or compared with references, waits until it is ready, as a reftest does.
                page_host::Capture capture = page_host::Capture_None;
                if (!run.screenshot.empty() || !run.drawDump.empty() || !run.planDump.empty() || !run.references.empty() ||
                        !run.write.empty() || !run.pdf.empty() || !run.svg.empty() || run.print || run.wait)
                    capture = page_host::Capture_Wait;
                // Each frame scrolls by half the viewport's height unless --scroll-by says otherwise.
                Scrolling scrolling = run.scrolling;
                if (!run.scrollBy)
                    scrolling.by = PrVec2{0, run.viewport.y / 2};
                Request request{
                    .page = run.ok ? host.load(page, capture, run.contentLanguage) : nullptr,
                    .screenshot = run.screenshot,
                    .drawDump = run.drawDump,
                    .planDump = run.planDump,
                    .write = run.write,
                    .pdf = run.pdf,
                    .svg = run.svg,
                    .media = run.media,
                    .archival = run.archival,
                    .timings = run.timings,
                    .wait = run.wait,
                    .drawStats = run.drawStats,
                    .renderAgain = run.renderAgain,
                    .repaint = run.repaint,
                    .scrolling = scrolling,
                    .print = run.print,
                    .pages = run.pages,
                    .referencePages = run.referencePages,
                };
                run.ok = request.page != nullptr && PageHost::pageOk(request.page);
                for (size_t r = 0; run.ok && r < run.references.size(); ++r) {
                    Page* reference = host.load(run.references[r], page_host::Capture_Wait);
                    run.ok = reference != nullptr && PageHost::pageOk(reference);
                    request.references.push_back(reference);
                }
                if (run.ok)
                    run.requests.push_back(std::move(request));
                run.screenshot.clear();
                run.drawDump.clear();
                run.planDump.clear();
                run.references.clear();
                run.write.clear();
                run.pdf.clear();
                run.svg.clear();
                run.wait = false;
                run.media = page_host::Media_Print;
                run.print = false;
                run.archival = false;
                run.contentLanguage.clear();
                run.pages.clear();
                run.referencePages.clear();
            }
        }
    }
}

// The status that a run exits with if it passes its timeout.
constexpr int kTimedOut = 124;

// Settles the run's pages and answers what is asked of them. Returns the status that the run exits with: 0, or 1 if a
// page fails or cannot be answered, or kTimedOut.
int finish(PageHost& host, Run& run, Renderers& renderers) {
    // A script file that the deadline interrupted ends the run as the deadline does.
    if (!run.ok && host.pastDeadline())
        return kTimedOut;
    if (run.ok) {
        // The deadline started with --timeout, so that it covers the pages' load too.
        page_host::RunEnd end = host.run();
        if (end == page_host::RunEnd_TimedOut) {
            fprintf(stderr, "the pages did not end the run in %g ms\n", run.timeout);
            // What the pages reached is still answered, because a page that never ends the run has no other record of
            // it.
            host.stopWaiting();
            for (const Request& request : run.requests)
                answer(host, request, run.viewport, run.pageBox, run.pixelRatio, run.renderer, renderers);
            return kTimedOut;
        }
        run.ok = end == page_host::RunEnd_Done;
        if (run.timings)
            fprintf(stderr, "load: %.0f ms\n", prClockElapsed(systemClock(), run.started));
        // A page's load fails once its failure arrives.
        for (const Request& request : run.requests) {
            run.ok = run.ok && PageHost::pageOk(request.page);
            for (const Page* reference : request.references)
                run.ok = run.ok && PageHost::pageOk(reference);
        }
        // A page that waits and never becomes ready ends as a page that passes its deadline does, since nothing that is
        // left could make it ready.
        for (const Request& request : run.requests) {
            if (run.ok && request.wait && !PageHost::stopped(request.page)) {
                fprintf(stderr, "%s: the page never became ready\n", PageHost::pageName(request.page).c_str());
                return kTimedOut;
            }
        }
    }
    if (run.verify)
        host.verify(run.viewport);
    for (const Request& request : run.requests) {
        if (run.ok)
            run.ok = answer(host, request, run.viewport, run.pageBox, run.pixelRatio, run.renderer, renderers);
    }
    return run.ok ? 0 : 1;
}

// Serves runs read from stdin until stdin ends, each in a host reset to the state that a new process would start in. A
// request is a case in the form that the harnesses read (tools/harness/harness.h), whose bytes are the run's arguments,
// one per line: the pages, and what is asked of them. The settings from the process's own arguments apply to every run.
// The answer to each run, on stdout, is a line `<status> <stdout bytes> <stderr bytes>`, followed by what the run wrote
// to each stream. The status is what the process would have exited with.
int serve(PageHost& host, const Run& settings, Renderers& renderers) {
    HarnessCapture* capture = harnessCaptureOpen();
    if (capture == nullptr)
        return 1;
    HarnessCase request = {};
    // A run's --capture-wait holds for that run alone.
    const std::string captureWait = host.captureWaitSource();
    while (harnessReadCase(&request)) {
        Run run;
        run.verify = settings.verify;
        run.viewport = settings.viewport;
        run.pageBox = settings.pageBox;
        run.pixelRatio = settings.pixelRatio;
        run.renderer = settings.renderer;
        run.timeout = settings.timeout;
        std::vector<std::string> args;
        PrStringView input = prTextBufferView(&request.input);
        for (size_t start = 0, i = 0; i <= input.size; ++i) {
            if (i == input.size || input.data[i] == '\n') {
                if (i > start)
                    args.emplace_back(input.data + start, i - start);
                start = i + 1;
            }
        }
        harnessCaptureBegin(capture);
        host.reset();
        host.setCaptureWaitSource(captureWait);
        host.setTimeout(run.timeout);
        host.setViewport(run.viewport);
        parse(host, args, run, renderers);
        int status = run.ok ? finish(host, run, renderers) : 1;
        host.settleNetwork();
        trimTextures(renderers);
        std::string written;
        std::string failed;
        harnessCaptureEnd(capture, &written, &failed);
        harnessCaptureAnswer(capture, status, written, failed);
    }
    harnessCaseReset(&request);
    harnessCaptureClose(capture);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    harnessStreamsBinary();
    if (argc < 2) {
        fprintf(stderr, "usage: pr_shell [--network] [--resolve <host> <address>]... [--ca <pem>]... [--cache <directory>] "
            "[--prelude <script>] [--font <file>] [--capture-wait <script>] [--virtual-time] [--server-control <port>] [--verify] [--gc-stress] [--no-scripts] [--dark] "
            "[--viewport WxH] [--pixel-ratio <target pixels per px>] [--renderer <name>] [--page-size WxH] "
            "[--page-margin <px>] [--timeout <ms>] [--restyle-threads <n>] [--shaper <name>] [--hinting none|light|full] "
            "[--media <name>] [--serve] [--timings] [--draw-stats] [--render-again] [--repaint] [--scroll-frames <count> [--scroll-by X,Y] [--scroll-at X,Y]] <script | [--print] [--wait] [--screenshot <png>] [--draw-dump <txt>] [--plan-dump <txt>] [[--pages <ranges>] "
            "--reference <page>]... [--write <stem>] [--archival] [--pdf <pdf>] [--svg <svg>] [--pages <ranges>] [--content-language <tags>] "
            "--html <url | page.html | capture.json>>...\n");
        return 2;
    }
    std::vector<std::string> args(argv + 1, argv + argc);
    PrTextShaperBackend chosen = PrTextShaperBackend_Default;
    PrFontHinting hinting = PrFontHinting_None;
    PrMediaCodecBackend media = PrMediaCodecBackend_Builtin;
    PrAudioOutputBackend audio = PrAudioOutputBackend_Count;
    std::string audioPath;
    bool virtualTime = std::find(args.begin(), args.end(), "--virtual-time") != args.end();
    for (size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == "--shaper") {
            chosen = PrTextShaperBackend(prBackendFromName(prTextShaperSelectInterface(), args[i + 1]));
            if (!prBackendIsBuilt(prTextShaperSelectInterface(), chosen)) {
                fprintf(stderr, "--shaper names no shaper that the build has: %s\n", args[i + 1].c_str());
                return 2;
            }
        } else if (args[i] == "--media") {
            media = PrMediaCodecBackend(prBackendFromName(prMediaCodecSelectInterface(), args[i + 1]));
            if (!prBackendIsBuilt(prMediaCodecSelectInterface(), media)) {
                fprintf(stderr, "--media names no media codec that the build has: %s\n", args[i + 1].c_str());
                return 2;
            }
        } else if (args[i] == "--audio") {
            audio = PrAudioOutputBackend(prBackendFromName(prAudioOutputSelectInterface(), args[i + 1]));
            if (!prBackendIsBuilt(prAudioOutputSelectInterface(), audio)) {
                fprintf(stderr, "--audio names no audio output that the build has: %s\n", args[i + 1].c_str());
                return 2;
            }
        } else if (args[i] == "--audio-write") {
            audioPath = args[i + 1];
        } else if (args[i] == "--hinting") {
            hinting = prFontHintingFromName(args[i + 1]);
            if (hinting == PrFontHinting_Count) {
                fprintf(stderr, "--hinting takes none, light or full\n");
                return 2;
            }
        }
    }
    std::unique_ptr<PrTextShaper, decltype(&prTextShaperDestroy)> shaper(prTextShaperCreate(chosen),
        prTextShaperDestroy);
    std::unique_ptr<PrMediaCodec, decltype(&prMediaCodecDestroy)> mediaCodec(prMediaCodecCreate(media),
        prMediaCodecDestroy);
    // The threads that share the pages' work, and the cpu renderer's bands and steps, with the threads that run them,
    // which outlive both.
    uint32_t cores = prThreadHardwareCount();
    std::unique_ptr<PrTaskPool, decltype(&prTaskPoolDestroy)> workers(
        cores > 1 ? prTaskPoolCreate(PrTaskPoolBackend_Default, cores - 1) : nullptr, prTaskPoolDestroy);
    // The pages' canvases are textures on the device that the cpu renderer draws on, which outlives the pages.
    PrGpuDevice* memory = nullptr;
    gpuDeviceCreate(PrGpuBackend_Memory, nullptr, &memory);
    std::unique_ptr<PrGpuDevice, decltype(&prGpuDeviceDestroy)> memoryOwner(memory, prGpuDeviceDestroy);
    // The images of the pages that the cpu renderer draws realize on the memory device too. Each image is realized in
    // the call that first asks for it, so that a capture draws it. The pages that a renderer on the platform's device
    // draws realize their images in that device's cache (texturesOf).
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(memory);
    PrTextureCache* textures = memory != nullptr ? prTextureCacheCreate(&texturesDesc) : nullptr;
    std::unique_ptr<PrTextureCache, decltype(&prTextureCacheDestroy)> texturesOwner(textures, prTextureCacheDestroy);
    // The codecs of the glyph decoders' bitmap glyphs, such as emoji, and SVG glyphs.
    std::unique_ptr<PrCompressCodecSet, decltype(&prCompressCodecSetDestroy)> compress(
        prCompressCodecSetCreateDefault(), prCompressCodecSetDestroy);
    std::unique_ptr<PrImageCodecSet, decltype(&prImageCodecSetDestroy)> images(
        prImageCodecSetCreateDefault(compress.get()), prImageCodecSetDestroy);
    Renderers renderers;
    renderers.images = images.get();
    renderers.compress = compress.get();
    PrDrawGlyphDecoder* decoders[] = {
        prDrawGlyphSvgCreate(compress.get(), textures),
        prDrawGlyphBitmapCreate(images.get(), textures),
    };
    renderers.cpuGlyphs = prDrawGlyphDecoderSetCreate(decoders, 2);
    // lib/draw draws glyphs at the phases that its atlas holds them at, so that runs that a page splits differently
    // from its reference draw alike, as reftests expect.
    renderers.cpuOptions.glyphDecoders = renderers.cpuGlyphs;
    renderers.memory = memory;
    renderers.workers = workers.get();
    renderers.cpu = cpuRendererCreate(renderers);
    renderers.cpuTextures = textures;
    PageHost host(shaper.get(), mediaCodec.get());
    host.setWorkers(workers.get());
    host.setRenderer(renderers.cpu);
    // A memory output in a run on the virtual clock renders in step with it, on the pages' clock, which the host keeps.
    // The output and the mixer go before the host, and its pages, which play on them, before they do (host.reset).
    PrAudioOutput* audioOutput = nullptr;
    PrAudioFormat audioFormat{kAudioSampleRate, kAudioChannels};
    bool pacedAudio = virtualTime && audio == PrAudioOutputBackend_Memory;
    if (pacedAudio)
        audioOutput = prAudioMemoryCreate(audioFormat, PrAudioMemoryPace_Host, host.clock());
    else if (audio != PrAudioOutputBackend_Count)
        audioOutput = prAudioOutputCreate(audio, audioFormat, systemClock());
    std::unique_ptr<PrAudioOutput, decltype(&prAudioOutputDestroy)> audioOutputOwner(audioOutput, prAudioOutputDestroy);
    PrAudioMixer* mixer = audioOutput != nullptr ? prAudioMixerCreate(audioOutput) : nullptr;
    std::unique_ptr<PrAudioMixer, decltype(&prAudioMixerDestroy)> mixerOwner(mixer, prAudioMixerDestroy);
    host.setMixer(mixer);
    if (pacedAudio)
        host.paceAudio(audioOutput);
    // The hinter lives as long as the process, because the fonts that name it are kept.
    host.setHinting(hinting, hinting != PrFontHinting_None ? prFontHinterCreate(PrFontHinterBackend_Default) : nullptr);
    Run run;
    run.started = prClockNow(systemClock());
    parse(host, args, run, renderers);
    int status = !run.ok ? 1 : run.serve ? serve(host, run, renderers) : finish(host, run, renderers);
    host.settleNetwork();
    if (!audioPath.empty() && audio == PrAudioOutputBackend_Memory && audioOutput != nullptr) {
        // The output stops here because the pages that play on it live until the host goes.
        prAudioOutputStop(audioOutput);
        if (!writeAudio(audioOutput, audioPath)) {
            fprintf(stderr, "cannot write %s\n", audioPath.c_str());
            status = status != 0 ? status : 1;
        }
    }
    host.reset();
    return status;
}
