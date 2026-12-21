// PDFs as sources (source_pdf.h), read and drawn by lib/pdf.

#include "tools/viewer/source_pdf.h"

#include "pr/compress_select.h"
#include "pr/file.h"
#include "pr/font_set.h"
#include "pr/hash.h"
#include "pr/image_select.h"
#include "pr/pdf.h"
#include "pr/pdf_document.h"
#include "pr/pdf_draw.h"
#include "pr/pdf_file.h"
#include "pr/pdf_semantics.h"
#include "pr/pdf_text.h"
#include "pr/pdf_writer.h"
#include "pr/status.h"

#include "tools/harness/harness_files.h"
#include "tools/suite/suite_render.h"
#include "tools/viewer/documents.h"
#include "tools/viewer/zoom.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace viewer {

using namespace harness;

namespace fs = std::filesystem;

// The document and what it is read and drawn with, its pages' boxes in the stack and the stack's extent, the picture of
// each page that the last draw showed, or null for a page that it did not, which a draw finds without visiting the
// pages that do not show, and the viewport's scroll offset and the extent that it was last drawn at. The scroll offset
// and the extent have a lock of their own, so that the viewer's thread scrolls the viewport without waiting for a draw
// that records pages.
struct PdfSource {
    std::string path;
    PrCompressCodecSet* PR_NULLABLE compress = nullptr;
    PrImageCodecSet* PR_NULLABLE images = nullptr;
    PrFontSet* PR_NULLABLE fonts = nullptr;
    PrTextureCache* PR_NULLABLE textures = nullptr;
    PrPdfIntent intent = PrPdfIntent_Display;

    // What the file, the document and the draws of its pages recovered from, since it was last reported.
    PrPdfDiagnostics* diagnostics = prPdfDiagnosticsCreate();

    PrPdfFile* PR_NULLABLE file = nullptr;
    PrPdfDocument* PR_NULLABLE document = nullptr;

    // The document's text and semantics, made as the semantics are first asked for.
    PrPdfText* PR_NULLABLE text = nullptr;
    PrPdfSemantics* PR_NULLABLE semantics = nullptr;

    std::vector<PrRect> boxes;
    PrVec2 size{0, 0};
    std::vector<const PrDrawPicture*> pages;
    std::vector<uint32_t> recorded;     // the pages whose lists `pages` holds
    std::vector<bool> reported;         // by page: true once its diagnostics have been reported
    mutable std::mutex scrolling;       // guards `scroll` and `port`
    PrVec2 scroll{0, 0};
    PrVec2 port{0, 0};

    PdfSource() = default;
    PdfSource(const PdfSource&) = delete;
    PdfSource& operator=(const PdfSource&) = delete;
    ~PdfSource() {
        for (const PrDrawPicture* page : pages)
            prDrawPictureRelease(page);
        prPdfSemanticsDestroy(semantics);
        prPdfTextDestroy(text);
        prPdfDocumentDestroy(document);
        prPdfFileDestroy(file);
        prPdfDiagnosticsDestroy(diagnostics);
        prFontSetDestroy(fonts);
        prImageCodecSetDestroy(images);
        prCompressCodecSetDestroy(compress);
    }
};

namespace {

constexpr const char* kThirdParty = PR_THIRD_PARTY_DIR;

// Writes the diagnostics gathered since the last report to stderr, each under the file's path and `where`, and empties
// the list.
void report(PdfSource& pdf, const std::string& where) {
    for (uint32_t i = 0; i < prPdfDiagnosticCount(pdf.diagnostics); ++i) {
        PrPdfDiagnostic d = prPdfDiagnostic(pdf.diagnostics, i);
        PrStringView kind = prPdfDiagnosticKindName(d.kind);
        std::string at;
        if (d.object.number != kPrPdfObjectNone)
            at += " (object " + std::to_string(d.object.number) + " " + std::to_string(d.object.generation) + ")";
        if (d.offset != kPrPdfOffsetNone)
            at += " (offset " + std::to_string(d.offset) + ")";
        std::fprintf(stderr, "%s%s: %.*s: %.*s%s\n", pdf.path.c_str(), where.c_str(), int(kind.size), kind.data,
            int(d.detail.size), d.detail.data, at.c_str());
    }
    prPdfDiagnosticsClear(pdf.diagnostics);
}

// Records page `index` into a picture of its own, in CSS pixels from its top left: white paper, and the page over it.
const PrDrawPicture* record(PdfSource& pdf, uint32_t index) {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    PrRect box = pdf.boxes[index];
    prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, prRectWidth(box), prRectHeight(box)}),
        {.color = prColor16FromColor(PrColor{1, 1, 1, 1})});
    const double scale = double(kCssPxPerPoint);
    prDrawPushTransform(recorder, PrDrawTransform{.affine = PrDAffine2{scale, 0, 0, scale, 0, 0}});
    PrPdfDrawOptions options = prPdfDrawOptionsDefault();
    options.codec = pdf.images;
    options.textures = pdf.textures;
    options.diagnostics = pdf.diagnostics;
    options.intent = pdf.intent;
    prPdfPageDraw(pdf.document, index, &options, recorder);
    prDrawPop(recorder);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    prDrawRecorderDestroy(recorder);
    if (!pdf.reported[index])
        report(pdf, ": page " + std::to_string(index + 1));
    else
        prPdfDiagnosticsClear(pdf.diagnostics);
    pdf.reported[index] = true;
    return picture;
}

// Appends `written` to the std::string `context`.
void appendWritten(void* PR_NULLABLE context, PrByteView written) {
    static_cast<std::string*>(context)->append(reinterpret_cast<const char*>(written.data), written.size);
}

// Returns where the stack's top left shows in a viewport of `port` scrolled to `scroll`.
PrVec2 stackOrigin(const PdfSource& pdf, PrVec2 port, PrVec2 scroll) {
    return PrVec2{std::max(0.0f, (port.x - pdf.size.x) / 2) - scroll.x, -scroll.y};
}

// Returns the scroll offset clamped to what a viewport of `port` shows of the stack.
PrVec2 clamped(const PdfSource& pdf, PrVec2 offset, PrVec2 port) {
    return PrVec2{clampScroll(offset.x, pdf.size.x, port.x), clampScroll(offset.y, pdf.size.y, port.y)};
}

// Returns where the stack's top left showed in the viewport of the last draw, and that viewport's extent.
PrVec2 shownOrigin(const PdfSource& pdf, PrVec2* port) {
    std::lock_guard<std::mutex> lock(pdf.scrolling);
    *port = pdf.port;
    return stackOrigin(pdf, pdf.port, pdf.scroll);
}

// Returns why a PDF did not open, from the status of opening it and what its diagnostics say.
std::string openFailure(const PdfSource& pdf, PrStatus status) {
    for (uint32_t i = 0; i < prPdfDiagnosticCount(pdf.diagnostics); ++i) {
        PrPdfDiagnostic d = prPdfDiagnostic(pdf.diagnostics, i);
        if (d.kind == PrPdfDiagnosticKind_PasswordRequired || d.kind == PrPdfDiagnosticKind_EncryptionUnsupported ||
                d.kind == PrPdfDiagnosticKind_EncryptionDamaged) {
            std::string detail(d.detail.data, d.detail.size);
            if (!detail.empty())
                detail[0] = char(std::toupper(static_cast<unsigned char>(detail[0])));
            return detail + ".";
        }
    }
    if (status == PrStatus_InvalidData && pdf.file == nullptr)
        return "Not a PDF: it has neither a header nor an object.";
    PrStringView name = prStatusName(status);
    return "Not read as a PDF: " + std::string(name.data, name.size) + ".";
}

} // namespace

std::shared_ptr<PdfSource> loadPdf(const fs::path& path, const std::string& password, PrPdfIntent intent,
        const fs::path& settings, PrFontHinting hinting, PrFontHinter* PR_NULLABLE hinter,
        PrTextureCache* PR_NULLABLE textures, LoadFailure* failure) {
    std::shared_ptr<PdfSource> pdf = std::make_shared<PdfSource>();
    pdf->path = path.string();
    pdf->intent = intent;
    pdf->textures = textures;
    pdf->compress = prCompressCodecSetCreateDefault();
    pdf->images = prImageCodecSetCreateDefault(pdf->compress);
    // The fonts that the document names and does not embed are substituted from the viewer's, and from its suite's.
    pdf->fonts = prFontSetCreate(nullptr);
    installViewerFonts(pdf->fonts);
    if (!settings.empty())
        suite::suiteRenderReadFonts(pdf->fonts, settings.string(), fs::path(kThirdParty).parent_path().string());
    prFontSetSetHinting(pdf->fonts, hinting, hinter);

    const PrBlob* bytes = prFileOpen(systemFiles(), pdf->path);
    if (bytes == nullptr) {
        *failure = LoadFailure{PrStatus_Io, "The file cannot be read."};
        return nullptr;
    }
    PrPdfFileOptions fileOptions = prPdfFileOptionsDefault();
    fileOptions.diagnostics = pdf->diagnostics;
    if (!password.empty())
        fileOptions.password = password;
    PrStatus status = prPdfFileCreate(bytes, pdf->compress, &fileOptions, &pdf->file);
    prBlobRelease(bytes);
    PrPdfDocumentOptions documentOptions = prPdfDocumentOptionsDefault();
    documentOptions.diagnostics = pdf->diagnostics;
    documentOptions.fonts = pdf->fonts;
    if (status == PrStatus_Ok)
        status = prPdfDocumentCreate(pdf->file, &documentOptions, &pdf->document);
    if (status != PrStatus_Ok) {
        *failure = LoadFailure{status, openFailure(*pdf, status)};
        report(*pdf, "");
        return nullptr;
    }
    report(*pdf, "");

    // A page shows as a reader displays it: its crop box, rotated, which is its media box unless the document crops it
    // (ISO 32000-2, 14.11.2). A sheet with bleed and printer's marks shows whole, as the engine's paged view shows its
    // own sheets. The pages go down the stack, the gap apart, each centered across the widest.
    uint32_t count = prPdfDocumentPageCount(pdf->document);
    std::vector<PrVec2> extents;
    for (uint32_t i = 0; i < count; ++i) {
        PrPdfPage page = prPdfDocumentPage(pdf->document, i);
        PrVec2 points = prPdfPageExtent(&page);
        extents.push_back(PrVec2{points.x * kCssPxPerPoint, points.y * kCssPxPerPoint});
        pdf->size.x = std::max(pdf->size.x, extents.back().x);
    }
    for (PrVec2 extent : extents) {
        float left = (pdf->size.x - extent.x) / 2;
        float top = pdf->boxes.empty() ? 0 : pdf->boxes.back().bottom + kPageGap;
        pdf->boxes.push_back(PrRect{left, top, left + extent.x, top + extent.y});
        pdf->size.y = top + extent.y;
    }
    pdf->pages.assign(count, nullptr);
    pdf->reported.assign(count, false);
    return pdf;
}

void drawPdf(PdfSource& pdf, PrDrawRecorder* recorder, float width, float height) {
    // A taller or wider viewport may scroll the stack back.
    PrVec2 at;
    {
        std::lock_guard<std::mutex> lock(pdf.scrolling);
        pdf.port = PrVec2{width, height};
        pdf.scroll = clamped(pdf, pdf.scroll, pdf.port);
        at = stackOrigin(pdf, pdf.port, pdf.scroll);
    }
    // The pages go down the stack, so those that show are a run of them, from the first whose bottom is below the top.
    auto shows = [&](uint32_t i) {
        PrRect box = pdf.boxes[i];
        return box.bottom + at.y > 0 && box.top + at.y < height && box.right + at.x > 0 && box.left + at.x < width;
    };
    uint32_t count = uint32_t(pdf.boxes.size());
    uint32_t first = uint32_t(std::partition_point(pdf.boxes.begin(), pdf.boxes.end(), [&](const PrRect& box) {
        return box.bottom + at.y <= 0;
    }) - pdf.boxes.begin());
    // A page that no longer shows is forgotten.
    std::vector<uint32_t> recorded;
    for (uint32_t i : pdf.recorded) {
        if (shows(i))
            recorded.push_back(i);
        else {
            prDrawPictureRelease(pdf.pages[i]);
            pdf.pages[i] = nullptr;
        }
    }
    for (uint32_t i = first; i < count && pdf.boxes[i].top + at.y < height; ++i) {
        if (!shows(i))
            continue;
        // A page that awaits an image is recorded again, and draws it once it arrives.
        if (pdf.pages[i] != nullptr && prDrawPictureAwaitedCount(pdf.pages[i]) > 0) {
            prDrawPictureRelease(pdf.pages[i]);
            pdf.pages[i] = nullptr;
        }
        if (pdf.pages[i] == nullptr) {
            pdf.pages[i] = record(pdf, i);
            if (std::find(recorded.begin(), recorded.end(), i) == recorded.end())
                recorded.push_back(i);
        }
        PrRect box = pdf.boxes[i];
        prDrawEmbed(recorder, pdf.pages[i], PrDVec2{double(box.left + at.x), double(box.top + at.y)});
    }
    pdf.recorded = std::move(recorded);
}

PrVec2 pdfScroll(const PdfSource& pdf) {
    std::lock_guard<std::mutex> lock(pdf.scrolling);
    return pdf.scroll;
}

void pdfScrollTo(PdfSource& pdf, PrVec2 offset) {
    std::lock_guard<std::mutex> lock(pdf.scrolling);
    pdf.scroll = clamped(pdf, offset, pdf.port);
}

float pdfContentWidth(const PdfSource& pdf) {
    std::lock_guard<std::mutex> lock(pdf.scrolling);
    return std::max(pdf.size.x, pdf.port.x);
}

const PrSemanticTree* pdfSemantics(PdfSource& pdf, std::vector<PrSemanticPlacement>* placements) {
    if (pdf.semantics == nullptr) {
        pdf.text = prPdfTextCreate(pdf.document, pdf.diagnostics);
        pdf.semantics = prPdfSemanticsCreate(pdf.text);
    }
    PrSemanticTree* tree = prPdfSemanticsTree(pdf.semantics);
    PrVec2 extent;
    PrVec2 at = shownOrigin(pdf, &extent);
    PrRect port{0, 0, extent.x, extent.y};
    placements->clear();
    placements->reserve(pdf.boxes.size());
    for (uint32_t i = 0; i < uint32_t(pdf.boxes.size()); ++i) {
        PrRect box = pdf.boxes[i];
        PrRect shown = prRectIntersect(PrRect{box.left + at.x, box.top + at.y, box.right + at.x, box.bottom + at.y}, port);
        if (!prRectIsEmpty(shown))
            prSemanticTreeReadPage(tree, i + 1);
        placements->push_back(PrSemanticPlacement{
            .offset = PrVec2{box.left + at.x, box.top + at.y},
            .scale = kCssPxPerPoint,
            .clip = prRectIsEmpty(shown) ? PrRect{} : shown,
        });
    }
    return tree;
}

std::vector<std::pair<fs::path, PrVec2>> pdfPageFiles(const fs::path& path, const std::string& password) {
    // A version of the file is its path, its size and when it was written, and the password that opens it.
    std::error_code error;
    uintmax_t size = fs::file_size(path, error);
    long long written = static_cast<long long>(fs::last_write_time(path, error).time_since_epoch().count());
    std::string version = fs::absolute(path).string() + "\n" + std::to_string(size) + "\n" + std::to_string(written) +
        "\n" + password;
    static std::mutex mutex;
    static std::map<std::string, std::vector<std::pair<fs::path, PrVec2>>> split;
    std::lock_guard<std::mutex> lock(mutex);
    std::map<std::string, std::vector<std::pair<fs::path, PrVec2>>>::const_iterator found = split.find(version);
    if (found != split.end())
        return found->second;

    std::vector<std::pair<fs::path, PrVec2>> pages;
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrPdfFile* file = nullptr;
    PrPdfDocument* document = nullptr;
    const PrBlob* bytes = prFileOpen(systemFiles(), path.string());
    PrPdfFileOptions options = prPdfFileOptionsDefault();
    if (!password.empty())
        options.password = password;
    if (bytes != nullptr && prPdfFileCreate(bytes, compress, &options, &file) == PrStatus_Ok)
        prPdfDocumentCreate(file, nullptr, &document);
    prBlobRelease(bytes);
    if (document != nullptr) {
        char name[24];
        std::snprintf(name, sizeof(name), "%016llx", static_cast<unsigned long long>(prHashBytes(version.data(),
            version.size(), 0)));
        fs::path directory = viewerCache() / "pdf pages" / name;
        fs::create_directories(directory, error);
        for (uint32_t i = 0; i < prPdfDocumentPageCount(document); ++i) {
            PrPdfPage page = prPdfDocumentPage(document, i);
            PrVec2 points = prPdfPageExtent(&page);
            fs::path out = directory / (std::to_string(i + 1) + ".pdf");
            if (!fs::exists(out, error)) {
                std::string text;
                PrPdfWriter* writer = prPdfWriterCreate(appendWritten, &text, nullptr);
                prPdfDocumentWritePages(document, &i, 1, writer);
                prPdfWriterDestroy(writer);
                // The file appears whole, or not at all, to a viewer that reads it while this one writes it.
                fs::path partial = out;
                partial += ".partial";
                std::ofstream(partial, std::ios::binary) << text;
                fs::rename(partial, out, error);
            }
            pages.emplace_back(out, PrVec2{points.x * kCssPxPerPoint, points.y * kCssPxPerPoint});
        }
    }
    prPdfDocumentDestroy(document);
    prPdfFileDestroy(file);
    prCompressCodecSetDestroy(compress);
    split.emplace(version, pages);
    return pages;
}

uint32_t pdfPageCount(const PdfSource& pdf) {
    return uint32_t(pdf.boxes.size());
}

const PrDrawPicture* pdfRecordPage(PdfSource& pdf, uint32_t index, PrVec2* extent) {
    PrRect box = pdf.boxes[index];
    *extent = PrVec2{prRectWidth(box), prRectHeight(box)};
    return record(pdf, index);
}

} // namespace viewer
