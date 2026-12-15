// Documents made by hand for the tests of lib/pdf's document layer, read through the codecs that the tests share.

#pragma once

#include "pr/arena.h"
#include "pr/base.h"
#include "pr/blob.h"
#include "pr/pdf.h"
#include "pr/pdf_document.h"
#include "pr/pdf_file.h"
#include "pr/string.h"

#include "pdf/tests/pdf_builder.h"
#include "tools/harness/harness_codecs.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace harness;

// An arena that starts empty and frees its pages when it goes out of scope.
struct ScopedArena : Arena {
    ScopedArena() : Arena() {}
    ~ScopedArena() { reset(); }
    ScopedArena(const ScopedArena&) = delete;
    ScopedArena& operator=(const ScopedArena&) = delete;
};

// A document read from text, with the diagnostics of reading and drawing it.
struct Loaded {
    PrPdfDiagnostics* diagnostics = prPdfDiagnosticsCreate();
    PrPdfFile* PR_NULLABLE file = nullptr;
    PrPdfDocument* PR_NULLABLE document = nullptr;

    explicit Loaded(PrStringView text, PrFontSet* PR_NULLABLE fonts = nullptr) {
        const PrBlob* blob = prBlobCopy(prStringBytes(text));
        PrPdfFileOptions options = prPdfFileOptionsDefault();
        options.diagnostics = diagnostics;
        if (prPdfFileCreate(blob, harnessCompress(), &options, &file) == PrStatus_Ok) {
            PrPdfDocumentOptions documentOptions = prPdfDocumentOptionsDefault();
            documentOptions.diagnostics = diagnostics;
            documentOptions.fonts = fonts;
            prPdfDocumentCreate(file, &documentOptions, &document);
        }
        prBlobRelease(blob);
    }
    ~Loaded() {
        prPdfDocumentDestroy(document);
        prPdfFileDestroy(file);
        prPdfDiagnosticsDestroy(diagnostics);
    }
    Loaded(const Loaded&) = delete;
    Loaded& operator=(const Loaded&) = delete;

    // The object `number` of the file.
    PrPdfValue object(uint32_t number) { return prPdfFileObject(file, PrPdfReference{number, 0}); }

    // The number of diagnostics of `kind`.
    uint32_t count(PrPdfDiagnosticKind kind) const {
        uint32_t found = 0;
        for (uint32_t i = 0; i < prPdfDiagnosticCount(diagnostics); ++i)
            found += prPdfDiagnostic(diagnostics, i).kind == kind;
        return found;
    }
};

// A file of one page, object 3, of `width` by `height` points, whose content is `content` and whose resources are
// `resources`. Objects from 5 up are the test's own, which `extra` writes.
template <typename Extra>
String onePage(PrStringView content, PrStringView resources, Extra extra, uint32_t width = 10, uint32_t height = 10) {
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.object(2, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    String page("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 ");
    page.append(decimal(width)).append(" ").append(decimal(height)).append("] /Contents 4 0 R /Resources ");
    page.append(resources).append(" >>");
    b.object(3, page);
    b.stream(4, "", content);
    extra(b);
    b.finish();
    return b.text;
}

// A file of one page whose content is `content` and whose resources are `resources`, with no objects of the test's own.
inline String onePage(PrStringView content, PrStringView resources = "<< >>") {
    return onePage(content, resources, [](Builder&) {});
}

// The entries of a simple font of every code from 32 to 126 a size wide, which no program draws.
constexpr PrStringView kFontEntries = "<< /Type /Font /Subtype /Type1 /BaseFont /Courier /Encoding /WinAnsiEncoding "
    "/FirstChar 32 /LastChar 126 /Widths [1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 "
    "1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 "
    "1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 "
    "1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 "
    "1000 1000 1000 1000 1000 1000 1000 1000 1000 1000]";

// The font of kFontEntries, with `entries` too.
inline String simpleFont(PrStringView entries = "") {
    String font(kFontEntries);
    font.append(" ").append(entries).append(" >>");
    return font;
}

// A file of pages 200 points square, each of whose content is one of `contents`, with /F the font that `font` gives the
// entries of, as object 5. Objects from 6 are the test's own, which `extra` writes, `catalog` adds entries to the
// catalog, and `pageEntries` to each page in turn.
template <typename Extra>
String textFile(Span<const PrStringView> contents, PrStringView font, Extra extra, PrStringView catalog = "",
        Span<const PrStringView> pageEntries = {}) {
    Builder b;
    String root("<< /Type /Catalog /Pages 2 0 R ");
    root.append(catalog).append(" >>");
    b.object(1, root);
    String kids("<< /Type /Pages /Kids [");
    for (uint32_t i = 0; i < contents.count(); ++i)
        kids.append(decimal(100 + 2 * i)).append(" 0 R ");
    kids.append("] /Count ").append(decimal(contents.count())).append(" >>");
    b.object(2, kids);
    b.object(5, font);
    extra(b);
    for (uint32_t i = 0; i < contents.count(); ++i) {
        String page("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Resources << /Font << /F 5 0 R >> >> "
            "/Contents ");
        page.append(decimal(101 + 2 * i)).append(" 0 R /StructParents ").append(decimal(i)).append(" ");
        if (i < pageEntries.count())
            page.append(pageEntries[i]);
        page.append(" >>");
        b.object(100 + 2 * i, page);
        b.stream(101 + 2 * i, "", contents[i]);
    }
    b.finish();
    return b.text;
}

// A file of one page 200 points square whose content is `content`, with the simple font as /F.
inline String textFile(PrStringView content) {
    return textFile(Span<const PrStringView>(&content, 1), simpleFont().view(), [](Builder&) {});
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
