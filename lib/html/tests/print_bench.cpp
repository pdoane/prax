// The cost of printing a long document: its pagination, the paint of its pages, and the documents that lib/draw's
// writers make of them.
//
// ./dev.sh bench print runs this and prints its rows. The document is generated: sections of prose under headings, with
// links, emphasis, lists and tables, which the paint marks and the structure tags, so that a writer's text, structure
// and compression each take part. The PDF is written with a codec and without one, which separates its compression from
// the rest of its writing, and with a codec and a pool of threads, as a host that owns a pool writes it.
//
// Usage: print_bench [--sections N] [case]
//
// --sections sets how many sections the document holds; 40 by default, about 60 pages. If a case is named, only that
// case runs, repeatedly, for five minutes (harnessRepeat). This is for attaching a profiler.

#include "pr/array.h"
#include "pr/assert.h"
#include "pr/blob_ref.h"
#include "pr/compress.h"
#include "pr/compress_select.h"
#include "pr/count_of.h"
#include "pr/draw_writer_select.h"
#include "pr/file.h"
#include "pr/html.h"
#include "pr/html_page.h"
#include "pr/html_semantics.h"
#include "pr/html_view.h"
#include "pr/integer.h"
#include "pr/layout_page.h"
#include "pr/print.h"
#include "pr/semantic.h"
#include "pr/string_ops.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/text_buffer.h"
#include "pr/text_builtin.h"
#include "pr/thread.h"

#include "tools/harness/harness.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_files.h"

using namespace harness;
using namespace pr_impl;

namespace {

// The number of sections in the document by default.
constexpr uint32_t kDefaultSections = 40;

// The document's rules: an A4 page with a 2cm margin, and 11pt serif prose.
constexpr char kRules[] = "@page { size: A4; margin: 2cm } body { font: 11pt/1.4 serif; margin: 0 } "
    "h2 { font-size: 14pt } table { border-collapse: collapse } td, th { border: 1px solid; padding: 2px 4px }";

// The words that the prose is made of.
constexpr const char* kWords[] = {
    "the", "of", "and", "a", "to", "in", "is", "that", "for", "it", "as", "was", "with", "be", "by", "on", "not",
    "this", "are", "or", "from", "at", "which", "but", "have", "an", "they", "you", "were", "there", "been", "one",
    "all", "we", "their", "has", "would", "when", "if", "so", "no", "what", "up", "out", "more", "said", "them", "some",
    "could", "into", "other", "then", "two", "time", "these", "may", "like", "only", "over", "new", "very", "about",
    "than", "also", "any", "first", "after", "back", "most", "our", "where", "document", "printed", "paragraph",
};

// A generator of the same words on every run.
struct Words {
    uint32_t state = 12345;

    const char* next() {
        state = state * 1103515245u + 12345u;
        return kWords[(state >> 16) % countOf(kWords)];
    }
};

// Appends a paragraph of `count` words, a few of them in links and emphasis.
void paragraph(PrTextBuffer* out, Words& words, uint32_t count) {
    prTextBufferAppend(out, "<p>");
    for (uint32_t i = 0; i < count; ++i) {
        if (i != 0)
            prTextBufferAppend(out, " ");
        const char* word = words.next();
        if (i % 37 == 11) {
            prTextBufferAppend(out, "<a href=\"#s1\">");
            prTextBufferAppend(out, word);
            prTextBufferAppend(out, "</a>");
        } else if (i % 29 == 7) {
            prTextBufferAppend(out, "<em>");
            prTextBufferAppend(out, word);
            prTextBufferAppend(out, "</em>");
        } else {
            prTextBufferAppend(out, word);
        }
    }
    prTextBufferAppend(out, ".</p>");
}

// A whole document of `sections` sections.
void document(PrTextBuffer* out, uint32_t sections) {
    Words words;
    char digits[16];
    prTextBufferAppend(out, "<!doctype html><html lang=en><head><title>Printed</title><style>");
    prTextBufferAppend(out, kRules);
    prTextBufferAppend(out, "</style></head><body>");
    for (uint32_t s = 0; s < sections; ++s) {
        PrStringView number = formatToBuffer(Span(digits), "{}", s + 1);
        prTextBufferAppend(out, "<h2 id=\"s");
        prTextBufferAppend(out, number);
        prTextBufferAppend(out, "\">Section ");
        prTextBufferAppend(out, number);
        prTextBufferAppend(out, "</h2>");
        for (uint32_t p = 0; p < 8; ++p)
            paragraph(out, words, 60 + (p * 23) % 80);
        prTextBufferAppend(out, "<ul>");
        for (uint32_t i = 0; i < 4; ++i) {
            prTextBufferAppend(out, "<li>");
            for (uint32_t w = 0; w < 8; ++w) {
                prTextBufferAppend(out, words.next());
                prTextBufferAppend(out, " ");
            }
            prTextBufferAppend(out, "</li>");
        }
        prTextBufferAppend(out, "</ul><table><tr><th>Name</th><th>Value</th><th>Notes</th></tr>");
        for (uint32_t r = 0; r < 5; ++r) {
            prTextBufferAppend(out, "<tr>");
            for (uint32_t c = 0; c < 3; ++c) {
                prTextBufferAppend(out, "<td>");
                prTextBufferAppend(out, words.next());
                prTextBufferAppend(out, " ");
                prTextBufferAppend(out, words.next());
                prTextBufferAppend(out, "</td>");
            }
            prTextBufferAppend(out, "</tr>");
        }
        prTextBufferAppend(out, "</table>");
    }
    prTextBufferAppend(out, "</body></html>");
}

// Creates the set of the checkout's Tinos font, a shaper, and the default text font over the set, and returns the font.
PrTextFont* makeFont(PrFontSet** fonts, PrTextShaper** shaper) {
    *fonts = prFontSetCreate(nullptr);
    PrTextBuffer path = {};
    prTextBufferAppend(&path, PR_FONTS_DIR "/Tinos.ttf");
    const PrFont* font = nullptr;
    BlobRef opened = BlobRef::adopt(prFileOpen(systemFiles(), prTextBufferView(&path)));
    if (opened && prFontCreate(opened, 0, nullptr, &font) == PrStatus_Ok) {
        PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
        prFontSetAdd(*fonts, &descriptor, font);
        prFontRelease(font);
        prFontSetSetGeneric(*fonts, prFontGenericFromName("serif"), "Tinos");
    }
    prTextBufferReset(&path);
    prFontSetSetDefaultFamily(*fonts, prFontFamilyGeneric(PrFontGeneric_Serif));
    *shaper = prTextBuiltinCreate();
    PrTextFontDesc defaultFontDesc{.set = *fonts, .style = prFontStyleDefault()};
    return prTextFontCreate(&defaultFontDesc);
}

// The number at the start of `text`, as the bench's options give it, or zero if it starts with no digit.
uint32_t parseCount(PrStringView text) {
    uint64_t value = 0;
    prU64ParsePrefix(text.data, text.size, &value, 10);
    return value > UINT32_MAX ? UINT32_MAX : uint32_t(value);
}

// The printed document: its pages' pictures and sheets, and its structure.
struct Printed {
    PrHtmlPage* page;
    PrHtmlView* view;
    PrSemanticTree* structure;
    Array<const PrDrawPicture*> pictures;
    Array<PrDrawWriterPage> pages;
};

// Releases the pictures of the printed pages.
void release(Printed* printed) {
    for (const PrDrawPicture* picture : printed->pictures)
        prDrawPictureRelease(picture);
    printed->pictures.clear();
    printed->pages.clear();
}

// Paints every page of the paged view into `printed`, marking its content, and appends the document's structure.
void paint(Printed* printed) {
    release(printed);
    prSemanticTreeDestroy(printed->structure);
    printed->structure = prSemanticTreeCreate(nullptr);
    uint32_t count = prHtmlViewPageCount(printed->view);
    prHtmlViewSetMarking(printed->view, PrLayoutMarking_Content);
    PrLayoutPlayer* player = prLayoutPlayerCreate();
    for (uint32_t i = 0; i < count; ++i) {
        PrDrawPlay play = prHtmlViewPaintPage(printed->view, i, player);
        prDrawPictureRetain(play.picture);
        printed->pictures.push(play.picture);
        PrLayoutPage page = prHtmlViewPage(printed->view, i);
        PrLayoutPageSheet sheet = prLayoutPageBoxSheet(&page.box);
        printed->pages.push(PrDrawWriterPage{
            .play = play,
            .extent = prLayoutVecToPx(sheet.extent),
            .bleed = prLayoutRectToPx(sheet.bleed),
            .trim = prLayoutRectToPx(sheet.trim),
        });
    }
    prLayoutPlayerDestroy(player);
    prHtmlViewSetMarking(printed->view, PrLayoutMarking_None);
    prHtmlSemanticsAppend(printed->page, printed->structure, kPrSemanticRoot, 0);
}

// Writes the printed document with the writer `backend`, compressed by `codec` if it is not null, on the threads of
// `tasks` if it is not null, and returns the number of bytes that it wrote.
uint64_t write(const Printed* printed, PrDrawWriterBackend backend, PrCompressCodecSet* PR_NULLABLE codec,
        PrTaskPool* PR_NULLABLE tasks = nullptr) {
    PrDrawWriterOptions options = prDrawWriterOptionsDefault();
    options.compress = codec;
    options.tasks = tasks;
    PrDrawWriter* writer = nullptr;
    if (prDrawWriterCreateBackend(backend, &options, &writer) != PrStatus_Ok)
        return 0;
    uint64_t written = 0;
    PrDrawWriterDocumentDesc desc{
        .write =
            [](void* PR_NULLABLE context, uint32_t, PrByteView data) { *static_cast<uint64_t*>(context) += data.size; },
        .context = &written,
        .semantics = printed->structure,
        .title = "Printed",
        .language = "en",
    };
    prDrawWriterWrite(writer, &desc, printed->pages.data(), printed->pages.count());
    prDrawWriterDestroy(writer);
    return written;
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    uint32_t sections = kDefaultSections;
    if (argc >= 3 && PrStringView(argv[1]) == "--sections") {
        sections = parseCount(argv[2]);
        argc -= 2;
        argv += 2;
    }
    if (argc > 2 || sections == 0) {
        printError("usage: print_bench [--sections N] [case], with N at least 1\n");
        return 2;
    }
    PrFontSet* fonts = nullptr;
    PrTextShaper* shaper = nullptr;
    PrTextFont* font = makeFont(&fonts, &shaper);
    PrTextBuffer source = {};
    document(&source, sections);
    PrHtmlHost host = prHtmlHostDefault(systemClock());
    host.font = font;
    host.shaper = shaper;
    Printed printed{.structure = nullptr};
    printed.page = prHtmlPageCreate(&host);
    prHtmlPageLoad(printed.page, prTextBufferView(&source), "about:blank", nullptr);
    PrHtmlViewDesc viewDesc{.page = printed.page};
    printed.view = prHtmlViewCreate(&viewDesc);
    PrLayoutPageBox initial = prLayoutPageBoxDefault();
    prHtmlViewSetPaged(printed.view, &initial, 0);
    paint(&printed);
    PrCompressCodecSet* codec = prCompressCodecSetCreateDefault();
    // A pool of a thread for each core but the one that writes, as a host makes.
    uint32_t cores = prThreadHardwareCount();
    static PrTaskPool* tasks = nullptr;
    tasks = cores > 1 ? prTaskPoolCreate(PrTaskPoolBackend_Default, cores - 1) : nullptr;

    struct Case {
        const char* name;
        void (*run)(Printed* printed, PrCompressCodecSet* codec);
    };
    static const Case kCases[] = {
        {
            "print paginate",
            [](Printed* p, PrCompressCodecSet*) {
                PrLayoutPageBox box = prLayoutPageBoxDefault();
                prHtmlViewSetPaged(p->view, nullptr, 0);
                prHtmlViewSetPaged(p->view, &box, 0);
                prHtmlViewPageCount(p->view);
            },
        },
        {"print paint", [](Printed* p, PrCompressCodecSet*) { paint(p); }},
        {"pdf write", [](Printed* p, PrCompressCodecSet* c) { write(p, PrDrawWriterBackend_Pdf, c); }},
        {"pdf write pooled", [](Printed* p, PrCompressCodecSet* c) { write(p, PrDrawWriterBackend_Pdf, c, tasks); }},
        {
            "pdf write uncompressed",
            [](Printed* p, PrCompressCodecSet*) { write(p, PrDrawWriterBackend_Pdf, nullptr); },
        },
        {"svg write", [](Printed* p, PrCompressCodecSet*) { write(p, PrDrawWriterBackend_Svg, nullptr); }},
    };

    PrStringView only = argc == 2 ? argv[1] : PrStringView{};
    bool first = true;
    // The cases' rows go through the C library's buffered output, so the opening bracket is written before any of them,
    // and the closing one after them through the same buffer.
    print("[");
    for (const Case& c : kCases) {
        if (only.data != nullptr) {
            if (only != c.name)
                continue;
            harnessRepeat([&] { c.run(&printed, codec); });
        }
        HarnessCounters cost = harnessMeasure([&] { c.run(&printed, codec); });
        harnessWriteCase(first, c.name, cost);
        first = false;
    }
    harnessWriteLine("\n]");
    printError("print_bench: {} pages, {} bytes of PDF\n", printed.pages.count(),
        write(&printed, PrDrawWriterBackend_Pdf, codec));

    release(&printed);
    prSemanticTreeDestroy(printed.structure);
    prCompressCodecSetDestroy(codec);
    prTaskPoolDestroy(tasks);
    prHtmlViewDestroy(printed.view);
    prHtmlPageDestroy(printed.page);
    prTextFontRelease(font);
    prTextShaperDestroy(shaper);
    prFontSetDestroy(fonts);
    prTextBufferReset(&source);
    return 0;
}
