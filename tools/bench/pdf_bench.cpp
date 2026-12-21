// The PDF benchmark: measures what a long PDF costs to open, show, jump through, search and read as a reader reads it,
// through lib/pdf alone.
//
// ./dev.sh bench pdf-doc runs this harness. Each measure is a row: the first time that the work is done, as a reader
// waits for it, with the process's counters spent on it, and the memory that the process holds at its end
// (harnessMemory). The rows of a file, in order:
//   - open: the file read from a mapping of its bytes, and its document
//   - first page: the first page drawn into a draw list, after the open
//   - last page: the last page drawn, as a jump to the end draws it
//   - outline: the outline read whole, as a viewer that shows it reads it, and its item count
//   - scroll: every page drawn in order, as a scroll through the document draws each once, with the slowest page
//   - semantics: the semantic tree made, with its structure and none of its pages read, and its node count
//   - semantics copy: the tree appended to another, each page placed, as a viewer that shows the pages copies it
//   - text: every page's text read, in reading order, as a copy of the whole document or a search reads it
//   - search: a word looked for in every page's text, once the text is read
//   - semantics pages: every page of the tree read, after the text
//
// Usage: pdf_bench <file.pdf>... [--scroll <pages>] [--skip <measure>]...
//   --scroll draws only the first <pages> pages for the scroll, and --skip leaves out a measure by its first word.

#include "pr/blob.h"
#include "pr/compress_select.h"
#include "pr/draw_picture.h"
#include "pr/file.h"
#include "pr/font_select.h"
#include "pr/font_set.h"
#include "pr/image_select.h"
#include "pr/pdf_document.h"
#include "pr/pdf_draw.h"
#include "pr/pdf_file.h"
#include "pr/pdf_outline.h"
#include "pr/pdf_semantics.h"
#include "pr/pdf_text.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/semantic.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "tools/harness/harness.h"
#include "tools/harness/harness_files.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

using namespace harness;
using namespace pr;

namespace {

struct Bench {
    const char* file;
    const PrCompressCodecSet* compress;
    const PrImageCodecSet* images;
    PrFontSet* fonts;
    uint32_t scrollPages;
    RawArray<PrStringView> skipped;
};

// Writes the row of a measure: its name, after the file's, its cost, the memory at its end, and its own members, which
// `extra` appends after a comma.
template <typename Extra>
void writeRow(const Bench& bench, const char* name, const HarnessCounters& cost, Extra extra) {
    PrTextBuffer row{};
    prTextBufferAppend(&row, "{\"name\":");
    PrTextBuffer full{};
    prTextBufferAppend(&full, harnessFileName(bench.file));
    prTextBufferAppend(&full, " ");
    prTextBufferAppend(&full, PrStringView{name, strlen(name)});
    harnessWriteString(&row, prTextBufferView(&full));
    prTextBufferReset(&full);
    harnessAppendFormat(&row, ",\"time\":%.3f,\"memory\":%llu", cost.millis, (unsigned long long)harnessMemory());
    extra(&row);
    HarnessCounts counts{};
    harnessCountsAdd(&counts, "time", cost);
    harnessCountsWrite(&counts, &row);
    prTextBufferAppend(&row, "}");
    harnessWriteLine(prTextBufferView(&row));
    prTextBufferReset(&row);
}

void writeRow(const Bench& bench, const char* name, const HarnessCounters& cost) {
    writeRow(bench, name, cost, [](PrTextBuffer*) {});
}

bool skipped(const Bench& bench, const char* name) {
    PrStringView word{name, strlen(name)};
    size_t space = prStringFind(word, " ");
    if (space != word.size)
        word.size = space;
    for (PrStringView skip : bench.skipped) {
        if (skip == word)
            return true;
    }
    return false;
}

template <typename Run>
HarnessCounters spend(Run run) {
    HarnessCounters before = harnessCounters();
    run();
    return harnessSpent(before, harnessCounters());
}

// Records the page at `index` into a picture, which it releases.
void drawPage(const Bench& bench, const PrPdfDocument* document, uint32_t index) {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    PrPdfDrawOptions options = prPdfDrawOptionsDefault();
    options.codec = bench.images;
    prPdfPageDraw(document, index, &options, recorder);
    prDrawPictureRelease(prDrawRecorderFinish(recorder));
    prDrawRecorderDestroy(recorder);
}

// The document of a file, and the file.
struct Opened {
    PrPdfFile* file = nullptr;
    PrPdfDocument* document = nullptr;

    void reset() {
        prPdfDocumentDestroy(document);
        prPdfFileDestroy(file);
        document = nullptr;
        file = nullptr;
    }
};

bool open(const Bench& bench, const PrBlob* bytes, Opened* out) {
    PrPdfDocumentOptions documentOptions = prPdfDocumentOptionsDefault();
    documentOptions.fonts = bench.fonts;
    PrStatus status = prPdfFileCreate(bytes, bench.compress, nullptr, &out->file);
    if (status != PrStatus_Ok)
        return false;
    return prPdfDocumentCreate(out->file, &documentOptions, &out->document) == PrStatus_Ok;
}

int run(Bench& bench) {
    const PrBlob* bytes = prFileOpen(systemFiles(), PrStringView{bench.file, strlen(bench.file)});
    if (bytes == nullptr) {
        fprintf(stderr, "cannot read %s\n", bench.file);
        return 1;
    }
    Opened opened;
    bool ok = false;
    HarnessCounters cost = spend([&] { ok = open(bench, bytes, &opened); });
    if (!ok) {
        fprintf(stderr, "cannot open %s\n", bench.file);
        prBlobRelease(bytes);
        opened.reset();
        return 1;
    }
    uint32_t pages = prPdfDocumentPageCount(opened.document);
    writeRow(bench, "open", cost, [&](PrTextBuffer* row) {
        harnessAppendFormat(row, ",\"bytes\":%llu,\"pages\":%u", (unsigned long long)prBlobBytes(bytes).size, pages);
    });
    if (pages == 0) {
        opened.reset();
        prBlobRelease(bytes);
        return 0;
    }
    writeRow(bench, "first page", spend([&] { drawPage(bench, opened.document, 0); }));
    writeRow(bench, "last page", spend([&] { drawPage(bench, opened.document, pages - 1); }));
    uint32_t items = 0;
    cost = spend([&] { prPdfDocumentOutline(opened.document, &items); });
    writeRow(bench, "outline", cost, [&](PrTextBuffer* row) { harnessAppendFormat(row, ",\"items\":%u", items); });

    if (!skipped(bench, "scroll")) {
        uint32_t count = bench.scrollPages != 0 && bench.scrollPages < pages ? bench.scrollPages : pages;
        double slowest = 0;
        cost = spend([&] {
            for (uint32_t i = 0; i < count; ++i) {
                HarnessCounters page = spend([&] { drawPage(bench, opened.document, i); });
                slowest = page.millis > slowest ? page.millis : slowest;
            }
        });
        writeRow(bench, "scroll", cost, [&](PrTextBuffer* row) {
            harnessAppendFormat(row, ",\"pages\":%u,\"slowest\":%.3f", count, slowest);
        });
    }

    // The semantics are made before any page's text is read, as a reader of the tree asks for them, and their pages are
    // read after the text, which reads each page once for both.
    PrPdfText* text = prPdfTextCreate(opened.document, nullptr);
    PrPdfSemantics* semantics = nullptr;
    PrSemanticTree* tree = nullptr;
    if (!skipped(bench, "semantics")) {
        cost = spend([&] {
            semantics = prPdfSemanticsCreate(text);
            tree = prPdfSemanticsTree(semantics);
        });
        writeRow(bench, "semantics", cost, [&](PrTextBuffer* row) {
            harnessAppendFormat(row, ",\"nodes\":%u,\"tagged\":%s", prSemanticTreeNodeCount(tree),
                prPdfSemanticsTagged(semantics) ? "true" : "false");
        });
        PrSemanticTree* copy = prSemanticTreeCreate(nullptr);
        RawArray<PrSemanticPlacement> placements;
        for (uint32_t i = 0; i < pages; ++i)
            placements.push(PrSemanticPlacement{
                .offset = PrVec2{0, float(i) * 1000},
                .scale = 1,
                .clip = PrRect{0, 0, 1000, 1000},
            });
        cost = spend([&] {
            prSemanticTreeAppendTree(copy, kPrSemanticRoot, tree, placements.data, placements.count);
        });
        writeRow(bench, "semantics copy", cost, [&](PrTextBuffer* row) {
            harnessAppendFormat(row, ",\"nodes\":%u", prSemanticTreeNodeCount(copy));
        });
        placements.reset();
        prSemanticTreeDestroy(copy);
    }
    if (!skipped(bench, "text")) {
        RawArray<PrRawString> strings;
        uint64_t characters = 0;
        cost = spend([&] {
            for (uint32_t i = 0; i < pages; ++i) {
                strings.push(prPdfTextPageString(text, i));
                characters += prRawStringView(&strings.data[i]).size;
            }
        });
        writeRow(bench, "text", cost, [&](PrTextBuffer* row) {
            harnessAppendFormat(row, ",\"bytes\":%llu", (unsigned long long)characters);
        });
        uint32_t found = 0;
        cost = spend([&] {
            for (const PrRawString& string : strings) {
                PrStringView view = prRawStringView(&string);
                for (size_t at = prStringFind(view, "VkDevice"); at != view.size;
                        at = prStringFindFrom(view, "VkDevice", at + 1))
                    ++found;
            }
        });
        writeRow(bench, "search", cost, [&](PrTextBuffer* row) { harnessAppendFormat(row, ",\"found\":%u", found); });
        for (PrRawString& string : strings)
            prRawStringReset(&string);
        strings.reset();
    }
    if (semantics != nullptr) {
        cost = spend([&] {
            for (uint32_t page = 1; page <= prSemanticTreePageCount(tree); ++page)
                prSemanticTreeReadPage(tree, page);
        });
        writeRow(bench, "semantics pages", cost, [&](PrTextBuffer* row) {
            harnessAppendFormat(row, ",\"nodes\":%u", prSemanticTreeNodeCount(tree));
        });
    }
    prPdfSemanticsDestroy(semantics);
    prPdfTextDestroy(text);
    opened.reset();
    prBlobRelease(bytes);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    PrFontSet* fonts = prFontSetCreate(nullptr);
    prFontSetSetSystem(fonts, prFontSystemCreate(PrFontSystemBackend_Default, systemFiles()));
    prFontSetSetDefaultFamily(fonts, prFontFamilyFromName("Times"));
    Bench bench{.file = nullptr, .compress = compress, .images = images, .fonts = fonts, .scrollPages = 0, .skipped = {}};
    RawArray<const char*> files;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--scroll") == 0 && i + 1 < argc)
            bench.scrollPages = uint32_t(strtoul(argv[++i], nullptr, 10));
        else if (strcmp(argv[i], "--skip") == 0 && i + 1 < argc)
            bench.skipped.push(PrStringView{argv[i + 1], strlen(argv[i + 1])}), ++i;
        else
            files.push(argv[i]);
    }
    int status = 0;
    for (const char* file : files) {
        bench.file = file;
        status |= run(bench);
    }
    files.reset();
    bench.skipped.reset();
    prFontSetDestroy(fonts);
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
    return status;
}
