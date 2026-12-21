// Pages as sources (documents.h): how they load and draw, for the switches in documents.cpp. Nothing outside those
// switches calls them. A loader returns null for a file it cannot read.
//
// The viewer shows a page as a browser does (apps/browser): the page, its view and the view's compositor, on the
// system's clock, with the page's event loop run on the viewer's thread between frames.

#pragma once

#include "pr/app.h"
#include "pr/app_display.h"
#include "pr/app_user_preferences.h"
#include "pr/draw_picture.h"
#include "pr/draw_renderer.h"
#include "pr/draw_writer_select.h"
#include "pr/font.h"
#include "pr/semantic.h"
#include "pr/text.h"
#include "pr/vec.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>

PR_ASSUME_NONNULL_BEGIN

namespace viewer {

// The media that a page renders for: the screen, or print, as the pages that a printed document holds.
enum {
    Media_Screen,
    Media_Print,
};
typedef uint8_t Media;

// Runs each page loaded afterward on `app`'s clock (prAppClock), whose times the app's frames and events carry, and has
// its event loop wake `app` when a task arrives from another thread, as the network's responses do, so that the app's
// next frame runs it (htmlRun).
void htmlUseApp(PrApp* app);

// Loads the WPT checkout's pages afterward from WPT's server on the loopback, at the HTTP port `http`.
void serveWptFrom(uint16_t http);

// Returns true if WPT's server serves the WPT checkout's pages (serveWptFrom).
bool wptServed();

// Loads the pages of the third_party directory outside WPT's checkout afterward from an HTTP server on the loopback at
// the port `http`, which serves the directory at its root. A page that names its resources from the root, as MathFonts'
// tests do, needs the server.
void serveThirdPartyFrom(uint16_t http);

// Returns true if the third-party server serves the pages of third_party outside WPT's checkout (serveThirdPartyFrom).
bool thirdPartyServed();

// Returns the URL that the system's browser loads the page at `path` from, with `query`: the third-party server's URL
// where one serves the page, and otherwise its file: URL.
std::string htmlBrowserUrl(const std::filesystem::path& path, const std::string& query);

// The renderers that a page draws its own content with, such as its canvases: `content`, on the device of the renderer
// that presents the page, and `rasterizer`, in memory, with its images realized in `rasterizerTextures`, for what the
// page reads back (PrHtmlHost::renderer, PrHtmlHost::rasterizer).
struct PageRenderers {
    PrDrawRenderer* PR_NULLABLE content = nullptr;
    PrDrawRenderer* PR_NULLABLE rasterizer = nullptr;
    PrTextureCache* PR_NULLABLE rasterizerTextures = nullptr;
};

// What a page loads with: the file, loaded with `query`; its text shaped by `shaper`, which outlives the page, in the
// viewer's fonts (installViewerFonts) and those of the suite's render settings `settings` if it names a file, hinted as
// `hinting` says by `hinter`. A `capture` that is not empty answers what the page loads from other origins
// (tools/shell/capture_fetcher.h), and without `scripts`, the page loads without running its scripts. A page of the WPT
// checkout loads from WPT's server where one serves it (serveWptFrom), another page of third_party from the third-party
// server where one serves it (serveThirdPartyFrom), and any other page at its file: URL. What the page loads from the
// web, it loads from the network. The page is presented by `renderer`, or by a renderer in memory if `renderer` is
// null, draws its own content with `pages`, and its images realize in `textures`, a cache on that renderer's device.
// All outlive the page.
struct HtmlLoad {
    std::filesystem::path path;
    std::string query;
    std::filesystem::path settings;
    std::filesystem::path capture;
    bool scripts = true;
    PrTextShaper* shaper;
    PrFontHinting hinting = PrFontHinting_None;
    PrFontHinter* PR_NULLABLE hinter = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PageRenderers pages;
    PrTextureCache* PR_NULLABLE textures = nullptr;
};

// Loads a page as `load` says, which renders for `media` in a `width` by `height` viewport, painted for the display and
// the user's preferences, at the display's pixel ratio: on the screen, or printed, as its pages stacked down the
// viewport. Either scrolls through its viewport's overflow. Returns null for a page that does not load, with why in
// `*failure` (documents.h).
struct LoadFailure;
struct HtmlSource;
std::shared_ptr<HtmlSource> loadHtml(const HtmlLoad& load, Media media, LoadFailure* failure);

// Prints a page as a user prints it, afresh (pr/html_print.h): loads it as `load` says, laid out for print media on US
// letter paper, and once it has loaded with every image that its pages draw, writes its pages by `writer`, which passes
// its outputs to `write`, tagged with its document's structure. The page's event loop runs on the calling thread until
// then, or until `stop` is set, or `timeout` milliseconds pass, after which the page is written as it stands. Its
// renderer renders in memory, and the writer rasterizes with it, holding `writing`, the renderer's lock, if it is not
// null. Returns PrStatus_Ok, or the status of what failed, saying why on stderr, or PrStatus_Cancelled once `stop` is
// set.
PrStatus printHtml(const HtmlLoad& load, PrDrawWriter* writer, PrDrawWriterWriteFn write, void* PR_NULLABLE context,
    const std::atomic<bool>* PR_NULLABLE stop, double timeout, std::mutex* PR_NULLABLE writing);

// Runs the page's event loop for a frame: the tasks that are due, within a frame's budget.
void htmlRun(HtmlSource& html);

// Records the page into `recorder` as its compositor's frame shows it now.
void drawHtml(HtmlSource& html, PrDrawRecorder* recorder, float width, float height, const PrAppDisplay& display,
    const PrAppUserPreferences& preferences);

// Sends the page a user's input through its view. A position is in the page's viewport, in CSS pixels.
void htmlInput(HtmlSource& html, const PrAppEvent& event);

// Returns what the page's view reports to the window, in CSS pixels of the page's viewport, at `time` of the window's
// clock, with the frames that its event loop and its compositor want.
PrAppOutput htmlOutput(HtmlSource& html, PrClockTime time);

// Returns how far the page's viewport is scrolled, in CSS pixels, or scrolls it there, clamped to its range
// (cssom-view-1/#dom-window-scroll).
PrVec2 htmlScroll(HtmlSource& html);
void htmlScrollTo(HtmlSource& html, PrVec2 offset);

// Returns the width of what the page's viewport scrolls through as its last layout laid it out, in CSS pixels.
float htmlContentWidth(HtmlSource& html);

// Appends the page's document's semantic tree to the root of `tree`, as it shows in its view now, with each node's
// bounds in CSS pixels of the viewport (prHtmlSemanticsAppend).
void htmlSemantics(HtmlSource& html, PrSemanticTree* tree);

// Has the node of the page's document that `key` names do `action`, as a user's input would (prHtmlSemanticsAct), at
// `time` of the page's clock.
bool htmlAct(HtmlSource& html, uint64_t key, PrSemanticActionFlags action, PrStringView value, PrClockTime time);

// Gives the page the window whose clipboard its text controls use.
void htmlSetWindow(HtmlSource& html, PrAppWindow* window);

// Returns true once the page's navigation has committed and its document has loaded, with what its load waited for, and
// a draw that showed it as it now is has been taken: the draw after it showed it too.
bool htmlLoaded(HtmlSource& html);

} // namespace viewer

PR_ASSUME_NONNULL_END
