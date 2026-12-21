// Sources by their formats, Prax's conversions, and the collections that the viewer offers.

#include "tools/viewer/documents.h"

#include "pr/compress_select.h"
#include "pr/count_of.h"
#include "pr/draw_writer_select.h"
#include "pr/file.h"
#include "pr/font_bundle.h"
#include "pr/font_hinter.h"
#include "pr/font_select.h"
#include "pr/font_set.h"
#include "pr/hash.h"
#include "pr/image_select.h"
#include "pr/layout_page.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/harness_resources.h"
#include "tools/shell/document_files.h"
#include "tools/viewer/source_html.h"
#include "tools/viewer/source_lottie.h"
#include "tools/viewer/source_pdf.h"
#include "tools/viewer/suite_lottie.h"
#include "tools/viewer/suite_markdown.h"
#include "tools/viewer/suite_mathml.h"
#include "tools/viewer/suite_pdfium.h"
#include "tools/viewer/suite_pdfjs.h"
#include "tools/viewer/suite_prax.h"
#include "tools/viewer/suite_prince.h"
#include "tools/viewer/suite_svg.h"
#include "tools/viewer/suite_wpt.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

namespace viewer {

using namespace harness;
using namespace pr;

namespace fs = std::filesystem;

namespace {

// Collects a writer's outputs, each into a string of its own.
void collectOutput(void* PR_NULLABLE context, uint32_t output, PrByteView data) {
    std::vector<std::string>& outputs = *static_cast<std::vector<std::string>*>(context);
    if (output >= outputs.size())
        outputs.resize(output + 1);
    outputs[output].append(reinterpret_cast<const char*>(data.data), data.size);
}

// Returns the extent of the SVG document at `path` in CSS pixels, which its root's width and height give, as the
// engine's SVG writer writes them.
PrVec2 svgExtent(const fs::path& path) {
    std::string svg = readFile(path);
    size_t root = svg.find("<svg");
    auto attribute = [&](const char* name) {
        std::string quoted = std::string(" ") + name + "=\"";
        size_t at = root == std::string::npos ? root : svg.find(quoted, root);
        return at == std::string::npos ? 0.0f : std::strtof(svg.c_str() + at + quoted.size(), nullptr);
    };
    return PrVec2{attribute("width"), attribute("height")};
}

// Returns the hinter that fits fonts by `hinting`, the default hinter, or null for none. It lives as long as the
// process, because fonts that name it may be kept.
PrFontHinter* PR_NULLABLE hinterOf(PrFontHinting hinting) {
    static PrFontHinter* hinter = prFontHinterCreate(PrFontHinterBackend_Default);
    return hinting == PrFontHinting_None ? nullptr : hinter;
}

// Writes `text` to the page named for `key` in the viewer's cache, unless it holds that text, and returns its path. The
// page's name is a hash of the key, since a key that names several files is longer than a file's name may be.
fs::path madePage(const std::string& key, const std::string& text) {
    char name[24];
    std::snprintf(name, sizeof(name), "%016llx.html", static_cast<unsigned long long>(prHashBytes(key.data(),
        key.size(), 0)));
    fs::path page = viewerCache() / "pages" / name;
    std::error_code error;
    if (fs::exists(page, error) && readFile(page) == text)
        return page;
    fs::create_directories(page.parent_path(), error);
    std::ofstream(page, std::ios::binary) << text;
    return page;
}

// The files that a writer writes, as collectOutput collects them.
using Outputs = std::vector<std::string>;

// Writes a document by a writer of `format`, which `write` writes with, to the files at `out` (writeDocumentFiles). The
// writer rasterizes what its format cannot express with the rasterizer's renderer, which `write` holds the lock of
// while it writes. Returns the status of what failed, saying why on stderr.
template <typename Write>
PrStatus writeDocument(PrDrawWriterBackend format, bool archival, const Rasterizer& rasterizer, const fs::path& out,
        Write write) {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    PrDrawWriterOptions options = prDrawWriterOptionsDefault();
    options.compress = compress;
    options.images = images;
    options.rasterizer = rasterizer.renderer;
    options.archival = archival;
    PrDrawWriter* writer = nullptr;
    Outputs outputs;
    PrStatus status = prDrawWriterCreateBackend(format, &options, &writer);
    if (status == PrStatus_Ok)
        status = write(writer, &outputs);
    prDrawWriterDestroy(writer);
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
    if (status == PrStatus_Ok && !writeDocumentFiles(outputs, out))
        status = PrStatus_Io;
    return status;
}

// Returns the lock of the rasterizer's renderer, held, or an empty lock for a rasterizer without one.
std::unique_lock<std::mutex> rasterizing(const Rasterizer& rasterizer) {
    return rasterizer.lock != nullptr ? std::unique_lock<std::mutex>(*rasterizer.lock) : std::unique_lock<std::mutex>();
}

// Returns `rect` of a page as `placement` shows it, clipped, or empty if it shows nowhere.
PrRect placed(const PrSemanticPlacement& placement, PrRect rect) {
    if (prRectIsEmpty(rect))
        return PrRect{};
    PrVec2 at = placement.offset;
    float scale = placement.scale;
    PrRect shown = prRectIntersect(PrRect{
        at.x + rect.left * scale, at.y + rect.top * scale, at.x + rect.right * scale,
        at.y + rect.bottom * scale,
    }, placement.clip);
    return prRectIsEmpty(shown) ? PrRect{} : shown;
}

} // namespace

struct Loaded {
    Source source;

    // The shaper that sets the source's text. It outlives what the source's type loaded, which refers to it.
    std::unique_ptr<PrTextShaper, decltype(&prTextShaperDestroy)> shaper{nullptr, prTextShaperDestroy};

    std::mutex mutex;           // held by each call but a PDF's scrolling, from any thread
    double time = 0;            // the time the source was brought to
    double frame = -1;          // the source's frame at that time
    PrVec2 viewport{0, 0};      // the extent of the viewport that the source last drew in, in CSS pixels

    // What the source's type loaded: the member for its type, which is null if the source did not load, and why.
    std::shared_ptr<HtmlSource> html;
    std::shared_ptr<LottieSource> lottie;
    std::shared_ptr<PdfSource> pdf;
    LoadFailure failure;
};

const char* formatName(Format format) {
    switch (format) {
        case Format_Html:
            return "HTML";
        case Format_Markdown:
            return "Markdown";
        case Format_Svg:
            return "SVG";
        case Format_Lottie:
            return "Lottie";
        case Format_Pdf:
            return "PDF";
        case Format_Image:
            return "Image";
    }
    return "";
}

bool hasMedia(Format format) {
    return format == Format_Html || format == Format_Markdown;
}

fs::path viewerCache() {
    return fs::path(PR_VIEWER_CACHE_DIR);
}

void installViewerFonts(PrFontSet* fonts) {
    const PrFontBundle bundles[] = {PrFontBundle_Standard14, PrFontBundle_Complete};
    prFontBundleInstall(fonts, programResources(), bundles, uint32_t(countOf(bundles)));
}

Source fileSource(const fs::path& path, const fs::path& settings) {
    std::string extension = path.extension().string();
    Format format = Format_Html;
    if (extension == ".json")
        format = Format_Lottie;
    else if (extension == ".pdf")
        format = Format_Pdf;
    else if (extension == ".png")
        format = Format_Image;
    else if (extension == ".svg")
        format = Format_Svg;
    else if (extension == ".md" || extension == ".markdown")
        format = Format_Markdown;
    return Source{.format = format, .path = path, .settings = settings};
}

fs::path imagePage(const fs::path& path) {
    // An image fills the viewport, fitted and centered, as an SVG document without a size of its own fills it.
    std::string style = "html, body { margin: 0; height: 100% } img { display: block; width: 100%; height: 100%;"
        " object-fit: contain }";
    std::string text = "<!DOCTYPE html>\n<style>" + style + "</style>\n<img src=\"" + fileUrl(path) + "\">\n";
    return madePage("image " + fs::absolute(path).string(), text);
}

Source pagesPage(const std::vector<std::pair<fs::path, PrVec2>>& pages) {
    // Each image is on a page named for it, whose size is the image's. On the screen, the images go down a column as
    // wide as the widest image or the viewport, each centered across it, the gap apart, as a paged view places pages.
    // The pages are on white paper, with the viewer's backdrop between and around them, as the engine's paged view
    // shows its pages.
    char screen[320];
    std::snprintf(screen, sizeof(screen), "@media screen { html { background: rgb(%g%% %g%% %g%%) } body { display: flex;"
        " flex-direction: column; align-items: center; gap: %gpx; width: max-content; min-width: 100%% }"
        " img { flex: none; background: white } }\n", double(kBackdrop.r * 100), double(kBackdrop.g * 100),
        double(kBackdrop.b * 100), double(kPageGap));
    std::string style = "html, body { margin: 0 } img { display: block }\n" + std::string(screen);
    std::string images;
    std::string key = "pages";
    for (size_t i = 0; i < pages.size(); ++i) {
        const auto& [path, extent] = pages[i];
        char rule[160];
        std::snprintf(rule, sizeof(rule), "@page p%zu { size: %gpx %gpx; margin: 0 } #p%zu { page: p%zu }\n", i,
            double(extent.x), double(extent.y), i, i);
        style += rule;
        char size[64];
        std::snprintf(size, sizeof(size), " style=\"width: %gpx; height: %gpx\"", double(extent.x), double(extent.y));
        if (path.empty()) {
            images += "<div id=\"p" + std::to_string(i) + "\"" + size + "></div>\n";
            key += " -" + std::string(size);
        } else {
            images += "<img id=\"p" + std::to_string(i) + "\" src=\"" + fileUrl(path) + "\"" + size + ">\n";
            key += " " + fs::absolute(path).string() + size;
        }
    }
    return Source{.path = madePage(key, "<!DOCTYPE html>\n<style>" + style + "</style>\n" + images), .pages = true};
}

fs::path snapshotPage(const std::vector<std::pair<double, fs::path>>& snapshots, double length) {
    // Each image shows from the midpoint after the snapshot before it to the midpoint before the snapshot after it, by
    // an animation of its visibility that loops over the length, so that the page's clock shows the nearest snapshot.
    std::string style = "html, body { margin: 0; height: 100% } img { position: absolute; left: 0; top: 0;"
        " width: 100%; height: 100%; object-fit: contain }\n";
    std::string images;
    double period = length > 0 ? length : 1;
    for (size_t i = 0; i < snapshots.size(); ++i) {
        double from = i == 0 ? 0 : (snapshots[i - 1].first + snapshots[i].first) / 2;
        double to = i + 1 == snapshots.size() ? period : (snapshots[i].first + snapshots[i + 1].first) / 2;
        char rule[320];
        std::snprintf(rule, sizeof(rule),
            "@keyframes s%zu { 0%% { visibility: hidden } %g%% { visibility: visible } %g%% { visibility: hidden } }\n"
                "#s%zu { visibility: hidden; animation: s%zu %gs step-end infinite }\n",
            i, from / period * 100, to / period * 100, i, i, period);
        style += rule;
        images += "<img id=\"s" + std::to_string(i) + "\" src=\"" + fileUrl(snapshots[i].second) + "\">\n";
    }
    std::string key = "snapshots";
    for (const auto& [time, path] : snapshots)
        key += " " + fs::absolute(path).string();
    return madePage(key, "<!DOCTYPE html>\n<style>" + style + "</style>\n" + images);
}

PrRect fittedIn(PrVec2 extent, PrVec2 viewport) {
    if (!(extent.x > 0 && extent.y > 0))
        return PrRect{0, 0, 0, 0};
    float scale = std::fmin(viewport.x / extent.x, viewport.y / extent.y);
    PrVec2 size{extent.x * scale, extent.y * scale};
    PrVec2 at{(viewport.x - size.x) / 2, (viewport.y - size.y) / 2};
    return PrRect{at.x, at.y, at.x + size.x, at.y + size.y};
}

bool browserShows(Format format) {
    return format == Format_Html || format == Format_Svg || format == Format_Pdf || format == Format_Image;
}

std::string browserUrl(const Source& source) {
    switch (source.format) {
        case Format_Html:
            return htmlBrowserUrl(source.path, source.query);
        case Format_Svg:
            return source.fitted ? fileUrl(imagePage(source.path)) : htmlBrowserUrl(source.path, source.query);
        case Format_Image:
            return fileUrl(imagePage(source.path));
        case Format_Pdf: {
            // The browser draws each page, as the image of a PDF of that page alone, with the platform's renderer of
            // PDF, which its own viewer of PDFs draws with too. That viewer lays the pages out by its own rules, fitted
            // to the width with margins and gaps of its own, and scrolls them inside itself where no script reaches, so
            // the page of pages lays them out instead, as the viewer lays out every document's pages.
            std::vector<std::pair<fs::path, PrVec2>> pages = pdfPageFiles(source.path, source.password);
            return pages.empty() ? fileUrl(source.path) : fileUrl(pagesPage(pages).path);
        }
        case Format_Markdown:
        case Format_Lottie:
            break;
    }
    return {};
}

Source writtenSource(const fs::path& path, PrDrawWriterBackend format, bool paged) {
    if (format == PrDrawWriterBackend_Pdf)
        return Source{.format = Format_Pdf, .path = path};
    std::vector<fs::path> files = page_host::documentFiles(path);
    if (!paged && files.size() == 1)
        return Source{.format = Format_Svg, .path = files[0]};
    std::vector<std::pair<fs::path, PrVec2>> pages;
    for (const fs::path& page : files)
        pages.emplace_back(page, svgExtent(page));
    return pagesPage(pages);
}

bool writeDocumentFiles(const std::vector<std::string>& outputs, const fs::path& out) {
    // The files of an earlier document go first, so that what remains is this document's.
    std::error_code error;
    fs::create_directories(out.parent_path(), error);
    for (const fs::path& file : page_host::documentFiles(out))
        fs::remove(file, error);
    for (size_t i = 0; i < outputs.size(); ++i) {
        fs::path file = outputs.size() > 1 ? page_host::documentPageFile(out, uint32_t(i + 1)) : out;
        PrByteView bytes{reinterpret_cast<const uint8_t*>(outputs[i].data()), outputs[i].size()};
        if (!prFileWrite(systemFiles(), file.string(), bytes)) {
            std::fprintf(stderr, "cannot write %s\n", file.string().c_str());
            return false;
        }
    }
    return true;
}

ConversionSettings conversionSettings(Format format, ConversionSettings settings) {
    if (!hasMedia(format))
        settings.media = Media_Screen;
    if (format != Format_Lottie)
        settings.time = 0;
    if (convertsPaged(format, settings.media))
        settings.viewport = PrVec2{0, 0};
    return settings;
}

bool convertsPaged(Format format, Media media) {
    return format == Format_Pdf || (hasMedia(format) && media == Media_Print);
}

PrStatus convert(const Source& input, PrDrawWriterBackend format, const ConversionSettings& settings,
        const Rasterizer& rasterizer, const fs::path& out, const std::atomic<bool>* PR_NULLABLE stop, double timeout) {
    ConversionSettings read = conversionSettings(input.format, settings);
    bool paged = convertsPaged(input.format, read.media);
    // A page for print media prints as a user prints it, afresh, through lib/html's print job, which waits for its
    // document and its images itself.
    if (hasMedia(input.format) && paged) {
        PrTextShaper* shaper = prTextShaperCreate(read.text.shaper);
        HtmlLoad load{
            .path = input.path,
            .query = input.query,
            .settings = input.settings,
            .capture = input.capture,
            .scripts = input.scripts,
            .shaper = shaper,
            .hinting = read.text.hinting,
            .hinter = hinterOf(read.text.hinting),
            .renderer = rasterizer.renderer,
            .pages = PageRenderers{rasterizer.renderer, rasterizer.renderer, rasterizer.textures},
            .textures = rasterizer.textures,
        };
        PrStatus status = writeDocument(format, read.archival, rasterizer, out, [&](PrDrawWriter* writer, Outputs* outputs) {
            return printHtml(load, writer, collectOutput, outputs, stop, timeout, rasterizer.lock);
        });
        prTextShaperDestroy(shaper);
        return status;
    }
    PageRenderers pages{rasterizer.renderer, rasterizer.renderer, rasterizer.textures};
    std::shared_ptr<Loaded> source =
        load(input, read.text, read.media, rasterizer.renderer, pages, rasterizer.textures);
    if (source->html == nullptr && source->lottie == nullptr && source->pdf == nullptr) {
        std::fprintf(stderr, "%s: does not load, so it does not convert\n", input.path.string().c_str());
        return PrStatus_InvalidData;
    }
    // Any other input draws in its viewport until it has loaded with every image it draws, as a pane shows it. A PDF
    // lays out its own pages when it is written, so any viewport will do for it, and US letter paper does.
    PrVec2 viewport = paged ? prLayoutVecToPx(prLayoutPageBoxDefault().extent) : read.viewport;
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = nullptr;
    PrClockTime deadline = prClockNow(systemClock()) + timeout;
    for (;;) {
        update(*source, read.time);
        prDrawPictureRelease(picture);
        prDrawRecorderBegin(recorder);
        draw(*source, recorder, viewport.x, viewport.y, prAppDisplayDefault(), prAppUserPreferencesDefault());
        picture = prDrawRecorderFinish(recorder);
        if ((loaded(*source) && prDrawPictureAwaitedCount(picture) == 0) || prClockNow(systemClock()) >= deadline)
            break;
        if (stop != nullptr && stop->load()) {
            prDrawPictureRelease(picture);
            prDrawRecorderDestroy(recorder);
            return PrStatus_Cancelled;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
    prDrawRecorderDestroy(recorder);
    PrStatus status = writeDocument(format, read.archival, rasterizer, out, [&](PrDrawWriter* writer, Outputs* outputs) {
        std::unique_lock<std::mutex> held = rasterizing(rasterizer);
        std::lock_guard<std::mutex> lock(source->mutex);
        PrDrawWriterDocumentDesc desc{.write = collectOutput, .context = outputs};
        if (source->pdf != nullptr) {
            std::vector<PrDrawWriterPage> pages(pdfPageCount(*source->pdf));
            for (uint32_t i = 0; i < uint32_t(pages.size()); ++i)
                pages[i].play.picture = pdfRecordPage(*source->pdf, i, &pages[i].extent);
            prDrawWriterWrite(writer, &desc, pages.data(), uint32_t(pages.size()));
            for (const PrDrawWriterPage& page : pages)
                prDrawPictureRelease(page.play.picture);
        } else {
            PrDrawWriterPage page{.play = PrDrawPlay{.picture = picture}, .extent = viewport};
            prDrawWriterWrite(writer, &desc, &page, 1);
        }
        return PrStatus_Ok;
    });
    prDrawPictureRelease(picture);
    return status;
}

bool loaded(Loaded& loaded) {
    // Only a page loads after it is read, and nothing else waits for the source's lock to say so.
    if (loaded.html == nullptr)
        return true;
    std::lock_guard<std::mutex> lock(loaded.mutex);
    return htmlLoaded(*loaded.html);
}

std::shared_ptr<Loaded> load(const Source& source, TextBackends text, Media media,
        PrDrawRenderer* PR_NULLABLE renderer, PageRenderers pages, PrTextureCache* PR_NULLABLE textures) {
    std::shared_ptr<Loaded> loaded = std::make_shared<Loaded>();
    loaded->source = source;
    loaded->shaper.reset(prTextShaperCreate(text.shaper));
    PrTextShaper* textShaper = loaded->shaper.get();
    auto page = [&](const fs::path& path, Media pageMedia) {
        HtmlLoad html{
            .path = path,
            .query = source.query,
            .settings = source.settings,
            .capture = source.capture,
            .scripts = source.scripts,
            .shaper = textShaper,
            .hinting = text.hinting,
            .hinter = hinterOf(text.hinting),
            .renderer = renderer,
            .pages = pages,
            .textures = textures,
        };
        loaded->html = loadHtml(html, pageMedia, &loaded->failure);
    };
    switch (source.format) {
        case Format_Html:
        case Format_Markdown:
            page(source.path, source.pages ? Media_Print : media);
            break;
        case Format_Svg:
            page(source.fitted ? imagePage(source.path) : source.path, Media_Screen);
            break;
        case Format_Image:
            page(imagePage(source.path), Media_Screen);
            break;
        case Format_Lottie:
            loaded->lottie = loadLottie(source.path, source.settings, textShaper, text.hinting, hinterOf(text.hinting),
                textures, &loaded->failure);
            break;
        case Format_Pdf: {
            PrPdfIntent intent = source.printed ? PrPdfIntent_Print : PrPdfIntent_Display;
            loaded->pdf = loadPdf(source.path, source.password, intent, source.settings, text.hinting,
                hinterOf(text.hinting), textures, &loaded->failure);
            break;
        }
    }
    if (loaded->failure.status != PrStatus_Ok)
        std::fprintf(stderr, "%s: %s\n", source.path.string().c_str(), loaded->failure.reason.c_str());
    return loaded;
}

const LoadFailure& loadFailure(const Loaded& loaded) {
    return loaded.failure;
}

double update(Loaded& loaded, double time) {
    std::lock_guard<std::mutex> lock(loaded.mutex);
    loaded.time = time;
    loaded.frame = -1;
    if (loaded.lottie != nullptr)
        loaded.frame = lottieFrameAt(*loaded.lottie, time);
    else if (loaded.html != nullptr)
        htmlRun(*loaded.html);
    return loaded.frame;
}

void draw(Loaded& loaded, PrDrawRecorder* recorder, float width, float height, const PrAppDisplay& display,
        const PrAppUserPreferences& preferences) {
    std::lock_guard<std::mutex> lock(loaded.mutex);
    loaded.viewport = PrVec2{width, height};
    if (loaded.html != nullptr)
        drawHtml(*loaded.html, recorder, width, height, display, preferences);
    else if (loaded.lottie != nullptr)
        drawLottie(*loaded.lottie, recorder, PrVec2{width, height}, loaded.frame);
    else if (loaded.pdf != nullptr)
        drawPdf(*loaded.pdf, recorder, width, height);
}

// A PDF scrolls under a lock of its own, which a draw that records its pages holds only briefly (pdfScroll), so its
// scroll offset is read and set without the source's lock.

void input(Loaded& loaded, const PrAppEvent& event) {
    if (loaded.pdf != nullptr) {
        if (event.kind == PrAppEventKind_Scroll)
            pdfScrollTo(*loaded.pdf, pdfScroll(*loaded.pdf) + prAppEventScrollPixels(&event, kPrAppScrollLineHeight));
        return;
    }
    std::lock_guard<std::mutex> lock(loaded.mutex);
    if (loaded.html != nullptr)
        htmlInput(*loaded.html, event);
}

PrVec2 scroll(Loaded& loaded) {
    if (loaded.pdf != nullptr)
        return pdfScroll(*loaded.pdf);
    std::lock_guard<std::mutex> lock(loaded.mutex);
    if (loaded.html != nullptr)
        return htmlScroll(*loaded.html);
    return PrVec2{0, 0};
}

void scrollTo(Loaded& loaded, PrVec2 offset) {
    if (loaded.pdf != nullptr) {
        pdfScrollTo(*loaded.pdf, offset);
        return;
    }
    std::lock_guard<std::mutex> lock(loaded.mutex);
    if (loaded.html != nullptr)
        htmlScrollTo(*loaded.html, offset);
}

float contentWidth(Loaded& loaded) {
    if (loaded.pdf != nullptr)
        return pdfContentWidth(*loaded.pdf);
    std::lock_guard<std::mutex> lock(loaded.mutex);
    if (loaded.html != nullptr)
        return htmlContentWidth(*loaded.html);
    return loaded.viewport.x;
}

PrAppOutput output(Loaded& loaded, PrAppWindow* window, PrClockTime time) {
    std::lock_guard<std::mutex> lock(loaded.mutex);
    if (loaded.html == nullptr)
        return PrAppOutput{};
    htmlSetWindow(*loaded.html, window);
    return htmlOutput(*loaded.html, time);
}

PrSemanticNode SourceSemantics::nodeAt(PrVec2 point) const {
    if (tree == nullptr)
        return kPrSemanticNodeNone;
    if (placements.empty())
        return prSemanticTreeNodeAt(tree, kPrSemanticPageNone, point);
    for (uint32_t i = 0; i < uint32_t(placements.size()); ++i) {
        const PrSemanticPlacement& p = placements[i];
        if (!prRectContains(p.clip, point))
            continue;
        PrVec2 local{(point.x - p.offset.x) / p.scale, (point.y - p.offset.y) / p.scale};
        PrSemanticNode node = prSemanticTreeNodeAt(tree, i + 1, local);
        if (node != kPrSemanticNodeNone)
            return node;
    }
    return kPrSemanticNodeNone;
}

PrRect SourceSemantics::bounds(PrSemanticNode node) const {
    if (tree == nullptr)
        return PrRect{};
    PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(tree, node);
    if (placements.empty())
        return !prRectIsEmpty(desc.bounds) ? desc.bounds : prSemanticTreeNodeExtent(tree, node, kPrSemanticPageNone);
    if (!prRectIsEmpty(desc.bounds)) {
        bool paged = desc.page != kPrSemanticPageNone && desc.page <= placements.size();
        return paged ? placed(placements[desc.page - 1], desc.bounds) : PrRect{};
    }
    PrRect bounds{};
    for (uint32_t i = 0; i < uint32_t(placements.size()); ++i) {
        if (!prRectIsEmpty(placements[i].clip))
            bounds = prRectUnion(bounds, placed(placements[i], prSemanticTreeNodeExtent(tree, node, i + 1)));
    }
    return bounds;
}

void SourceSemantics::appendTo(PrSemanticTree* into, PrSemanticNode parent, const PrSemanticPlacement& placement) const {
    if (tree == nullptr)
        return;
    if (placements.empty()) {
        prSemanticTreeAppendTree(into, parent, tree, &placement, 1);
        return;
    }
    // Each page's placement in the viewport, placed where the viewport shows.
    std::vector<PrSemanticPlacement> composed;
    composed.reserve(placements.size());
    for (const PrSemanticPlacement& p : placements) {
        PrRect clip = prRectIsEmpty(p.clip) ? PrRect{} : placed(placement, p.clip);
        composed.push_back(PrSemanticPlacement{
            .page = placement.page,
            .offset = PrVec2{
                placement.offset.x + p.offset.x * placement.scale,
                placement.offset.y + p.offset.y * placement.scale,
            },
            .scale = p.scale * placement.scale,
            .clip = clip,
        });
    }
    prSemanticTreeAppendTree(into, parent, tree, composed.data(), uint32_t(composed.size()));
}

SourceSemantics semantics(Loaded& loaded) {
    std::lock_guard<std::mutex> lock(loaded.mutex);
    SourceSemantics out;
    if (loaded.html != nullptr) {
        out.owned.reset(prSemanticTreeCreate(nullptr));
        htmlSemantics(*loaded.html, out.owned.get());
        out.tree = out.owned.get();
    } else if (loaded.pdf != nullptr) {
        out.keep = loaded.pdf;
        out.tree = pdfSemantics(*loaded.pdf, &out.placements);
    }
    return out;
}

bool act(Loaded& loaded, uint64_t key, PrSemanticActionFlags action, PrStringView value, PrClockTime time) {
    std::lock_guard<std::mutex> lock(loaded.mutex);
    return loaded.html != nullptr && htmlAct(*loaded.html, key, action, value, time);
}

const std::vector<Document>& Collection::documents() const {
    if (listed_ == nullptr)
        listed_ = std::make_shared<const std::vector<Document>>(list());
    return *listed_;
}

Input formatInput(Source source) {
    return Input{formatName(source.format), std::move(source)};
}

const std::vector<Collection>& allCollections() {
    static const std::vector<Collection> collections = [] {
        std::vector<Collection> all;
        std::vector<Collection> (*const suites[])() = {
            praxCollections, wptCollections, mathmlCollections, svgCollections, lottieCollections, markdownCollections,
            princeCollections, pdfiumCollections, pdfjsCollections,
        };
        for (std::vector<Collection> (*suite)() : suites) {
            for (Collection& c : suite())
                all.push_back(std::move(c));
        }
        return all;
    }();
    return collections;
}

std::string queryEscaped(const std::string& text) {
    std::string out;
    for (char c : text) {
        uint8_t byte = uint8_t(c);
        bool plain = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') ||
            c == '/' || c == '-' || c == '_' || c == '.' || c == '~' || c == ':';
        if (plain) {
            out += c;
        } else {
            char escaped[4];
            std::snprintf(escaped, sizeof(escaped), "%%%02X", byte);
            out += escaped;
        }
    }
    return out;
}

std::string fileUrl(const std::filesystem::path& path) {
    // A path that starts with a drive, as on Windows, takes a slash before it.
    std::string absolute = std::filesystem::absolute(path).lexically_normal().generic_string();
    return (absolute.starts_with('/') ? "file://" : "file:///") + queryEscaped(absolute);
}

std::string readFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::stringstream text;
    text << file.rdbuf();
    return text.str();
}

PrUVec2 imageExtent(PrImageDecoder* decoder, const std::filesystem::path& path) {
    const PrBlobSource* source = prFileSource(systemFiles(), path.string());
    PrUVec2 extent{0, 0};
    if (prImageDecoderOpen(decoder, source, nullptr) == PrStatus_Ok)
        extent = prImageDecoderInfo(decoder)->extent;
    prBlobSourceRelease(source);
    prImageDecoderClose(decoder);
    return extent;
}

std::string htmlTitle(const std::filesystem::path& path) {
    std::string text = readFile(path);
    size_t open = text.find("<title>");
    size_t close = open == std::string::npos ? open : text.find("</title>", open);
    if (close == std::string::npos)
        return {};
    return text.substr(open + 7, close - open - 7);
}

std::string fileNameOf(const std::string& name) {
    std::string out;
    bool gap = false;
    for (char c : name) {
        bool upper = c >= 'A' && c <= 'Z';
        if (!upper && !(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9')) {
            gap = true;
            continue;
        }
        if (gap && !out.empty())
            out += '-';
        gap = false;
        out += upper ? char(c - 'A' + 'a') : c;
    }
    return out;
}

bool documentNamed(const Collection& collection, uint32_t index, const char* which) {
    if (which == nullptr)
        return true;
    char* end = nullptr;
    long number = std::strtol(which, &end, 10);
    if (end != which && *end == 0)
        return number == long(index) + 1;
    return fileNameOf(collection.documents()[index].name).find(fileNameOf(which)) != std::string::npos;
}

} // namespace viewer
