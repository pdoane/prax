// The PDF viewer (html_pdf.h)

#include "pr/html_pdf.h"
#include "html/src/html_pdf.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/atomic.h"
#include "pr/blob.h"
#include "pr/count_of.h"
#include "pr/css_intersection_observer.h"
#include "pr/css_presentation.h"
#include "pr/css_view.h"
#include "pr/draw_picture.h"
#include "pr/float.h"
#include "pr/mem.h"
#include "pr/mime.h"
#include "pr/mutex.h"
#include "pr/pdf_document.h"
#include "pr/pdf_draw.h"
#include "pr/pdf_file.h"
#include "pr/pdf_semantics.h"
#include "pr/pdf_text.h"
#include "pr/raw_array.h"
#include "pr/sort.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/text_font.h"
#include "pr/text_geometry.h"
#include "pr/text_motion.h"
#include "pr/text_selection.h"
#include "pr/texture_cache.h"
#include "pr/url.h"

#include "css/src/css_presentation_hooks.h"
#include "css/src/css_view.h"
#include "dom/src/dom_node.h"
#include "html/src/html_page.h"
#include "html/src/html_window.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

namespace {

// CSS pixels to the point (css-values-4/#absolute-lengths): 96 to the inch, and 72 points to the inch.
constexpr float kPxPerPoint = 96.0f / 72.0f;

// The style of the viewer's document. The pages go down the document, 12px apart and from its edges, as the draw
// viewer's (tools/viewer) do, centered on a neutral background. A page is shown at its size, the size that it prints
// at, as CSS's absolute lengths make a point a point, and shrinks with its ratio to fit a narrower viewport, so that no
// page is wider than the view that shows it. Each is white paper, under the content that the page draws over it, with a
// shadow to set it off.
constexpr PrStringView kStyle = ":root { background: rgb(82, 86, 89); color: white; font: 16px system-ui, sans-serif; }\n"
    "body { margin: 0; padding: 12px 12px 0; }\n"
    "section { display: block; margin-bottom: 12px; }\n"
    "embed { display: block; margin: 0 auto; max-width: 100%; height: auto; background: white;"
    " box-shadow: 0 1px 4px rgb(0 0 0 / 0.5); }\n"
    "p { margin: 0 0 12px; text-align: center; }\n";

// The pages whose painters a viewer keeps are those within a viewport's extent of it, above and below, so that a page
// scrolled into view is usually drawn before it shows.
constexpr PrStringView kNearMargin = "100% 0px";

void retain(HtmlPdfDocument* pdf) {
    pdf->references.fetchAddRelaxed(1);
}

void release(HtmlPdfDocument* PR_NULLABLE pdf) {
    if (pdf == nullptr || pdf->references.fetchSub(1) != 1)
        return;
    for (uint32_t i = 0; i < pdf->pageCount; ++i) {
        prDrawPictureRelease(pdf->pages[i].recording);
        pdf->pages[i].highlight.reset();
        prMutexReset(&pdf->pages[i].lock);
    }
    for (const HtmlPdfThumbnail& thumbnail : pdf->thumbnails)
        prDrawPictureRelease(thumbnail.recording);
    pdf->thumbnails.reset();
    prMutexReset(&pdf->thumbnailLock);
    prMemoryFree(pdf->pages);
    prPdfDocumentDestroy(pdf->document);
    prPdfFileDestroy(pdf->file);
    prMemoryFree(pdf);
}

// Records the page's content in its space, as a reader shows it over white paper.
const PrDrawPicture* record(const HtmlPdfPage* page) {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    PrPdfDrawOptions options = prPdfDrawOptionsDefault();
    options.codec = page->pdf->codec;
    options.textures = page->pdf->textures;
    prPdfPageDraw(page->pdf->document, page->index, &options, recorder);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    prDrawRecorderDestroy(recorder);
    return picture;
}

// Draws the page at `extent` (PrLayoutPaintFn), from its recording, which is made at the first paint and again once it
// awaits an image, which the paint after the image's arrival then draws, and the selection's highlight over it. The
// highlight multiplies what the page shows beneath it, so that text stays as dark as it is.
void paintPage(void* PR_NULLABLE context, PrVec2 extent, PrDrawRecorder* recorder) {
    HtmlPdfPage* page = static_cast<HtmlPdfPage*>(context);
    if (page->extent.x <= 0 || page->extent.y <= 0)
        return;
    prMutexLock(&page->lock);
    if (page->recording == nullptr || prDrawPictureAwaitedCount(page->recording) != 0) {
        prDrawPictureRelease(page->recording);
        page->recording = record(page);
    }
    const PrDrawPicture* recording = page->recording;
    prDrawPictureRetain(recording);
    PrAffine2 scale = prAffine2Scale(PrVec2{extent.x / page->extent.x, extent.y / page->extent.y});
    prDrawPushTransform(recorder, PrDrawTransform{.affine = prDAffine2FromAffine2(scale)});
    prDrawEmbed(recorder, recording, PrDVec2{0, 0});
    PrDrawPaint paint{.color = page->highlightColor, .blendMode = PrDrawBlendMode_Multiply};
    for (PrRect rect : page->highlight)
        prDrawShape(recorder, prDrawGeometryRect(rect), paint);
    prMutexUnlock(&page->lock);
    prDrawPop(recorder);
    prDrawPictureRelease(recording);
}

void painterRetain(void* PR_NULLABLE context) {
    retain(static_cast<HtmlPdfPage*>(context)->pdf);
}

void painterRelease(void* PR_NULLABLE context) {
    release(static_cast<HtmlPdfPage*>(context)->pdf);
}

// Releases the PDF of a page's element as the element is freed (DomElementState::forgetEmbedded).
void forgetPage(void* data) {
    release(static_cast<HtmlPdfPage*>(data)->pdf);
}

// Returns the page that the element shows, or null for an element that is not a page of a viewer.
HtmlPdfPage* PR_NULLABLE pageOf(const PrDomElement* element) {
    const DomElementState* state = element->state;
    return state != nullptr && state->forgetEmbedded == forgetPage ? static_cast<HtmlPdfPage*>(state->embedded) : nullptr;
}

// Gives the page's element a painter of the page while it is near the viewport, and takes it away, with the page's
// recording, once it is not, so that the viewer keeps what the pages near the viewport draw and no more.
void showPage(PrDomElement* element, bool near) {
    HtmlPdfPage* page = pageOf(element);
    DomElementState* state = element->state;
    if (page == nullptr || near == (state->vector.paint != nullptr))
        return;
    prLayoutPainterRelease(state->vector);
    state->vector = PrLayoutPainter{};
    if (near) {
        state->vector = PrLayoutPainter{
            .context = page,
            .paint = paintPage,
            .retain = painterRetain,
            .release = painterRelease,
        };
        prLayoutPainterRetain(state->vector);
    } else {
        prMutexLock(&page->lock);
        prDrawPictureRelease(page->recording);
        page->recording = nullptr;
        prMutexUnlock(&page->lock);
    }
    if (domIsConnected(element))
        cssPresentationElementContentChanged(element);
}

// Delivers the observer's entries: each page that comes near the viewport is drawn, and each that leaves it is not.
void pagesIntersected(void* PR_NULLABLE context, PrCssIntersectionObserver* observer) {
    (void)context;
    PrCssIntersectionObserverEntry entries[16];
    for (uint32_t count = 0; (count = prCssIntersectionObserverTakeRecords(observer, entries, countOf(entries))) != 0;) {
        for (uint32_t i = 0; i < count; ++i) {
            showPage(entries[i].target, entries[i].isIntersecting);
            prDomNodeRelease(prDomElementAsNode(entries[i].target));
        }
    }
}

// Why a PDF does not read, as the error document says it.
PrStringView failureReason(PrStatus status) {
    switch (status) {
        case PrStatus_NotSupported: return "The PDF is encrypted, which the viewer does not read.";
        case PrStatus_InvalidState: return "The viewer has no codecs to read the file with.";
        case PrStatus_NotAllowed: return "A sandboxed frame does not show PDFs.";
        default: return "The file is not a PDF that the viewer can read.";
    }
}

// Reads the PDF `bytes` with the page's codecs, fonts and texture cache into a document with no references.
PrStatus readPdf(PrHtmlPage* page, PrStringView bytes, HtmlPdfDocument** out) {
    *out = nullptr;
    if (page->host.compress == nullptr)
        return PrStatus_InvalidState;
    const PrBlob* blob = prBlobCopy(prStringBytes(bytes));
    PrPdfFile* file = nullptr;
    PrStatus status = prPdfFileCreate(blob, page->host.compress, nullptr, &file);
    prBlobRelease(blob);
    if (status != PrStatus_Ok)
        return status;
    PrPdfDocumentOptions options = prPdfDocumentOptionsDefault();
    options.fonts = page->host.font != nullptr ? prTextFontSet(page->host.font) : nullptr;
    PrPdfDocument* document = nullptr;
    status = prPdfDocumentCreate(file, &options, &document);
    if (status != PrStatus_Ok) {
        prPdfFileDestroy(file);
        return status;
    }
    HtmlPdfDocument* pdf = allocZeroed<PrHtmlPdf>();
    prMutexInit(&pdf->thumbnailLock);
    pdf->file = file;
    pdf->document = document;
    pdf->codec = page->host.images;
    pdf->textures = page->window->textures;
    pdf->pageCount = prPdfDocumentPageCount(document);
    pdf->pages = allocZeroedArray<HtmlPdfPage>(pdf->pageCount);
    for (uint32_t i = 0; i < pdf->pageCount; ++i) {
        PrPdfPage read = prPdfDocumentPage(document, i);
        HtmlPdfPage& shown = pdf->pages[i];
        shown.pdf = pdf;
        shown.index = i;
        shown.extent = prPdfPageExtent(&read);
        prMutexInit(&shown.lock);
    }
    *out = pdf;
    return PrStatus_Ok;
}

// Appends an element of `tag` to `parent` and returns it.
PrDomElement* append(PrDomNode* parent, PrDomTag tag) {
    PrDomElement* element = domElementCreate(parent->document, PrDomNamespace_Html, tag, PrStringView{});
    domInsert(parent, element, nullptr);
    return element;
}

// Appends an element of `tag` to `parent` whose only child is the text `text`, and returns it.
PrDomElement* appendText(PrDomNode* parent, PrDomTag tag, PrStringView text) {
    PrDomElement* element = append(parent, tag);
    domInsert(element, domTextCreate(parent->document, text), nullptr);
    return element;
}

// Returns the last segment of the URL's path, which names the file as a browser's tab does, or the whole URL if its
// path has none.
PrStringView fileNameOf(const PrUrl* url, PrStringView whole) {
    PrStringView path = prUrlPath(url);
    size_t slash = path.size;
    while (slash > 0 && path.data[slash - 1] != '/')
        --slash;
    return slash < path.size ? prStringSlice(path, slash, path.size - slash) : whole;
}

// Returns the page that the fragment names (RFC 8118, 3): its page parameter, a page number from 1, among the
// parameters that & separates. Returns false if it names none of the document's pages.
bool pageOfFragment(PrStringView fragment, uint32_t pageCount, uint32_t* out) {
    size_t start = 0;
    for (size_t at = 0; at <= fragment.size; ++at) {
        if (at != fragment.size && fragment.data[at] != '&')
            continue;
        PrStringView parameter = prStringSlice(fragment, start, at - start);
        start = at + 1;
        if (!prStringStartsWith(parameter, "page="))
            continue;
        PrStringView digits = prStringSlice(parameter, 5, parameter.size - 5);
        uint64_t number = 0;
        bool read = digits.size != 0 && digits.size <= 9;
        for (size_t i = 0; read && i < digits.size; ++i) {
            read = prAsciiIsDigit(digits.data[i]);
            number = number * 10 + uint64_t(digits.data[i] - '0');
        }
        if (read && number >= 1 && number <= pageCount) {
            *out = uint32_t(number - 1);
            return true;
        }
    }
    return false;
}

// Returns the area of `rect` that shows within a viewport of `extent`, in square CSS pixels.
double areaShown(PrDomRect rect, PrLayoutVec extent) {
    double width = prF64Min(rect.x + rect.width, prLayoutUnitToPxDouble(extent.x)) - prF64Max(rect.x, 0.0);
    double height = prF64Min(rect.y + rect.height, prLayoutUnitToPxDouble(extent.y)) - prF64Max(rect.y, 0.0);
    return width > 0 && height > 0 ? width * height : 0;
}

// Returns true if `rect` shows whole within a viewport of `extent`.
bool shownWhole(PrDomRect rect, PrLayoutVec extent) {
    return rect.width > 0 && rect.height > 0 && rect.x >= 0 && rect.y >= 0 &&
        rect.x + rect.width <= prLayoutUnitToPxDouble(extent.x) &&
        rect.y + rect.height <= prLayoutUnitToPxDouble(extent.y);
}

// Finds the page most in view (prHtmlPdfViewerCurrentPage), from the boxes of the document as it is laid out: the
// current page while it shows whole, or else the page that shows the most of its area, the first of those that show as
// much. The pages go down the document in order, so a search finds the first page that reaches into the viewport, and
// the pages from it to the first below the viewport are those that show, which are few: the cost is a box for each step
// of the search and for each page that shows.
void findCurrentPage(HtmlPdfViewer* viewer) {
    const RawArray<PrDomElement*>& embeds = viewer->embeds;
    if (embeds.count == 0)
        return;
    PrLayoutVec extent = cssViewViewportPort(viewer->window->document);
    if (shownWhole(prCssElementGetBoundingClientRect(embeds.data[viewer->current]), extent))
        return;
    uint32_t low = 0;
    uint32_t high = embeds.count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        PrDomRect rect = prCssElementGetBoundingClientRect(embeds.data[middle]);
        if (rect.y + rect.height <= 0)
            low = middle + 1;
        else
            high = middle;
    }
    uint32_t best = low < embeds.count ? low : embeds.count - 1;
    double bestArea = 0;
    double bottom = prLayoutUnitToPxDouble(extent.y);
    for (uint32_t i = low; i < embeds.count; ++i) {
        PrDomRect rect = prCssElementGetBoundingClientRect(embeds.data[i]);
        if (rect.y >= bottom)
            break;
        double area = areaShown(rect, extent);
        if (area > bestArea) {
            best = i;
            bestArea = area;
        }
    }
    viewer->current = best;
}

// Scrolls the viewer's document so that `point` of the page at `index`, in the page's space, shows at the top left of
// the viewport. A coordinate of the point that is NaN keeps the document's scroll along its axis, except that the top
// of the page shows at the top where the point gives no y. The page becomes the current page.
void scrollToPage(HtmlPdfViewer* viewer, uint32_t index, PrVec2 point) {
    PR_ASSERT(index < viewer->embeds.count);
    PrHtmlWindow* window = viewer->window;
    PrDomRect box = prCssElementGetBoundingClientRect(viewer->embeds.data[index]);
    PrVec2 extent = viewer->pdf->pages[index].extent;
    double scale = extent.x > 0 ? box.width / double(extent.x) : 0;
    PrCssScrollToOptions options{
        .hasLeft = !prF32IsNan(point.x),
        .hasTop = true,
        .behavior = PrCssScrollBehavior_Instant,
        .left = prHtmlWindowScrollX(window) + box.x + (prF32IsNan(point.x) ? 0.0 : double(point.x) * scale),
        .top = prHtmlWindowScrollY(window) + box.y + (prF32IsNan(point.y) ? 0.0 : double(point.y) * scale),
    };
    prHtmlWindowScroll(window, &options);
    viewer->current = index;
}

// Returns the kept thumbnail of the page at `index` of the PDF, or null, for a caller that holds the lock.
HtmlPdfThumbnail* PR_NULLABLE thumbnailOf(HtmlPdfDocument* pdf, uint32_t index) {
    for (HtmlPdfThumbnail& thumbnail : pdf->thumbnails) {
        if (thumbnail.page == index)
            return &thumbnail;
    }
    return nullptr;
}

// Returns true if the kept thumbnail is current: drawn in the texture cache's generation, and since the last arrival of
// the cache if it awaits an image.
bool isCurrent(const HtmlPdfDocument* pdf, const HtmlPdfThumbnail& thumbnail) {
    const PrTextureCache* textures = pdf->textures;
    if (textures == nullptr)
        return true;
    return thumbnail.generation == prTextureCacheGeneration(textures) &&
        (prDrawPictureAwaitedCount(thumbnail.recording) == 0 || thumbnail.arrivals == prTextureCacheArrivals(textures));
}

// Returns the viewer of the window, if its document is a PDF viewer's that shows a PDF.
HtmlPdfViewer* PR_NULLABLE viewerOf(PrHtmlWindow* PR_NULLABLE window) {
    HtmlPdfViewer* viewer = window != nullptr ? window->pdfViewer : nullptr;
    return viewer != nullptr && viewer->pdf != nullptr ? viewer : nullptr;
}

// Returns the PDF's text, which is read the first time that it is asked for.
PrPdfText* textOf(HtmlPdfViewer* viewer) {
    if (viewer->text == nullptr)
        viewer->text = prPdfTextCreate(viewer->pdf->document, nullptr);
    return viewer->text;
}

// Sets each page's highlight to what the viewer's selection covers of it, in the background that its embed's
// ::selection gives, which is the system's Highlight unless a rule says otherwise (css-pseudo-4/#highlight-styling),
// and repaints the pages whose highlight changes. Only the pages that the selection covers, or that it covered, are
// visited, so that the cost follows the selection and not the document.
void highlight(HtmlPdfViewer* viewer, PrDomDocument* document) {
    HtmlPdfDocument* pdf = viewer->pdf;
    PrPdfText* text = textOf(viewer);
    RawArray<PrRect> rects;
    if (viewer->selected && !prTextSelectionIsCollapsed(viewer->selection)) {
        PrTextGeometry geometry = prPdfTextGeometry(text);
        PrTextPosition start{};
        PrTextPosition end{};
        prTextSelectionRange(&geometry, viewer->selection, &start, &end);
        uint32_t count = prTextRangeRects(&geometry, start, end, nullptr, 0);
        rects.resize(count);
        prTextRangeRects(&geometry, start, end, rects.data, count);
    }
    // Each rectangle's page, and the pages to visit: those that the rectangles are on and those highlighted before.
    RawArray<uint32_t> rectPages;
    RawArray<uint32_t> visit;
    for (PrRect rect : rects) {
        uint32_t at = prPdfTextPageAt(text, PrVec2{(rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2});
        rectPages.push(at);
        visit.push(at);
    }
    visit.append(viewer->highlighted.data, viewer->highlighted.count);
    sortItems(visit.span(), [](uint32_t a, uint32_t b) { return a < b; });
    uint32_t unique = 0;
    for (uint32_t i = 0; i < visit.count; ++i) {
        if (unique == 0 || visit.data[unique - 1] != visit.data[i])
            visit.data[unique++] = visit.data[i];
    }
    visit.resize(unique);
    PrCssPresentation* presentation = cssPresentationOf(document);
    viewer->highlighted.clear();
    for (uint32_t i : visit) {
        HtmlPdfPage& page = pdf->pages[i];
        PrVec2 origin = prPdfTextPageOrigin(text, i);
        RawArray<PrRect> shown;
        for (uint32_t k = 0; k < rects.count; ++k) {
            if (rectPages.data[k] == i)
                shown.push(prRectOffset(rects.data[k], PrVec2{-origin.x, -origin.y}));
        }
        if (shown.count != 0)
            viewer->highlighted.push(i);
        PrDomElement* embed = viewer->embeds.data[i];
        PrColor16 color{};
        PrColor16 background{};
        if (presentation != nullptr && shown.count != 0)
            prCssPresentationSelectionColors(presentation, embed, &color, &background);
        prMutexLock(&page.lock);
        bool same = shown.count == page.highlight.count && (shown.count == 0 ||
            prMemEquals(&background, &page.highlightColor, sizeof(PrColor16)));
        for (uint32_t k = 0; k < shown.count && same; ++k) {
            const PrRect& x = shown.data[k];
            const PrRect& y = page.highlight.data[k];
            same = x.left == y.left && x.top == y.top && x.right == y.right && x.bottom == y.bottom;
        }
        if (!same) {
            page.highlight.clear();
            page.highlight.append(shown.data, shown.count);
            page.highlightColor = background;
        }
        prMutexUnlock(&page.lock);
        shown.reset();
        if (!same && domIsConnected(embed))
            cssPresentationElementContentChanged(embed);
    }
    visit.reset();
    rectPages.reset();
    rects.reset();
}

// Returns the viewer of the document of the page `element`, and writes the point `point` of the page, as `size` shows
// it, to `out` in the space of the PDF's text. Returns null for an element that is not a page of a viewer.
HtmlPdfViewer* PR_NULLABLE viewerAt(PrDomElement* element, PrVec2 point, PrVec2 size, PrVec2* out) {
    HtmlPdfPage* page = pageOf(element);
    HtmlPdfViewer* viewer = page != nullptr ? viewerOf(prHtmlDocumentDefaultView(element->document)) : nullptr;
    if (viewer == nullptr || viewer->pdf != page->pdf || size.x <= 0 || size.y <= 0)
        return nullptr;
    PrVec2 origin = prPdfTextPageOrigin(textOf(viewer), page->index);
    *out = PrVec2{origin.x + point.x * page->extent.x / size.x, origin.y + point.y * page->extent.y / size.y};
    return viewer;
}

} // namespace

bool htmlIsPdfMimeType(PrStringView type) {
    PrStringView essence = prMimeTypeEssenceFromString(type);
    return prAsciiEqualsFold(essence, "application/pdf") || prAsciiEqualsFold(essence, "text/pdf");
}

void htmlPdfLoad(PrHtmlPage* page, PrStringView bytes) {
    PrHtmlWindow* window = page->window;
    PrDomDocument* document = window->document;
    htmlPdfReset(window);
    HtmlPdfViewer* viewer = allocZeroed<PrHtmlPdfViewer>();
    viewer->window = window;
    window->pdfViewer = viewer;
    // A sandboxed document does not read the PDF (HtmlSandboxFlag_Plugins).
    bool sandboxed = (window->sandbox & HtmlSandboxFlag_Plugins) != 0;
    PrStatus status = sandboxed ? PrStatus_NotAllowed : readPdf(page, bytes, &viewer->pdf);
    if (viewer->pdf != nullptr)
        retain(viewer->pdf);

    document->quirks = DomQuirks_No;
    PrDomElement* html = append(document, PrDomTag_Html);
    PrDomElement* head = append(html, PrDomTag_Head);
    PrRawString url = prUrlSerialize(document->url, PrUrlSerialization_ExcludeFragment);
    appendText(head, PrDomTag_Title, fileNameOf(document->url, prRawStringView(&url)));
    prRawStringReset(&url);
    appendText(head, PrDomTag_Style, kStyle);
    PrDomElement* body = append(html, PrDomTag_Body);
    if (status != PrStatus_Ok) {
        appendText(body, PrDomTag_P, "This PDF cannot be shown.");
        appendText(body, PrDomTag_P, failureReason(status));
        return;
    }
    HtmlPdfDocument* pdf = viewer->pdf;
    if (pdf->pageCount == 0) {
        appendText(body, PrDomTag_P, "This PDF has no pages.");
        return;
    }
    PrCssIntersectionObserverInit init = prCssIntersectionObserverInitDefault();
    init.rootMargin = kNearMargin;
    PrCssIntersectionCallback callback = {.invoke = pagesIntersected};
    prCssIntersectionObserverCreate(document, &init, &callback, &viewer->observer);
    PrTextBuffer label{};
    for (uint32_t i = 0; i < pdf->pageCount; ++i) {
        // A section that has a label is a region, which the label names.
        PrDomElement* section = append(body, PrDomTag_Section);
        prTextBufferClear(&label);
        prTextBufferAppend(&label, "Page ");
        prTextBufferAppendU64(&label, i + 1, 10);
        domSetAttribute(section, PrDomNamespace_None, "aria-label", prTextBufferView(&label));
        // The embed shows the page from its insertion, which its state gives its box.
        PrDomElement* embed = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Embed, PrStringView{});
        DomElementState* state = domElementState(embed);
        retain(pdf);
        state->embedded = &pdf->pages[i];
        state->forgetEmbedded = forgetPage;
        domInsert(section, embed, nullptr);
        domNodeRetain(embed);
        viewer->embeds.push(embed);
        if (viewer->observer != nullptr)
            prCssIntersectionObserverObserve(viewer->observer, embed);
    }
    prTextBufferReset(&label);
    viewer->scrollPending = prUrlFragment(document->url).data != nullptr;
}

void htmlPdfFrame(PrHtmlWindow* window) {
    HtmlPdfViewer* viewer = window->pdfViewer;
    if (viewer == nullptr || !viewer->scrollPending)
        return;
    viewer->scrollPending = false;
    htmlPdfScrollToFragment(window, prUrlFragment(window->document->url));
}

void htmlPdfFrameLaidOut(PrHtmlWindow* window) {
    if (HtmlPdfViewer* viewer = viewerOf(window))
        findCurrentPage(viewer);
}

bool htmlPdfScrollToFragment(PrHtmlWindow* window, PrStringView fragment) {
    HtmlPdfViewer* viewer = window->pdfViewer;
    uint32_t index = 0;
    if (viewer == nullptr || viewer->pdf == nullptr || !pageOfFragment(fragment, viewer->pdf->pageCount, &index))
        return false;
    PrDomElement* section = domElementFromNode(viewer->embeds.data[index]->parent);
    if (section == nullptr)
        return false;
    PrCssScrollIntoViewOptions options = prCssScrollIntoViewOptionsDefault();
    options.behavior = PrCssScrollBehavior_Instant;
    prCssElementScrollIntoView(section, &options);
    viewer->current = index;
    return true;
}

void htmlPdfReset(PrHtmlWindow* window) {
    HtmlPdfViewer* viewer = window->pdfViewer;
    if (viewer == nullptr)
        return;
    window->pdfViewer = nullptr;
    if (viewer->observer != nullptr) {
        prCssIntersectionObserverDisconnect(viewer->observer);
        prCssIntersectionObserverRelease(viewer->observer);
    }
    for (PrDomElement* embed : viewer->embeds)
        domNodeRelease(embed);
    viewer->embeds.reset();
    prPdfSemanticsDestroy(viewer->semantics);
    prPdfTextDestroy(viewer->text);
    viewer->highlighted.reset();
    release(viewer->pdf);
    prMemoryFree(viewer);
}

PrSemanticTree* PR_NULLABLE htmlPdfSemantics(PrHtmlWindow* window) {
    HtmlPdfViewer* viewer = viewerOf(window);
    if (viewer == nullptr)
        return nullptr;
    if (viewer->semantics == nullptr)
        viewer->semantics = prPdfSemanticsCreate(textOf(viewer));
    return prPdfSemanticsTree(viewer->semantics);
}

PrDomElement* PR_NULLABLE htmlPdfPageElement(PrHtmlWindow* window, uint32_t index, PrVec2* extent) {
    HtmlPdfViewer* viewer = viewerOf(window);
    if (viewer == nullptr || index >= viewer->pdf->pageCount)
        return nullptr;
    *extent = viewer->pdf->pages[index].extent;
    return viewer->embeds.data[index];
}

bool htmlPdfPageNaturalSize(const PrDomElement* element, PrLayoutNaturalSize* out) {
    const HtmlPdfPage* page = pageOf(element);
    if (page == nullptr)
        return false;
    *out = prLayoutNaturalSizeNone();
    out->width = prLayoutUnitFromPx(page->extent.x * kPxPerPoint);
    out->height = prLayoutUnitFromPx(page->extent.y * kPxPerPoint);
    return true;
}

bool htmlPdfIsPage(const PrDomElement* element) {
    return pageOf(element) != nullptr;
}

void htmlPdfPress(PrDomElement* element, PrVec2 point, PrVec2 size, uint32_t presses, bool extend) {
    PrVec2 at{};
    HtmlPdfViewer* viewer = viewerAt(element, point, size, &at);
    if (viewer == nullptr)
        return;
    PrTextGeometry geometry = prPdfTextGeometry(viewer->text);
    PrTextPosition position{};
    if (extend && viewer->selected) {
        if (prTextPositionFromPoint(&geometry, at, &position)) {
            viewer->selection.focus = position;
            viewer->selection.hasGoal = false;
        }
        viewer->unit = PrTextUnit_Character;
        viewer->pressed = PrTextSelection{.anchor = viewer->selection.anchor, .focus = viewer->selection.anchor};
    } else {
        // One press places the selection's ends, two select a word, three a line and four the block that holds it.
        viewer->unit = PrTextUnit_Character;
        if (presses == 2)
            viewer->unit = PrTextUnit_Word;
        else if (presses == 3)
            viewer->unit = PrTextUnit_Line;
        else if (presses >= 4)
            viewer->unit = PrTextUnit_Paragraph;
        viewer->selected = prTextSelectionAtPoint(&geometry, at, viewer->unit, &viewer->selection);
        viewer->pressed = viewer->selection;
    }
    highlight(viewer, element->document);
}

void htmlPdfDrag(PrDomElement* element, PrVec2 point, PrVec2 size) {
    PrVec2 at{};
    HtmlPdfViewer* viewer = viewerAt(element, point, size, &at);
    if (viewer == nullptr || !viewer->selected)
        return;
    PrTextGeometry geometry = prPdfTextGeometry(viewer->text);
    PrTextSelection extended{};
    if (prTextSelectionExtendToPoint(&geometry, viewer->pressed, at, viewer->unit, &extended)) {
        viewer->selection = extended;
        highlight(viewer, element->document);
    }
}

void htmlPdfDeselect(PrHtmlWindow* window) {
    HtmlPdfViewer* viewer = viewerOf(window);
    if (viewer == nullptr || !viewer->selected)
        return;
    viewer->selected = false;
    highlight(viewer, window->document);
}

bool htmlPdfSelectAll(PrHtmlWindow* window) {
    HtmlPdfViewer* viewer = viewerOf(window);
    if (viewer == nullptr)
        return false;
    PrTextGeometry geometry = prPdfTextGeometry(textOf(viewer));
    PrTextPosition any{};
    if (prTextPositionFromPoint(&geometry, PrVec2{0, 0}, &any)) {
        float goal = 0;
        bool hasGoal = false;
        viewer->selection = PrTextSelection{
            .anchor = prTextMotionMove(&geometry, any, PrTextMotion_TextStart, &goal, &hasGoal),
            .focus = prTextMotionMove(&geometry, any, PrTextMotion_TextEnd, &goal, &hasGoal),
        };
        viewer->pressed = viewer->selection;
        viewer->unit = PrTextUnit_Character;
        viewer->selected = true;
        highlight(viewer, window->document);
    }
    return true;
}

bool htmlPdfSelectedText(PrHtmlWindow* window, PrRawString* out) {
    HtmlPdfViewer* viewer = viewerOf(window);
    if (viewer == nullptr || !viewer->selected || prTextSelectionIsCollapsed(viewer->selection))
        return false;
    PrTextGeometry geometry = prPdfTextGeometry(viewer->text);
    PrTextPosition start{};
    PrTextPosition end{};
    prTextSelectionRange(&geometry, viewer->selection, &start, &end);
    *out = prTextRangeText(&geometry, start, end);
    return true;
}

} // namespace pr_impl

using namespace pr_impl;

PrHtmlPdfViewer* PR_NULLABLE prHtmlWindowPdfViewer(PrHtmlWindow* window) {
    return static_cast<PrHtmlPdfViewer*>(viewerOf(window));
}

PrHtmlPdf* prHtmlPdfViewerPdf(const PrHtmlPdfViewer* viewer) {
    return static_cast<PrHtmlPdf*>(viewer->pdf);
}

uint32_t prHtmlPdfViewerCurrentPage(const PrHtmlPdfViewer* viewer) {
    return viewer->current;
}

void prHtmlPdfViewerGoToPage(PrHtmlPdfViewer* viewer, uint32_t index) {
    PR_ASSERT(index < viewer->pdf->pageCount);
    scrollToPage(viewer, index, PrVec2{kPrF32Nan, kPrF32Nan});
}

void prHtmlPdfViewerGoTo(PrHtmlPdfViewer* viewer, const PrPdfDestination* destination) {
    PR_ASSERT(destination->page < viewer->pdf->pageCount);
    scrollToPage(viewer, destination->page, prPdfDestinationPoint(viewer->pdf->document, destination));
}

void prHtmlPdfRetain(PrHtmlPdf* pdf) {
    retain(pdf);
}

void prHtmlPdfRelease(PrHtmlPdf* PR_NULLABLE pdf) {
    release(pdf);
}

const PrPdfDocument* prHtmlPdfDocument(const PrHtmlPdf* pdf) {
    return pdf->document;
}

const PrDrawPicture* PR_NULLABLE prHtmlPdfThumbnail(PrHtmlPdf* pdf, uint32_t index, bool* current) {
    PR_ASSERT(index < pdf->pageCount);
    prMutexLock(&pdf->thumbnailLock);
    HtmlPdfThumbnail* thumbnail = thumbnailOf(pdf, index);
    const PrDrawPicture* recording = nullptr;
    *current = false;
    if (thumbnail != nullptr) {
        thumbnail->used = ++pdf->thumbnailAsks;
        recording = thumbnail->recording;
        prDrawPictureRetain(recording);
        *current = isCurrent(pdf, *thumbnail);
    }
    prMutexUnlock(&pdf->thumbnailLock);
    return recording;
}

void prHtmlPdfThumbnailDraw(PrHtmlPdf* pdf, uint32_t index) {
    PR_ASSERT(index < pdf->pageCount);
    prMutexLock(&pdf->thumbnailLock);
    HtmlPdfThumbnail* kept = thumbnailOf(pdf, index);
    bool current = kept != nullptr && isCurrent(pdf, *kept);
    if (current)
        kept->used = ++pdf->thumbnailAsks;
    prMutexUnlock(&pdf->thumbnailLock);
    if (current)
        return;
    // The state of the cache is read before the page is drawn, so that an image that arrives during the drawing makes
    // the recording stale. A recording that the viewer drew to show the page serves if it awaits nothing.
    HtmlPdfThumbnail made{.page = index, .recording = nullptr, .arrivals = 0, .generation = 0, .used = 0};
    if (pdf->textures != nullptr) {
        made.arrivals = prTextureCacheArrivals(pdf->textures);
        made.generation = prTextureCacheGeneration(pdf->textures);
    }
    HtmlPdfPage& page = pdf->pages[index];
    prMutexLock(&page.lock);
    if (page.recording != nullptr && prDrawPictureAwaitedCount(page.recording) == 0) {
        made.recording = page.recording;
        prDrawPictureRetain(made.recording);
    }
    prMutexUnlock(&page.lock);
    if (made.recording == nullptr)
        made.recording = record(&page);
    const PrDrawPicture* replaced = nullptr;
    prMutexLock(&pdf->thumbnailLock);
    made.used = ++pdf->thumbnailAsks;
    // Another thread may have drawn the page meanwhile, whose recording this one replaces. Otherwise the recording
    // asked for least recently makes room.
    HtmlPdfThumbnail* slot = thumbnailOf(pdf, index);
    if (slot == nullptr && pdf->thumbnails.count == kPrHtmlPdfThumbnails) {
        slot = &pdf->thumbnails.data[0];
        for (HtmlPdfThumbnail& thumbnail : pdf->thumbnails) {
            if (thumbnail.used < slot->used)
                slot = &thumbnail;
        }
    }
    if (slot == nullptr) {
        pdf->thumbnails.push(made);
    } else {
        replaced = slot->recording;
        *slot = made;
    }
    prMutexUnlock(&pdf->thumbnailLock);
    prDrawPictureRelease(replaced);
}

PR_ASSUME_NONNULL_END
