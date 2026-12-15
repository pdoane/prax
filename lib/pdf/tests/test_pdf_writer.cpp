#include "pr/blob.h"
#include "pr/compress.h"
#include "pr/compress_deflate.h"
#include "pr/pdf.h"
#include "pr/pdf_file.h"
#include "pr/pdf_writer.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/task_builtin.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

using namespace pr;

struct Compress {
    PrCompressCodecSet* set;

    Compress() {
        PrCompressCodec* deflate = prCompressDeflateCreate();
        set = prCompressCodecSetCreate(&deflate, 1);
    }
    ~Compress() { prCompressCodecSetDestroy(set); }
};

void appendBytes(void* PR_NULLABLE context, PrByteView bytes) {
    static_cast<Array<uint8_t>*>(context)->append(bytes.data, uint32_t(bytes.size));
}

// The data of a stream: text that repeats, so that it compresses.
String streamData(uint32_t seed, uint32_t lines) {
    String data;
    for (uint32_t i = 0; i < lines; ++i) {
        char line[] = "0 0 m 100 100 l S % line 0\n";
        line[sizeof(line) - 3] = char('0' + (seed + i) % 10);
        data.append(line);
    }
    return data;
}

// A small document: a catalog, a page tree of `pages` pages, and a content stream of each page.
struct Document {
    PrPdfReference catalog;
    PrPdfReference tree;
    Array<PrPdfReference> pages;
    Array<PrPdfReference> contents;
    Array<String> data;
};

// Writes `document` with `options`, and returns the file's bytes.
Array<uint8_t> write(Document& document, uint32_t pages, const PrPdfWriterOptions& options) {
    Array<uint8_t> bytes;
    PrPdfWriter* writer = prPdfWriterCreate(appendBytes, &bytes, &options);
    document.catalog = prPdfWriterReserve(writer);
    document.tree = prPdfWriterReserve(writer);
    Array<PrPdfValue> kids;
    for (uint32_t i = 0; i < pages; ++i) {
        document.pages.push(prPdfWriterReserve(writer));
        document.contents.push(prPdfWriterReserve(writer));
        kids.push(prPdfValueFromReference(document.pages[i]));
    }
    // A reserved object that is never written is free.
    prPdfWriterReserve(writer);
    for (uint32_t i = 0; i < pages; ++i) {
        PrPdfValue box[] = {
            prPdfValueFromInteger(0), prPdfValueFromInteger(0), prPdfValueFromReal(612.5),
            prPdfValueFromInteger(792),
        };
        PrPdfEntry entries[] = {
            {"Type", prPdfValueFromName("Page")},
            {"Parent", prPdfValueFromReference(document.tree)},
            {"MediaBox", prPdfValueFromArray(box, 4)},
            {"Contents", prPdfValueFromReference(document.contents[i])},
        };
        PrPdfValue page = prPdfValueFromEntries(entries, 4);
        prPdfWriterWriteObject(writer, document.pages[i], &page);
        document.data.push(streamData(i, i % 3 == 0 ? 1 : 200));
        PrPdfEntry streamEntries[] = {{"Length", prPdfValueFromInteger(9999)}};
        PrPdfValue dictionary = prPdfValueFromEntries(streamEntries, 1);
        prPdfWriterWriteStream(writer, document.contents[i], &dictionary, prStringBytes(document.data[i].view()));
    }
    PrPdfEntry treeEntries[] = {
        {"Type", prPdfValueFromName("Pages")},
        {"Kids", prPdfValueFromArray(kids.data(), kids.count())},
        {"Count", prPdfValueFromInteger(pages)},
    };
    PrPdfValue tree = prPdfValueFromEntries(treeEntries, 3);
    prPdfWriterWriteObject(writer, document.tree, &tree);
    PrPdfEntry catalogEntries[] = {
        {"Type", prPdfValueFromName("Catalog")},
        {"Pages", prPdfValueFromReference(document.tree)},
        {"Title", prPdfValueFromString(prStringBytes("A (title)"))},
    };
    PrPdfValue catalog = prPdfValueFromEntries(catalogEntries, 3);
    prPdfWriterWriteObject(writer, document.catalog, &catalog);
    PrPdfEntry trailerEntries[] = {{"Root", prPdfValueFromReference(document.catalog)}};
    PrPdfValue trailer = prPdfValueFromEntries(trailerEntries, 1);
    prPdfWriterFinish(writer, &trailer);
    CHECK(prPdfWriterOffset(writer) == bytes.count());
    prPdfWriterDestroy(writer);
    return bytes;
}

// Reads `bytes` back and checks that they hold `document`, with no diagnostics.
void check(const Document& document, const Array<uint8_t>& bytes, const Compress& compress, bool compressed) {
    PrPdfDiagnostics* diagnostics = prPdfDiagnosticsCreate();
    PrPdfFileOptions options = prPdfFileOptionsDefault();
    options.diagnostics = diagnostics;
    const PrBlob* blob = prBlobCopy(PrByteView{bytes.data(), bytes.count()});
    PrPdfFile* file = nullptr;
    REQUIRE(prPdfFileCreate(blob, compress.set, &options, &file) == PrStatus_Ok);
    prBlobRelease(blob);
    PrPdfValue trailer = prPdfFileTrailer(file);
    const PrPdfValue* root = prPdfDictionaryFind(&trailer, "Root");
    REQUIRE(root != nullptr);
    CHECK(root->reference.number == document.catalog.number);
    const PrPdfValue* size = prPdfDictionaryFind(&trailer, "Size");
    REQUIRE(size != nullptr);
    CHECK(size->integer > int64_t(document.contents.count() * 2));
    const PrPdfValue* id = prPdfDictionaryFind(&trailer, "ID");
    REQUIRE(id != nullptr);
    CHECK(id->count == 2);
    CHECK(prPdfValueString(&id->items[0]).size == 16);

    PrPdfValue catalog = prPdfFileObject(file, document.catalog);
    CHECK(prPdfValueString(prPdfDictionaryFind(&catalog, "Title")) == prStringBytes("A (title)"));
    PrPdfValue tree = prPdfFileResolve(file, prPdfDictionaryFind(&catalog, "Pages"));
    const PrPdfValue* kids = prPdfDictionaryFind(&tree, "Kids");
    REQUIRE(kids != nullptr);
    REQUIRE(kids->count == document.pages.count());
    for (uint32_t i = 0; i < kids->count; ++i) {
        PrPdfValue page = prPdfFileResolve(file, &kids->items[i]);
        const PrPdfValue* box = prPdfDictionaryFind(&page, "MediaBox");
        REQUIRE(box != nullptr);
        CHECK(box->items[2].real == 612.5);
        PrPdfValue contents = prPdfFileResolve(file, prPdfDictionaryFind(&page, "Contents"));
        REQUIRE(contents.kind == PrPdfKind_Stream);
        PrPdfStreamData data{};
        CHECK(prPdfStreamDecode(file, &contents, &data) == PrStatus_Ok);
        CHECK(prBlobBytes(data.data) == prStringBytes(document.data[i].view()));
        prBlobRelease(data.data);
        // Long data compresses, and short data does not.
        bool flate = prPdfDictionaryFind(&contents, "Filter") != nullptr;
        CHECK(flate == (compressed && document.data[i].count() > 100));
    }
    PrPdfReference objects[64];
    // The catalog, the tree, and a page and its contents for each page: the reserved object is free.
    uint32_t count = prPdfFileObjects(file, objects, 64);
    CHECK(count >= 2 + 2 * document.pages.count());
    CHECK(prPdfFileObject(file, PrPdfReference{document.contents[document.contents.count() - 1].number + 1, 0}).kind ==
        PrPdfKind_Null);
    CHECK(prPdfDiagnosticCount(diagnostics) == 0);
    for (uint32_t i = 0; i < prPdfDiagnosticCount(diagnostics); ++i)
        MESSAGE(prPdfDiagnostic(diagnostics, i).detail);
    prPdfFileDestroy(file);
    prPdfDiagnosticsDestroy(diagnostics);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("pdf writer: a file written with a cross-reference table reads back") {
    Compress compress;
    Document document;
    PrPdfWriterOptions options = prPdfWriterOptionsDefault();
    options.version = PrPdfVersion{1, 4};
    Array<uint8_t> bytes = write(document, 4, options);
    PrStringView text = prStringFromBytes(PrByteView{bytes.data(), bytes.count()});
    CHECK(prStringStartsWith(text, "%PDF-1.4\n%"));
    CHECK(prStringEndsWith(text, "%%EOF\n"));
    CHECK(prStringFind(text, "\nxref\n0 ") != text.size);
    check(document, bytes, compress, false);
}

TEST_CASE("pdf writer: a file written with compressed streams, a cross-reference stream and object streams reads back") {
    Compress compress;
    const uint32_t capacities[] = {0, 1, 3, 100};
    for (uint32_t capacity : capacities) {
        CAPTURE(capacity);
        Document document;
        PrPdfWriterOptions options = prPdfWriterOptionsDefault();
        options.xref = PrPdfXrefForm_Stream;
        options.compress = compress.set;
        options.objectStreamCapacity = capacity;
        Array<uint8_t> bytes = write(document, 7, options);
        PrStringView text = prStringFromBytes(PrByteView{bytes.data(), bytes.count()});
        CHECK(prStringFind(text, "\nxref\n") == text.size);
        CHECK((prStringFind(text, "/ObjStm") != text.size) == (capacity != 0));
        check(document, bytes, compress, true);
    }
}

TEST_CASE("pdf writer: streams compressed on a pool's threads are written in their order") {
    Compress compress;
    PrTaskPool* tasks = prTaskBuiltinCreate(4);
    const PrPdfXrefForm forms[] = {PrPdfXrefForm_Table, PrPdfXrefForm_Stream};
    for (PrPdfXrefForm form : forms) {
        Document document;
        PrPdfWriterOptions options = prPdfWriterOptionsDefault();
        options.xref = form;
        options.compress = compress.set;
        options.tasks = tasks;
        options.objectStreamCapacity = form == PrPdfXrefForm_Stream ? 10 : 0;
        Array<uint8_t> bytes = write(document, 150, options);
        check(document, bytes, compress, true);
        // The same document written without the pool is the same bytes.
        Document again;
        options.tasks = nullptr;
        Array<uint8_t> serial = write(again, 150, options);
        CHECK(PrByteView{bytes.data(), bytes.count()} == PrByteView{serial.data(), serial.count()});
    }
    prTaskPoolDestroy(tasks);
}

TEST_CASE("pdf writer: a stream value read from a file writes back as it was encoded") {
    Compress compress;
    Document document;
    PrPdfWriterOptions options = prPdfWriterOptionsDefault();
    options.compress = compress.set;
    Array<uint8_t> source = write(document, 2, options);
    const PrBlob* blob = prBlobCopy(PrByteView{source.data(), source.count()});
    PrPdfFile* file = nullptr;
    REQUIRE(prPdfFileCreate(blob, compress.set, nullptr, &file) == PrStatus_Ok);
    prBlobRelease(blob);

    // Every object of the file copies to a new one of the same number.
    Array<uint8_t> copy;
    PrPdfWriter* writer = prPdfWriterCreate(appendBytes, &copy, nullptr);
    PrPdfReference objects[16];
    uint32_t count = prPdfFileObjects(file, objects, 16);
    uint32_t last = objects[count - 1].number;
    for (uint32_t number = 1; number <= last; ++number)
        prPdfWriterReserve(writer);
    for (uint32_t i = 0; i < count; ++i) {
        PrPdfValue value = prPdfFileObject(file, objects[i]);
        prPdfWriterWriteObject(writer, objects[i], &value);
    }
    PrPdfValue trailer = prPdfFileTrailer(file);
    prPdfWriterFinish(writer, &trailer);
    prPdfWriterDestroy(writer);
    prPdfFileDestroy(file);
    check(document, copy, compress, true);
}
