// What the viewer shows: collections of documents, and the pipelines that a pane shows a document through.
//
// A collection is a set of documents. A document is a set of named inputs: files that represent it, each of a format,
// an HTML, XHTML or Markdown page, an SVG document, a Lottie animation, a PDF or an image, such as a reftest and its
// reference, a sample's page and another program's PDF of it, or an animation and the snapshots that players took of
// it. No input is privileged: each is a representation of the document, and every input goes through the same
// pipelines. A pane shows a pipeline: one of the document's inputs, an optional conversion of the input into a file of
// another format, and a renderer that draws the result. The formats decide what can follow: a converter takes an input
// of a format that it reads and writes a format of its own, and a renderer draws the formats that it shows
// (pipeline.h).
//
// Collections declare only what they hold: each document with its inputs, the viewport that they are written for, the
// two pipelines that the panes open with, and the media that pages open in. A collection names no other collection.
//
// Every source is the document of a viewport: it is laid out in the viewport that its collection declares, drawn from
// the viewport's top left, and scrolled through its own overflow. A source that has an extent of its own and no
// viewport, an image, an SVG shown as an image, or a Lottie animation, is fitted to the viewport and centered
// (fittedIn). A source shows as a page wherever the engine can host one; only a Lottie animation, which lib/lottie
// draws, and a PDF, which lib/pdf draws page by page, have loaders of their own. A document of pages, such as a PDF or
// a page printed for print media, shows its pages down the viewport, kPageGap apart, centered across it.

#pragma once

#include "pr/app.h"
#include "pr/app_display.h"
#include "pr/app_user_preferences.h"
#include "pr/draw_picture.h"
#include "pr/draw_renderer.h"
#include "pr/draw_writer_select.h"
#include "pr/font.h"
#include "pr/image.h"
#include "pr/semantic.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/vec.h"

#include "tools/viewer/source_html.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

struct PrGpuDevice;

PR_ASSUME_NONNULL_BEGIN

namespace viewer {

// The text renderers of a document: the shaper that sets its text, and how its fonts are hinted.
struct TextBackends {
    PrTextShaperBackend shaper = PrTextShaperBackend_Default;
    PrFontHinting hinting = PrFontHinting_None;

    bool operator==(const TextBackends&) const = default;
};

// The formats of a document, or of a stage of a pipeline. A format decides what converts it and what renders it.
enum {
    Format_Html,              // an HTML or XHTML page, or a page that the viewer made
    Format_Markdown,          // a Markdown page, which the engine loads as text/markdown
    Format_Svg,               // an SVG document
    Format_Lottie,            // a Lottie animation, drawn by lib/lottie
    Format_Pdf,               // a PDF, drawn by lib/pdf
    Format_Image,             // an image, such as a PNG, fitted to the viewport
    Format_Count,
};
typedef uint8_t Format;

// Returns the format's name, as the controls show it: "HTML", "Markdown", "SVG", "Lottie", "PDF" or "Image".
const char* formatName(Format format);

// Returns true if the format is a page that lays out for a media, screen or print: HTML and Markdown.
bool hasMedia(Format format);

// What draws: a file of a format.
struct Source {
    Format format = Format_Html;
    std::filesystem::path path{};

    // The suite's render settings that its text is set with (tools/suite/suite_render.h), or empty for the defaults:
    // for a page and an animation, the fonts that it names, and for a PDF, the fonts that substitute for those that it
    // names and does not embed, beside the viewer's (installViewerFonts).
    std::filesystem::path settings{};

    // HTML and Markdown: the capture that answers what the page loads from other origins
    // (tools/shell/capture_fetcher.h), or empty for none, so that the page loads its fonts, sheets and images from the
    // local copy that the capture holds.
    std::filesystem::path capture{};

    bool scripts = true;                        // HTML: false loads the page without running its scripts

    std::string query{};                        // HTML and SVG: the query of its URL, without its `?`, or empty

    bool fitted = false;                        // SVG: shown as an image is, fitted to the viewport (imagePage)

    // HTML: a page of pages (pagesPage), which Prax shows as its pages wherever it shows it, laid out for print media.
    // An image of each page of a document shows as the document's pages do.
    bool pages = false;

    std::string password{};                     // PDF: the password that opens it, as UTF-8, or empty for none

    bool printed = false;                       // PDF: drawn as it prints rather than as it displays

    bool operator==(const Source&) const = default;
};

// Why a source did not load: the status of what failed, and a sentence that says why for the pane that shows it.
struct LoadFailure {
    PrStatus status = PrStatus_Ok;
    std::string reason;
};

// The space between the pages of a document of pages wherever the viewer shows them, in CSS pixels: a printed page's
// paged view, a PDF's pages, and a page of images of pages (pagesPage).
constexpr float kPageGap = 12;

// What the window shows where nothing else is: around the controls and the panes, and in each pane wherever its
// document draws nothing, as between a printed document's pages, which a page of pages shows between its pages too.
constexpr PrColor kBackdrop{0.12f, 0.12f, 0.13f, 1};

// CSS pixels per PDF point, the size that a PDF's pages show at.
constexpr float kCssPxPerPoint = 96.0f / 72;

// A loaded source: what its format read, ready to draw. It is drawn from one thread at a time, which its calls ensure.
struct Loaded;

// Returns the directory that the viewer writes its conversions and the pages that it makes into, which outlives the
// process.
std::filesystem::path viewerCache();

// Installs the fonts that every source that the engine sets text in starts from into `fonts`: the substitutes for PDF's
// standard 14 fonts (PrFontBundle_Standard14), then the Complete bundle for what they lack, whose fallback families
// serve every script in modern use, the CJK fonts that a PDF's CIDFonts are substituted with among them. The documents'
// library declares both bundles' files as its resources, so every program that links it carries them.
void installViewerFonts(PrFontSet* fonts);

// Returns the source for a file, by its extension: a Lottie animation for JSON, a PDF for PDF, an image for PNG, an SVG
// document for SVG, a Markdown page for .md and .markdown, and otherwise an HTML page. A page, an animation or a PDF
// sets its text with `settings`.
Source fileSource(const std::filesystem::path& path, const std::filesystem::path& settings = {});

// Returns a page, made in the viewer's cache, that shows the image at `path` as its document, fitted to the viewport
// and centered, as an SVG document without a size of its own fills it.
std::filesystem::path imagePage(const std::filesystem::path& path);

// Returns a page of pages, made in the viewer's cache, that prints each image of `pages` as a page of the image's
// extent in CSS pixels, in order, so that print media shows them as the engine's paged view shows its own pages, and as
// a PDF shows its pages: images of a PDF's pages at its pages' extents line up with the PDF. An empty path is a blank
// page of its extent, which keeps the pages after it in line where there is no image of a page. On the screen, as the
// browser shows it, the images go down the viewport the same way.
Source pagesPage(const std::vector<std::pair<std::filesystem::path, PrVec2>>& pages);

// Returns a page, made in the viewer's cache, that shows each image of `snapshots` at the time in seconds that it
// holds, nearest first, looping over `length` seconds on the page's clock. Each image is fitted to the viewport and
// centered, as imagePage shows an image.
std::filesystem::path snapshotPage(const std::vector<std::pair<double, std::filesystem::path>>& snapshots, double length);

// Returns where a document that has an extent of its own and no viewport, an image or an animation, shows in a viewport
// of `viewport`: fitted to it and centered, as an image page shows its image (imagePage) and the Lottie players place
// an animation. Both extents are in CSS pixels.
PrRect fittedIn(PrVec2 extent, PrVec2 viewport);

// Returns true if the system's browser shows documents of the format: HTML, SVG, PDF and images. It shows Markdown as
// plain text, and only a player plays Lottie.
bool browserShows(Format format);

// Returns the URL that the system's browser loads to show the source as the engine does, or empty for a format that it
// does not show (browserShows). An image, and an SVG shown fitted, show on their page (imagePage).
std::string browserUrl(const Source& source);

// Returns the source that shows the document of pages that a writer wrote to `path` in `format`: a PDF, or for SVG,
// which writes a file for each page (tools/shell/document_files.h), a page of its pages (pagesPage). A document of one
// SVG file that is not `paged` is the SVG document itself, at its own size from the viewport's top left.
Source writtenSource(const std::filesystem::path& path, PrDrawWriterBackend format, bool paged);

// Writes the outputs of a writer's document to `out`: the whole document as one file, or, for a format without pages,
// one file for each page (tools/shell/document_files.h). The files of an earlier document at `out` go first. Returns
// false, saying why on stderr, if a file cannot be written.
bool writeDocumentFiles(const std::vector<std::string>& outputs, const std::filesystem::path& out);

// What a document is converted with, besides its converter: the text renderers that set its text, the media that a page
// lays out for, the time that an animation draws at, the viewport that a document without pages of its own draws in, in
// CSS pixels, and whether the document is written for archiving (PrDrawWriterOptions::archival), which its converter
// gives. Only what the input's format reads is part of a conversion (conversionSettings).
struct ConversionSettings {
    TextBackends text{};
    Media media = Media_Print;
    double time = 0;
    PrVec2 viewport{0, 0};
    bool archival = false;

    bool operator==(const ConversionSettings&) const = default;
};

// Returns `settings` with what the format does not read cleared, so that settings that convert alike compare equal: the
// media for a format without one, the time for a format that does not animate, and the viewport for a document of pages
// (convertsPaged).
ConversionSettings conversionSettings(Format format, ConversionSettings settings);

// Returns true if Prax converts a document of `format` in `media` into its pages: a PDF, or a page printed for print
// media, as a user prints it. Any other document converts into one page of its viewport, as the engine draws it there.
bool convertsPaged(Format format, Media media);

// What Prax's conversions draw with: the renderer that rasterizes what a writer's format cannot express, which they use
// while holding `lock`, and the cache on its device that their inputs' images realize in. Without a renderer, what the
// format cannot express is left out.
struct Rasterizer {
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrTextureCache* PR_NULLABLE textures = nullptr;
    std::mutex* PR_NULLABLE lock = nullptr;
};

// Prax's conversion of `input` into a document written by the writer `format` to `out`, within `timeout` milliseconds
// of waiting for it to load. A page in print media prints as a user prints it, afresh through lib/html's print job
// (printHtml), which waits for its document and the images that its pages draw, and writes its pages tagged with its
// document's structure. Any other input loads with the settings, draws until it has loaded with the images that it
// draws, and writes its pages (convertsPaged), each drawn into a picture. Returns PrStatus_Ok, or the status of what
// failed, saying why on stderr, or PrStatus_Cancelled once `stop` is set. A conversion may take seconds.
PrStatus convert(const Source& input, PrDrawWriterBackend format, const ConversionSettings& settings,
    const Rasterizer& rasterizer, const std::filesystem::path& out, const std::atomic<bool>* PR_NULLABLE stop = nullptr,
    double timeout = 30000);

// Returns true once `loaded` has loaded what it shows and its last draw showed it, as a page's document has once its
// load ends. A source other than a page has loaded once it is loaded.
bool loaded(Loaded& loaded);

// Loads the source with its own shaper, of the kind that `text` names, which sets its text, and with its fonts hinted
// as `text` says. A page of a format with a media (hasMedia) renders for `media`, and any other source ignores it. A
// page runs on the system's clock from the start of its load, as a browser shows it (loadHtml). The source is presented
// by `renderer`, or by a renderer in memory if `renderer` is null, and a page draws its own content with `pages`. Its
// images realize in `textures`, a cache on that renderer's device. All must outlive the source. A source that does not
// load draws nothing, and says why (loadFailure).
std::shared_ptr<Loaded> load(const Source& source, TextBackends text, Media media, PrDrawRenderer* PR_NULLABLE renderer,
    PageRenderers pages, PrTextureCache* PR_NULLABLE textures);

// Returns why the source did not load, or a status of Ok if it loaded.
const LoadFailure& loadFailure(const Loaded& loaded);

// Brings the source to `time` in seconds, and returns its frame at that time, as its format numbers frames. Returns a
// negative value for a source whose format has no frames. A still source ignores the time, and a page runs its event
// loop on the system's clock.
double update(Loaded& loaded, double time);

// Records the source into `recorder` as its viewport of `width` by `height` CSS pixels shows it, at the time it was
// brought to, for `display` and the user's `preferences`. The recorder's transform applies the display's pixel ratio. A
// source that snaps to target pixels, as a page's layout does, lays out for the pixel ratio. A page resolves its colors
// for the display, and follows the preferences.
void draw(Loaded& loaded, PrDrawRecorder* recorder, float width, float height, const PrAppDisplay& display,
    const PrAppUserPreferences& preferences);

// Sends the source a host's input. A position is in the source's viewport, in CSS pixels. A page takes the pointer, the
// wheel and the keys as a browser's page does, and a PDF takes the wheel. The source draws the input's effect from its
// next draw on.
void input(Loaded& loaded, const PrAppEvent& event);

// Returns how far the source's viewport is scrolled, in CSS pixels, or scrolls it there, as far as it scrolls.
PrVec2 scroll(Loaded& loaded);
void scrollTo(Loaded& loaded, PrVec2 offset);

// Returns the width of what the source's viewport scrolls through, in CSS pixels, as its last draw laid it out: the
// wider of the viewport and the document's content. An animation fits its viewport, so it is as wide as the viewport.
float contentWidth(Loaded& loaded);

// Returns what a page reports to `window`, in its own px, at `time` of the window's clock, and gives it the window,
// whose clipboard it uses. Any other source reports nothing.
PrAppOutput output(Loaded& loaded, PrAppWindow* window, PrClockTime time);

// A semantic tree (pr/semantic.h) that frees itself.
struct SemanticTreeFree {
    void operator()(PrSemanticTree* tree) const { prSemanticTreeDestroy(tree); }
};
using OwnedSemanticTree = std::unique_ptr<PrSemanticTree, SemanticTreeFree>;

// The semantic tree of what a source shows now, in CSS pixels of the viewport that it last drew in, with keys that are
// its document's nodes. A source whose document has a paged tree of its own, as a PDF does, shares that tree, which the
// source keeps and reads the shown pages of, and places each of its pages where the viewport shows it, so that a long
// document's tree is never copied to be shown; any other source's tree is made for it, in the viewport's pixels.
struct SourceSemantics {
    std::shared_ptr<const void> keep;                   // what keeps a shared tree
    OwnedSemanticTree owned;                            // a tree made for the source
    const PrSemanticTree* PR_NULLABLE tree = nullptr;   // the owned tree, or the shared one
    std::vector<PrSemanticPlacement> placements;        // of a shared tree, page 1 first: where each shows

    explicit operator bool() const { return tree != nullptr; }

    // Returns the deepest node that shows at `point` of the viewport, or kPrSemanticNodeNone (prSemanticTreeNodeAt).
    PrSemanticNode nodeAt(PrVec2 point) const;

    // Returns where `node` shows in the viewport: its own bounds, or else the extent of its content on the pages that
    // show, clipped to the viewport; or empty if it shows nowhere.
    PrRect bounds(PrSemanticNode node) const;

    // Appends a copy of the tree to the children of `parent` of `into`, as the scope of its keys, where `placement`
    // places the viewport (prSemanticTreeAppendTree).
    void appendTo(PrSemanticTree* into, PrSemanticNode parent, const PrSemanticPlacement& placement) const;
};

// Returns the semantic tree of what the source shows now: its root a document, holding a page's document's tree
// (prHtmlSemanticsAppend), with bounds clipped to the viewport. The formats that show as pages, SVG, Markdown and
// images, have their pages' trees, and a PDF shares its own, with its pages where the viewport shows them
// (pdfSemantics). Returns no tree for a source whose format has none that the engine makes, a Lottie animation.
SourceSemantics semantics(Loaded& loaded);

// Has the node of the source's tree that `key` names do `action`, with `value` for an action that sets one, as a user
// would (prHtmlSemanticsAct), at `time` of the window's clock. Returns false if the source has no tree, no node of it
// has the key, or the node cannot do the action.
bool act(Loaded& loaded, uint64_t key, PrSemanticActionFlags action, PrStringView value, PrClockTime time);

// An input of a document: a file that represents it. Its name says what the file is, unique among the document's
// inputs: its format or its file's kind for a file that is simply the document, as "HTML", "SVG" or "Markdown", and
// otherwise what made it, as "Reference" for a reftest's reference, "Prince PDF" for Prince's PDF of a page, "PDFium
// pages" for PDFium's images of a PDF's pages (pagesPage), or "rlottie snapshots" for rlottie's renders of an animation
// (snapshotPage).
struct Input {
    std::string name;
    Source source;
};

// Returns the input of a file that is simply the document, named for its format (formatName).
Input formatInput(Source source);

// A document, as a collection lists it.
struct Document {
    std::string name;
    std::string description;

    std::vector<Input> inputs;              // at least one, the first of which a pane opens on by default

    // The directories that the tree lists it under, outermost first, if they are not the ones that its name's slashes
    // separate.
    std::vector<std::string> folders{};
};

// A pane's pipeline, as a collection or a person chooses it, each stage by name: the input, by the name of one of the
// document's inputs or empty for its first, the converter ("None", "Prax → PDF") and the renderer ("Prax", "Browser",
// "lottie-web"). A name matches what a document offers by its file name (fileNameOf), so "prax-pdf" names "Prax → PDF".
// A pipeline that names what a document does not offer shows something else (resolve).
struct Pipeline {
    std::string input;
    std::string converter = "None";
    std::string renderer = "Prax";
};

// A named, ordered set of documents, listed on first access. Every document of the collection, and every stage of its
// pipelines, is laid out in a viewport of `width` by `height` CSS pixels, the viewport that the collection's documents
// are written for, in a pane and in a conversion alike.
struct Collection {
    Collection(std::string name, float width, float height, std::function<std::vector<Document>()> list) :
            name(std::move(name)), width(width), height(height), list(std::move(list)) {}

    std::string name;
    float width;
    float height;
    std::function<std::vector<Document>()> list;    // lists the documents

    // The media that the engine renders and converts the documents' pages for, until a pane chooses another.
    Media media = Media_Screen;

    // The pipelines that the panes open with, which a pane falls back to for a document that does not offer its own
    // choice: by default, Prax against the system's browser.
    Pipeline panes[2] = {Pipeline{}, Pipeline{.renderer = "Browser"}};

    // Returns the documents, which `list` lists on first access.
    const std::vector<Document>& documents() const;

private:
    mutable std::shared_ptr<const std::vector<Document>> listed_;
};

// Returns every collection, in the order that the viewer offers them: the collection of each suite that dev.sh has
// fetched.
const std::vector<Collection>& allCollections();

// Returns `text` escaped for use in a URL's query.
std::string queryEscaped(const std::string& text);

// Returns the file's URL, as a browser loads it.
std::string fileUrl(const std::filesystem::path& path);

// Returns the file's bytes, or empty if it cannot be read.
std::string readFile(const std::filesystem::path& path);

// Returns the extent in pixels of the image at `path`, read with `decoder`, or zero if it cannot be read.
PrUVec2 imageExtent(PrImageDecoder* decoder, const std::filesystem::path& path);

// Returns the text of the title element of the HTML file at `path`, or empty if it has none.
std::string htmlTitle(const std::filesystem::path& path);

// Returns the name as a file name: lowercase letters and digits, with a dash for each run of anything else between
// them, as "prince-pdf" is for "Prince → PDF".
std::string fileNameOf(const std::string& name);

// Returns true if `which` names the document at `index`, either by its number from one or by part of its name. Names
// are compared as fileNameOf gives them. A null `which` names every document.
bool documentNamed(const Collection& collection, uint32_t index, const char* which);

} // namespace viewer

PR_ASSUME_NONNULL_END
