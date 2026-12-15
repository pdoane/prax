#include "pr/blob.h"
#include "pr/integer.h"
#include "pr/pdf.h"
#include "pr/pdf_file.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "pdf/tests/pdf_builder.h"
#include "tools/harness/harness_codecs.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

using namespace harness;
using namespace pr;

// A cross-reference stream's entry: its type and its two fields, written with widths 1, 4 and 2.
struct XrefRow {
    uint32_t number;
    uint8_t type;
    uint32_t field1;
    uint16_t field2;
};

// The data of a cross-reference stream of `rows`, each a subsection of its own.
String xrefData(Span<const XrefRow> rows, String* index) {
    String data;
    for (const XrefRow& row : rows) {
        const char bytes[] = {
            char(row.type), char(row.field1 >> 24), char(row.field1 >> 16), char(row.field1 >> 8),
            char(row.field1), char(row.field2 >> 8), char(row.field2),
        };
        data.append(PrStringView{bytes, sizeof(bytes)});
        index->append(" ").append(decimal(row.number)).append(" 1");
    }
    return data;
}

// A file opened from text, and the diagnostics of opening and reading it.
struct Opened {
    PrPdfDiagnostics* diagnostics = prPdfDiagnosticsCreate();
    PrPdfFile* file = nullptr;
    PrStatus status = PrStatus_Ok;

    explicit Opened(PrStringView text) {
        const PrBlob* blob = prBlobCopy(prStringBytes(text));
        PrPdfFileOptions options = prPdfFileOptionsDefault();
        options.diagnostics = diagnostics;
        status = prPdfFileCreate(blob, harnessCompress(), &options, &file);
        prBlobRelease(blob);
    }
    ~Opened() {
        prPdfFileDestroy(file);
        prPdfDiagnosticsDestroy(diagnostics);
    }

    uint64_t revision() const { return prPdfFileRevision(file); }

    PrPdfValue object(uint32_t number, uint32_t generation = 0) {
        return prPdfFileObject(file, PrPdfReference{number, generation});
    }

    PrPdfValue resolve(const PrPdfValue* PR_NULLABLE value) {
        return value != nullptr ? prPdfFileResolve(file, value) : prPdfValueNull();
    }

    // The trailer's entry `key`, resolved.
    PrPdfValue trailer(PrStringView key) {
        PrPdfValue trailer = prPdfFileTrailer(file);
        return resolve(prPdfDictionaryFind(&trailer, key));
    }

    // The number of diagnostics of `kind`.
    uint32_t count(PrPdfDiagnosticKind kind) const {
        uint32_t found = 0;
        for (uint32_t i = 0; i < prPdfDiagnosticCount(diagnostics); ++i)
            found += prPdfDiagnostic(diagnostics, i).kind == kind;
        return found;
    }

    // The decoded data of the stream `value`.
    String data(const PrPdfValue& value, PrStatus expected = PrStatus_Ok) {
        PrPdfStreamData decoded{};
        PrStatus result = prPdfStreamDecode(file, &value, &decoded);
        CHECK(result == expected);
        if (result != expected) {
            for (uint32_t i = 0; i < prPdfDiagnosticCount(diagnostics); ++i)
                MESSAGE(prPdfDiagnostic(diagnostics, i).detail);
        }
        String bytes = decoded.data != nullptr ? String(prStringFromBytes(prBlobBytes(decoded.data))) : String();
        prBlobRelease(decoded.data);
        return bytes;
    }
};

// The bytes of a string or the text of a name.
String textOf(const PrPdfValue& value) {
    if (value.kind == PrPdfKind_Name)
        return String(prPdfValueName(&value));
    return String(prStringFromBytes(prPdfValueString(&value)));
}

// A file of three objects, a catalog, a page tree and a string, with a cross-reference table.
String classic() {
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.object(2, "<< /Type /Pages /Kids [] /Count 0 >>");
    b.object(3, "(three)");
    b.end(b.table("<< /Size 4 /Root 1 0 R /Info 3 0 R >>"));
    return b.text;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("pdf file: a cross-reference table locates the objects, which resolve as they are asked for") {
    Opened o(classic());
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(prPdfDiagnosticCount(o.diagnostics) == 0);
    PrPdfVersion version = prPdfFileVersion(o.file);
    CHECK(version.major == 1);
    CHECK(version.minor == 7);
    PrPdfValue root = o.trailer("Root");
    CHECK(textOf(*prPdfDictionaryFind(&root, "Type")) == "Catalog");
    PrPdfValue pages = o.resolve(prPdfDictionaryFind(&root, "Pages"));
    CHECK(prPdfValueNumber(prPdfDictionaryFind(&pages, "Count")) == 0);
    CHECK(textOf(o.trailer("Info")) == "three");
    PrPdfValue trailer = prPdfFileTrailer(o.file);
    CHECK(prPdfDictionaryFind(&trailer, "Size") != nullptr);
    // A free object, one past the table, and one of the wrong generation are null.
    CHECK(o.object(0).kind == PrPdfKind_Null);
    CHECK(o.object(9).kind == PrPdfKind_Null);
    CHECK(o.object(1, 1).kind == PrPdfKind_Null);
    // An object resolves to the same values each time.
    PrPdfValue again = o.object(1);
    CHECK(again.entries == root.entries);

    PrPdfReference objects[4];
    CHECK(prPdfFileObjects(o.file, objects, 4) == 3);
    CHECK(objects[2].number == 3);
    PrPdfObjectLocation location = prPdfFileObjectLocation(o.file, 2);
    CHECK(location.place == PrPdfObjectPlace_Direct);
    CHECK(prPdfFileObjectLocation(o.file, 1).offset == 9);
    CHECK(prPdfFileObjectLocation(o.file, 7).place == PrPdfObjectPlace_None);
}

TEST_CASE("pdf file: a cross-reference stream locates objects on their own and in object streams") {
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    // Objects 2 and 3 are in object stream 4.
    String objects("2 0 3 37 ");
    uint32_t first = uint32_t(objects.count());
    objects.append("<< /Type /Pages /Kids [] /Count 0 >>\n[(in) /stream 1 0 R]");
    String dictionary("/Type /ObjStm /N 2 /First ");
    dictionary.append(decimal(first));
    b.stream(4, dictionary, objects);
    uint64_t xref = b.at();
    const XrefRow rows[] = {
        {0, 0, 0, 0xFFFF},
        {1, 1, uint32_t(b.offsets[1]), 0},
        {2, 2, 4, 0},
        {3, 2, 4, 1},
        {4, 1, uint32_t(b.offsets[4]), 0},
        {5, 1, uint32_t(xref), 0},
    };
    String index;
    String data = xrefData(Span<const XrefRow>(rows, 6), &index);
    String xrefDictionary("/Type /XRef /Size 6 /W [1 4 2] /Root 1 0 R /Index [");
    xrefDictionary.append(index).append("]");
    b.stream(5, xrefDictionary, data);
    b.end(xref);

    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(prPdfDiagnosticCount(o.diagnostics) == 0);
    PrPdfValue root = o.trailer("Root");
    PrPdfValue pages = o.resolve(prPdfDictionaryFind(&root, "Pages"));
    CHECK(textOf(*prPdfDictionaryFind(&pages, "Type")) == "Pages");
    PrPdfValue three = o.object(3);
    REQUIRE(three.count == 3);
    CHECK(textOf(three.items[1]) == "stream");
    CHECK(three.items[2].reference.number == 1);
    PrPdfObjectLocation location = prPdfFileObjectLocation(o.file, 3);
    CHECK(location.place == PrPdfObjectPlace_Compressed);
    CHECK(location.container == 4);
    CHECK(location.index == 1);
    // The trailer leaves out the entries that describe the stream itself.
    PrPdfValue trailer = prPdfFileTrailer(o.file);
    CHECK(prPdfDictionaryFind(&trailer, "W") == nullptr);
    CHECK(prPdfDictionaryFind(&trailer, "Length") == nullptr);
    CHECK(prPdfDictionaryFind(&trailer, "Size") != nullptr);
}

TEST_CASE("pdf file: a cross-reference stream is an object of the file whatever its rows say of it") {
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.object(2, "<< /Type /Pages /Kids [] /Count 0 >>");
    uint64_t xref = b.at();
    // The last row lists the stream itself as free.
    const XrefRow rows[] = {
        {0, 0, 0, 0xFFFF}, {1, 1, uint32_t(b.offsets[1]), 0}, {2, 1, uint32_t(b.offsets[2]), 0}, {3, 0, 0, 0xFFFF},
    };
    String index;
    String data = xrefData(Span<const XrefRow>(rows, 4), &index);
    String xrefDictionary("/Type /XRef /Size 4 /W [1 4 2] /Root 1 0 R /Index [");
    xrefDictionary.append(index).append("]");
    b.stream(3, xrefDictionary, data);
    b.end(xref);

    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(prPdfDiagnosticCount(o.diagnostics) == 0);
    PrPdfValue stream = o.object(3);
    REQUIRE(stream.kind == PrPdfKind_Stream);
    CHECK(textOf(*prPdfDictionaryFind(&stream, "Type")) == "XRef");
    PrPdfReference objects[4];
    CHECK(prPdfFileObjects(o.file, objects, 4) == 3);
    PrPdfObjectLocation location = prPdfFileObjectLocation(o.file, 3);
    CHECK(location.place == PrPdfObjectPlace_Direct);
    CHECK(location.offset == xref);
}

TEST_CASE("pdf file: a cross-reference stream whose data is damaged before its last row is rebuilt") {
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.object(2, "<< /Type /Pages /Kids [] /Count 0 >>");
    uint64_t xref = b.at();
    const XrefRow rows[] = {{0, 0, 0, 0xFFFF}, {1, 1, uint32_t(b.offsets[1]), 0}, {2, 1, uint32_t(b.offsets[2]), 0}};
    String index;
    String data = xrefData(Span<const XrefRow>(rows, 3), &index);
    // The hexadecimal data breaks off after the first row with a byte that is not a digit.
    const char* digits = "0123456789ABCDEF";
    String hex;
    for (uint32_t i = 0; i < data.count(); ++i) {
        if (i == 7)
            hex.append("!");
        char pair[2] = {digits[uint8_t(data.data()[i]) >> 4], digits[uint8_t(data.data()[i]) & 15]};
        hex.append(PrStringView{pair, 2});
    }
    hex.append(">");
    String xrefDictionary("/Type /XRef /Size 3 /W [1 4 2] /Root 1 0 R /Filter /AHx /Index [");
    xrefDictionary.append(index).append("]");
    b.stream(3, xrefDictionary, hex);
    b.end(xref);

    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.count(PrPdfDiagnosticKind_XrefDamaged) == 1);
    CHECK(o.count(PrPdfDiagnosticKind_XrefRebuilt) == 1);
    CHECK(o.object(2).kind == PrPdfKind_Dictionary);
}

TEST_CASE("pdf file: a hybrid file's table defers its free entries to its cross-reference stream") {
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.object(2, "<< /Type /Pages /Kids [] /Count 0 >>");
    String objects("3 0 ");
    uint32_t first = uint32_t(objects.count());
    objects.append("(compressed)");
    String dictionary("/Type /ObjStm /N 1 /First ");
    dictionary.append(decimal(first));
    b.stream(4, dictionary, objects);
    uint64_t stream = b.at();
    const XrefRow rows[] = {{3, 2, 4, 0}, {5, 1, uint32_t(stream), 0}};
    String index;
    String data = xrefData(Span<const XrefRow>(rows, 2), &index);
    String xrefDictionary("/Type /XRef /Size 6 /W [1 4 2] /Index [");
    xrefDictionary.append(index).append("]");
    b.stream(5, xrefDictionary, data);
    // The table marks object 3 free, for readers that know no cross-reference streams, and leaves out 5.
    b.offsets[5] = 0;
    String trailer("<< /Size 6 /Root 1 0 R /XRefStm ");
    trailer.append(decimal(stream)).append(" >>");
    b.end(b.table(trailer));

    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(prPdfDiagnosticCount(o.diagnostics) == 0);
    CHECK(textOf(o.object(3)) == "compressed");
    CHECK(o.object(2).kind == PrPdfKind_Dictionary);
    PrPdfValue trailerValue = prPdfFileTrailer(o.file);
    CHECK(prPdfDictionaryFind(&trailerValue, "XRefStm") == nullptr);
}

TEST_CASE("pdf file: an incremental update's sections are newer than those that /Prev reaches") {
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.object(2, "<< /Type /Pages /Kids [] /Count 0 >>");
    b.object(3, "(old)");
    b.object(4, "(removed)");
    uint64_t first = b.table("<< /Size 5 /Root 1 0 R /Info 3 0 R /Removed true >>");
    b.end(first);
    // The update changes object 3, frees object 4, and adds object 5.
    Array<uint64_t> original = b.offsets;
    b.offsets.clear();
    b.offsets.push(0);
    b.offsets.push(0);
    b.offsets.push(0);
    uint64_t three = b.object(3, "(new)");
    uint64_t five = b.object(5, "(added)");
    uint64_t second = b.at();
    b.text.append("xref\n0 1\n0000000004 65535 f\r\n3 3\n");
    b.text.append(padded(three, 10)).append(" 00000 n\r\n");
    b.text.append("0000000000 00001 f\r\n");
    b.text.append(padded(five, 10)).append(" 00000 n\r\n");
    b.text.append("trailer\n<< /Size 6 /Root 1 0 R /Info 5 0 R /Prev ").append(decimal(first)).append(" >>\n");
    b.end(second);

    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(prPdfDiagnosticCount(o.diagnostics) == 0);
    CHECK(textOf(o.object(3)) == "new");
    CHECK(o.object(4).kind == PrPdfKind_Null);
    CHECK(textOf(o.object(5)) == "added");
    CHECK(textOf(o.trailer("Info")) == "added");
    // The update's trailer leaves out /Removed, which the trailer before it has.
    CHECK(o.trailer("Removed").kind == PrPdfKind_Null);
    CHECK(o.object(2).kind == PrPdfKind_Dictionary);
    PrPdfReference objects[8];
    CHECK(prPdfFileObjects(o.file, objects, 8) == 4);
    CHECK(prPdfFileObjectLocation(o.file, 3).offset == three);
    CHECK(prPdfFileObjectLocation(o.file, 1).offset == original[1]);
}

TEST_CASE("pdf file: a stream's length may be an indirect object") {
    Builder b;
    b.object(1, "<< /Type /Catalog >>");
    b.object(2, "<< /Length 3 0 R >>\nstream\nendstream inside\nendstream");
    b.object(3, "16");
    b.end(b.table("<< /Size 4 /Root 1 0 R >>"));
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    PrPdfValue stream = o.object(2);
    REQUIRE(stream.kind == PrPdfKind_Stream);
    CHECK(o.data(stream) == "endstream inside");
    CHECK(prPdfDiagnosticCount(o.diagnostics) == 0);
}

TEST_CASE("pdf file: a stream decodes through its filters, and stops at an image codec's") {
    Builder b;
    b.object(1, "<< /Type /Catalog >>");
    b.stream(2, "/Filter /AHx", "68656C6C6F>");
    b.stream(3, "/Filter [/AHx /RL] /DecodeParms [null null]", "02616263FE7880>");
    // ASCIIHex, then DCT, whose data and parameters the caller gets.
    b.stream(4, "/Filter [/AHx /DCTDecode] /DecodeParms [null << /ColorTransform 0 >>]", "FFD8FFD9>");
    b.stream(5, "/Filter /DCTDecode", "jpeg");
    b.stream(6, "/Filter [/DCTDecode /AHx]", "jpeg");
    b.stream(7, "/Filter /Unknown", "data");
    b.stream(8, "/F (external.bin)", "");
    b.stream(9, "/Filter /Crypt", "plain");
    b.stream(10, "/Filter [/AHx /AHx]", "363836353643364336463E>");
    b.stream(11, "/Filter /FlateDecode", "not zlib at all");
    // A /Filter that is a string names no filter, and the data is not read as unfiltered.
    b.stream(12, "/Filter (FlateDecode)", "x");
    b.end(b.table("<< /Size 13 /Root 1 0 R >>"));
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.data(o.object(2)) == "hello");
    CHECK(o.data(o.object(3)) == "abcxxx");
    CHECK(o.data(o.object(10)) == "hello");
    CHECK(o.data(o.object(9)) == "plain");

    PrPdfValue jpeg = o.object(4);
    PrPdfStreamData decoded{};
    CHECK(prPdfStreamDecode(o.file, &jpeg, &decoded) == PrStatus_Ok);
    CHECK(decoded.filter == PrPdfFilter_Dct);
    CHECK(prPdfValueNumber(prPdfDictionaryFind(&decoded.parameters, "ColorTransform")) == 0);
    CHECK(prBlobBytes(decoded.data) == prStringBytes(literal("\xFF\xD8\xFF\xD9")));
    prBlobRelease(decoded.data);
    PrPdfValue raw = o.object(5);
    CHECK(prPdfStreamDecode(o.file, &raw, &decoded) == PrStatus_Ok);
    CHECK(decoded.filter == PrPdfFilter_Dct);
    CHECK(prBlobBytes(decoded.data) == prStringBytes("jpeg"));
    prBlobRelease(decoded.data);

    CHECK(prPdfDiagnosticCount(o.diagnostics) == 0);
    o.data(o.object(6), PrStatus_NotSupported);
    o.data(o.object(7), PrStatus_NotSupported);
    o.data(o.object(8), PrStatus_NotSupported);
    o.data(o.object(12), PrStatus_NotSupported);
    CHECK(o.count(PrPdfDiagnosticKind_FilterUnsupported) == 4);
    o.data(o.object(11), PrStatus_Truncated);
    CHECK(o.count(PrPdfDiagnosticKind_FilterDamaged) == 1);
    PrPdfValue notStream = o.object(1);
    CHECK(prPdfStreamDecode(o.file, &notStream, &decoded) == PrStatus_WrongType);
}

TEST_CASE("pdf file: a stream whose length is wrong ends where its object does") {
    Builder b;
    b.object(1, "<< /Type /Catalog >>");
    b.object(2, "<< /Length 99 >>\nstream\r\nshort\r\nendstream");
    b.object(3, "<< >>\nstream\nno length\nendstream");
    // Without endstream, the data is all that precedes endobj.
    b.object(4, "<< /Length 2 >>\nstream\nto the end\nendstrem");
    // The first endobj after the data is object 6's, so the data is empty.
    uint64_t five = b.at();
    b.text.append("5 0 obj\n<< >>\nstream\nlost\n");
    b.object(6, "(six)");
    b.offsets[5] = five;
    b.end(b.table("<< /Size 7 /Root 1 0 R >>"));
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.data(o.object(2)) == "short");
    CHECK(o.data(o.object(3)) == "no length");
    CHECK(o.data(o.object(4)) == "to the end\nendstrem\n");
    CHECK(o.data(o.object(5)) == "");
    CHECK(textOf(o.object(6)) == "six");
    CHECK(o.count(PrPdfDiagnosticKind_StreamLength) == 4);
}

TEST_CASE("pdf file: a stream's data is the same whichever objects resolve first within a revision") {
    // Object 2's /Length is wrong, and object 3's entry points into object 2's data, so the data's end is found by
    // recovery while the cross-reference data is wrong.
    Builder b;
    b.object(1, "<< /Type /Catalog >>");
    uint64_t two = b.object(2, "<< /Length 2 >>\nstream\nthe data\nendstream");
    b.object(3, "(three)");
    b.offsets[3] = two + PrStringView("2 0 obj\n<< /Length 2 >>\nstream\nthe ").size;
    b.end(b.table("<< /Size 4 /Root 1 0 R >>"));
    for (uint32_t order = 0; order < 2; ++order) {
        bool streamFirst = order == 0;
        CAPTURE(streamFirst);
        Opened o(b.text);
        REQUIRE(o.status == PrStatus_Ok);
        CHECK(o.revision() == 0);
        if (streamFirst) {
            // The file's own data places object 3 inside the data, which ends there in its revision.
            CHECK(o.data(o.object(2)) == "");
            CHECK(o.revision() == 0);
        }
        // Object 3 is not at its entry's offset, so the data is rebuilt, as opening would have rebuilt it had it
        // checked every entry, and the values parse again.
        CHECK(textOf(o.object(3)) == "three");
        CHECK(o.revision() == 1);
        CHECK(o.data(o.object(2)) == "the data");
        CHECK(textOf(o.object(3)) == "three");
        CHECK(o.revision() == 1);
        CHECK(o.count(PrPdfDiagnosticKind_ObjectMisplaced) == 1);
        CHECK(o.count(PrPdfDiagnosticKind_XrefRebuilt) == 1);
    }
}

TEST_CASE("pdf file: spaces between the stream keyword and its end of line are not data") {
    Builder b;
    b.object(1, "<< /Type /Catalog >>");
    b.object(2, "<< /Length 4 >>\nstream \t\r\ndata\nendstream");
    b.end(b.table("<< /Size 3 /Root 1 0 R >>"));
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.data(o.object(2)) == "data");
    CHECK(prPdfDiagnosticCount(o.diagnostics) == 0);
}

TEST_CASE("pdf file: a damaged cross-reference table is rebuilt by scanning for objects") {
    // The startxref offset points nowhere.
    String text = classic();
    size_t at = prStringFindLast(text.view(), "startxref\n");
    text = String(PrStringView{text.data(), at});
    text.append("startxref\n9999\n%%EOF\n");
    Opened o(text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.count(PrPdfDiagnosticKind_XrefRebuilt) == 1);
    CHECK(o.count(PrPdfDiagnosticKind_XrefDamaged) == 1);
    CHECK(textOf(o.trailer("Info")) == "three");
    PrPdfValue root = o.trailer("Root");
    CHECK(textOf(*prPdfDictionaryFind(&root, "Type")) == "Catalog");
}

TEST_CASE("pdf file: a rebuild takes the object streams and trailers later in the file as newer, whatever their numbers") {
    Builder b;
    b.object(1, "<< /Type /Catalog >>");
    b.stream(3, "/Type /ObjStm /N 1 /First 4", "2 0 (old)");
    b.stream(8, "/Type /XRef /Size 10 /W [1 4 2] /Root 1 0 R /Info 5 0 R", "x");
    b.stream(9, "/Type /ObjStm /N 1 /First 4", "2 0 (new)");
    b.stream(4, "/Type /XRef /Size 10 /W [1 4 2] /Root 1 0 R /Info 6 0 R", "x");
    b.object(5, "(early)");
    b.object(6, "(late)");
    b.end(1);
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.count(PrPdfDiagnosticKind_XrefRebuilt) == 1);
    CHECK(textOf(o.object(2)) == "new");
    CHECK(prPdfFileObjectLocation(o.file, 2).container == 9);
    CHECK(textOf(o.trailer("Info")) == "late");
}

TEST_CASE("pdf file: a rebuild takes the newest trailer that has /Root whole, without the entries of older ones") {
    // A file and a second file after it, whose startxref is wrong. The first file's trailer has /Extra, which the newer
    // trailer leaves out, so the newer does not have it.
    Builder b;
    b.object(1, "<< /Type /Catalog >>");
    b.object(2, "(old)");
    b.end(b.table("<< /Size 3 /Root 1 0 R /Info 2 0 R /Extra 1 >>"));
    b.object(1, "<< /Type /Catalog >>");
    b.object(3, "(new)");
    b.text.append("trailer\n<< /Size 4 /Root 1 0 R /Info 3 0 R >>\n");
    // A trailer without /Root is older, as a linearized file's main section is, and adds nothing.
    b.text.append("trailer\n<< /Size 4 /Info 2 0 R /Other 1 >>\n");
    b.end(9999);
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.count(PrPdfDiagnosticKind_XrefRebuilt) == 1);
    CHECK(textOf(o.trailer("Info")) == "new");
    PrPdfValue trailer = prPdfFileTrailer(o.file);
    CHECK(prPdfDictionaryFind(&trailer, "Extra") == nullptr);
    CHECK(prPdfDictionaryFind(&trailer, "Other") == nullptr);
}

TEST_CASE("pdf file: a trailer whose /Root names no object has the catalog found by its type, and keeps its entries") {
    Builder b;
    b.object(1, "<< /Type /Catalog >>");
    b.object(2, "(info)");
    b.end(b.table("<< /Size 3 /Root 1 1 R /Info 2 0 R >>"));
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.count(PrPdfDiagnosticKind_RootMissing) == 1);
    PrPdfValue trailer = prPdfFileTrailer(o.file);
    const PrPdfValue* root = prPdfDictionaryFind(&trailer, "Root");
    REQUIRE(root != nullptr);
    CHECK(root->kind == PrPdfKind_Reference);
    CHECK(root->reference.number == 1);
    CHECK(root->reference.generation == 0);
    CHECK(textOf(o.trailer("Info")) == "info");
}

TEST_CASE("pdf file: an object numbered at or past the trailer's /Size is read") {
    // The table lists objects 1, 2, 1000 and 1001, and /Size counts the objects rather than their numbers.
    Builder b;
    b.object(1, "<< /Type /Catalog /OCGs [1000 0 R 1001 0 R] >>");
    b.object(2, "<< /Type /Pages /Kids [] /Count 0 >>");
    uint64_t black = b.object(1000, "(Black)");
    uint64_t red = b.object(1001, "(Red)");
    uint64_t xref = b.at();
    b.text.append("xref\n0 3\n0000000000 65535 f\r\n").append(padded(b.offsets[1], 10)).append(" 00000 n\r\n");
    b.text.append(padded(b.offsets[2], 10)).append(" 00000 n\r\n1000 2\n");
    b.text.append(padded(black, 10)).append(" 00000 n\r\n").append(padded(red, 10)).append(" 00000 n\r\n");
    b.text.append("trailer\n<< /Size 4 /Root 1 0 R >>\n");
    b.end(xref);
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(prPdfDiagnosticCount(o.diagnostics) == 0);
    CHECK(textOf(o.object(1000)) == "Black");
    CHECK(textOf(o.object(1001)) == "Red");
    CHECK(prPdfFileObjects(o.file, nullptr, 0) == 4);
}

TEST_CASE("pdf file: an object that the sections read before a rebuild delete stays deleted, until it is written again") {
    Builder b;
    b.object(1, "<< /Type /Catalog >>");
    b.object(2, "(deleted)");
    b.object(3, "(kept)");
    uint64_t first = b.table("<< /Size 4 /Root 1 0 R >>");
    b.end(first);
    // An update deletes objects 2 and 3, and its /Prev leads back to itself.
    uint64_t update = b.at();
    b.text.append("xref\n2 2\n0000000000 00001 f\r\n0000000000 00001 f\r\n");
    b.text.append("trailer\n<< /Size 4 /Root 1 0 R /Prev ").append(decimal(update)).append(" >>\n");
    b.end(update);
    // Object 3 is written again after the update that deleted it.
    b.object(3, "(again)", 1);

    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.count(PrPdfDiagnosticKind_XrefRebuilt) == 1);
    CHECK(o.object(2).kind == PrPdfKind_Null);
    CHECK(textOf(o.object(3, 1)) == "again");
    PrPdfReference objects[4];
    CHECK(prPdfFileObjects(o.file, objects, 4) == 2);
}

TEST_CASE("pdf file: an object of an object stream ends where the next one starts") {
    Builder b;
    b.object(1, "<< /Type /Catalog >>");
    b.stream(4, "/Type /ObjStm /N 2 /First 8", "2 0 3 4 12345678");
    b.end(1);
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.object(2).integer == 1234);
    CHECK(o.object(3).integer == 5678);
}

TEST_CASE("pdf file: a /Prev that is not an offset rebuilds the cross-reference data") {
    // The update's section lists only object 3, and its /Prev is an array, so the sections before it are unknown.
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.object(2, "<< /Type /Pages /Kids [] /Count 0 >>");
    b.object(3, "(old)");
    uint64_t first = b.table("<< /Size 4 /Root 1 0 R >>");
    b.end(first);
    uint64_t three = b.object(3, "(new)");
    uint64_t second = b.at();
    b.text.append("xref\n0 1\n0000000000 65535 f\r\n3 1\n").append(padded(three, 10)).append(" 00000 n\r\n");
    b.text.append("trailer\n<< /Size 4 /Root 1 0 R /Prev [").append(decimal(first)).append("] >>\n");
    b.end(second);

    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.count(PrPdfDiagnosticKind_XrefDamaged) == 1);
    CHECK(o.count(PrPdfDiagnosticKind_XrefRebuilt) == 1);
    CHECK(o.object(2).kind == PrPdfKind_Dictionary);
    CHECK(textOf(o.object(3)) == "new");
}

TEST_CASE("pdf file: a file without cross-reference data or trailer still reads its objects") {
    Builder b;
    b.object(1, "<< /Type /Pages /Kids [] /Count 0 >>");
    b.object(2, "<< /Type /Catalog /Pages 1 0 R >>");
    b.object(3, "(first)");
    // A later definition of an object is newer.
    b.object(3, "(second)");
    // Not an object: a regular byte precedes its number.
    b.text.append("junk4 0 obj");
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.count(PrPdfDiagnosticKind_StartXrefMissing) == 1);
    CHECK(o.count(PrPdfDiagnosticKind_XrefRebuilt) == 1);
    CHECK(o.count(PrPdfDiagnosticKind_RootMissing) == 1);
    CHECK(textOf(o.object(3)) == "second");
    PrPdfValue root = o.trailer("Root");
    CHECK(textOf(*prPdfDictionaryFind(&root, "Type")) == "Catalog");
    PrPdfReference objects[8];
    CHECK(prPdfFileObjects(o.file, objects, 8) == 3);
}

TEST_CASE("pdf file: an entry that holds another object rebuilds the data as the object resolves") {
    // Object 3's entry is one byte past where the object starts.
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.object(2, "<< /Type /Pages /Kids [] /Count 0 >>");
    b.object(3, "(three)");
    uint64_t three = b.offsets[3];
    b.offsets[3] += 1;
    b.end(b.table("<< /Size 4 /Root 1 0 R >>"));
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    // Opening reads no object that it does not need, so the entry is found wrong as its object resolves.
    CHECK(o.count(PrPdfDiagnosticKind_ObjectMisplaced) == 0);
    CHECK(prPdfFileObjectLocation(o.file, 3).offset == three + 1);
    PrPdfValue before = o.object(1);
    CHECK(textOf(o.object(3)) == "three");
    CHECK(o.count(PrPdfDiagnosticKind_ObjectMisplaced) == 1);
    CHECK(o.count(PrPdfDiagnosticKind_XrefRebuilt) == 1);
    CHECK(o.revision() == 1);
    CHECK(prPdfFileObjectLocation(o.file, 3).offset == three);
    // The new revision's values parse again, and the old stay valid.
    uint32_t diagnostics = prPdfDiagnosticCount(o.diagnostics);
    PrPdfValue root = o.object(1);
    CHECK(root.entries != before.entries);
    CHECK(textOf(*prPdfDictionaryFind(&before, "Type")) == "Catalog");
    CHECK(o.object(1).entries == root.entries);
    CHECK(o.object(2).kind == PrPdfKind_Dictionary);
    CHECK(prPdfDiagnosticCount(o.diagnostics) == diagnostics);
    CHECK(o.revision() == 1);
}

TEST_CASE("pdf file: a rebuilt file finds the objects of object streams and the trailers of cross-reference streams") {
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    String objects("2 0 ");
    uint32_t first = uint32_t(objects.count());
    objects.append("<< /Type /Pages /Kids [] /Count 0 >>");
    String dictionary("/Type /ObjStm /N 1 /First ");
    dictionary.append(decimal(first));
    b.stream(3, dictionary, objects);
    // A cross-reference stream whose rows are nonsense still gives its dictionary as a trailer.
    b.stream(4, "/Type /XRef /Size 5 /W [1 4 2] /Root 1 0 R /Info 5 0 R", "x");
    b.object(5, "(info)");
    b.end(1);
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.count(PrPdfDiagnosticKind_XrefRebuilt) == 1);
    CHECK(textOf(o.trailer("Info")) == "info");
    PrPdfValue root = o.trailer("Root");
    PrPdfValue pages = o.resolve(prPdfDictionaryFind(&root, "Pages"));
    CHECK(textOf(*prPdfDictionaryFind(&pages, "Type")) == "Pages");
    CHECK(prPdfFileObjectLocation(o.file, 2).place == PrPdfObjectPlace_Compressed);
}

TEST_CASE("pdf file: bytes before the header move every offset with it") {
    String text("garbage before\n");
    text.append(classic());
    Opened o(text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.count(PrPdfDiagnosticKind_HeaderOffset) == 1);
    CHECK(o.count(PrPdfDiagnosticKind_XrefRebuilt) == 0);
    CHECK(textOf(o.trailer("Info")) == "three");
}

TEST_CASE("pdf file: references that loop resolve to null") {
    Builder b;
    b.object(1, "<< /Type /Catalog /Self 2 0 R >>");
    b.object(2, "3 0 R");
    b.object(3, "2 0 R");
    b.end(b.table("<< /Size 4 /Root 1 0 R >>"));
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    PrPdfValue root = o.object(1);
    CHECK(o.resolve(prPdfDictionaryFind(&root, "Self")).kind == PrPdfKind_Null);
    CHECK(o.count(PrPdfDiagnosticKind_ReferenceLoop) == 1);
}

TEST_CASE("pdf file: a damaged object keeps what parsed, and its diagnostic names it") {
    Builder b;
    b.object(1, "<< /Type /Catalog /Broken [1 2 >>");
    b.end(b.table("<< /Size 2 /Root 1 0 R >>"));
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    PrPdfValue root = o.object(1);
    CHECK(textOf(*prPdfDictionaryFind(&root, "Type")) == "Catalog");
    REQUIRE(o.count(PrPdfDiagnosticKind_ObjectDamaged) == 1);
    PrPdfDiagnostic diagnostic = prPdfDiagnostic(o.diagnostics, 0);
    CHECK(diagnostic.object.number == 1);
    CHECK(diagnostic.offset != kPrPdfOffsetNone);
}

TEST_CASE("pdf file: a damaged trailer keeps what parsed, and its section is read") {
    Builder b;
    b.object(1, "<< /Type /Catalog >>");
    b.end(b.table("<< /Size 2 /Root 1 0 R /Open [>>"));
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.count(PrPdfDiagnosticKind_XrefDamaged) == 1);
    CHECK(o.count(PrPdfDiagnosticKind_XrefRebuilt) == 0);
    CHECK(o.trailer("Root").kind == PrPdfKind_Dictionary);
    PrPdfValue open = o.trailer("Open");
    CHECK(open.kind == PrPdfKind_Array);
    CHECK(open.count == 0);
}

TEST_CASE("pdf file: bytes that hold no header and no object are not PDF") {
    Opened o("just some text");
    CHECK(o.status == PrStatus_InvalidData);
    CHECK(o.file == nullptr);
    Opened empty("");
    CHECK(empty.status == PrStatus_InvalidData);
    // A header alone is a file with no objects.
    Opened header("%PDF-2.0\n");
    CHECK(header.status == PrStatus_Ok);
    CHECK(prPdfFileVersion(header.file).major == 2);
}
