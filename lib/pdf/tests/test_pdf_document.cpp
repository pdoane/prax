#include "pr/float.h"
#include "pr/pdf.h"
#include "pr/pdf_document.h"
#include "pr/pdf_outline.h"
#include "pr/pdf_writer.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/texture.h"

#include "pdf/src/pdf_document.h"
#include "pdf/tests/pdf_document_fixture.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// Maps `point` of default user space into the page's space.
PrVec2 mapped(const PrPdfPage& page, PrVec2 point) {
    return prAffine2MapPoint(prAffine2FromDAffine2(prPdfPageTransform(&page)), point);
}

// A tree of two nodes: the root gives a media box, resources and a rotation that its pages inherit, and an inner node
// overrides the rotation for the page below it.
String inherited() {
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.object(2, "<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 /MediaBox [0 0 200 100] /Rotate 90 "
        "/Resources << /XObject << /X 6 0 R >> >> >>");
    b.object(3, "<< /Type /Page /Parent 2 0 R >>");
    b.object(4, "<< /Type /Pages /Parent 2 0 R /Kids [5 0 R] /Count 1 /Rotate 180 >>");
    b.object(5, "<< /Type /Page /Parent 4 0 R /CropBox [10 10 300 50] /UserUnit 2 >>");
    b.object(6, "(x)");
    b.finish();
    return b.text;
}

void appendWritten(void* PR_NULLABLE context, PrByteView bytes) {
    static_cast<String*>(context)->append(PrStringView{reinterpret_cast<const char*>(bytes.data), bytes.size});
}

// Writes the pages at `indexes` of `d`'s document into a file of their own, and returns its text.
template <uint32_t N>
String writePages(Loaded& d, const uint32_t (&indexes)[N]) {
    String text;
    PrPdfWriter* writer = prPdfWriterCreate(appendWritten, &text, nullptr);
    prPdfDocumentWritePages(d.document, indexes, N, writer);
    prPdfWriterDestroy(writer);
    return text;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("pdf document: pages inherit their media box, resources and rotation from the nearest node above") {
    Loaded d(inherited());
    REQUIRE(d.document != nullptr);
    REQUIRE(prPdfDocumentPageCount(d.document) == 2);
    PrPdfPage first = prPdfDocumentPage(d.document, 0);
    CHECK(first.object.number == 3);
    CHECK(first.rotation == 90);
    CHECK(first.boxes[PrPdfBox_Media] == PrRect{0, 0, 200, 100});
    CHECK(first.boxes[PrPdfBox_Crop] == PrRect{0, 0, 200, 100});
    CHECK(first.boxes[PrPdfBox_Art] == PrRect{0, 0, 200, 100});
    PrPdfValue x = prPdfDocumentFindResource(d.document, &first.resources, PrPdfResource_XObject, "X");
    CHECK(x.kind == PrPdfKind_String);
    CHECK(prPdfDocumentFindResource(d.document, &first.resources, PrPdfResource_Font, "X").kind == PrPdfKind_Null);

    PrPdfPage second = prPdfDocumentPage(d.document, 1);
    CHECK(second.rotation == 180);
    CHECK(second.userUnit == 2);
    // A crop box is clipped to the media box.
    CHECK(second.boxes[PrPdfBox_Crop] == PrRect{10, 10, 200, 50});
}

TEST_CASE("pdf document: a page's space is its crop box in points, turned as the page shows") {
    Loaded d(inherited());
    REQUIRE(d.document != nullptr);
    PrPdfPage first = prPdfDocumentPage(d.document, 0);
    // A quarter turn swaps the axes of the extent.
    CHECK(prPdfPageExtent(&first) == PrVec2{100, 200});
    // Default user space's top left, (0, 100), is the top right of a page turned a quarter clockwise, and its bottom
    // left is the top left.
    PrVec2 corner = mapped(first, PrVec2{0, 100});
    CHECK(corner.x == doctest::Approx(100));
    CHECK(corner.y == doctest::Approx(0));
    PrVec2 origin = mapped(first, PrVec2{0, 0});
    CHECK(origin.x == doctest::Approx(0));
    CHECK(origin.y == doctest::Approx(0));

    PrPdfPage second = prPdfDocumentPage(d.document, 1);
    // The crop box is 190 by 40 units of 2 points.
    CHECK(prPdfPageExtent(&second) == PrVec2{380, 80});
    // A half turn puts the crop box's bottom left at the top right.
    PrVec2 bottomLeft = mapped(second, PrVec2{10, 10});
    CHECK(bottomLeft.x == doctest::Approx(380));
    CHECK(bottomLeft.y == doctest::Approx(0));
}

TEST_CASE("pdf document: a page tree whose entry is misplaced is walked in the rebuilt revision") {
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.object(2, "<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>");
    b.object(3, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 10 20] >>");
    b.object(4, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 30 40] >>");
    // The second page's entry is a byte past where its object starts.
    b.offsets[4] += 1;
    b.finish();
    Loaded d(b.text);
    REQUIRE(d.document != nullptr);
    CHECK(prPdfFileRevision(d.file) == 1);
    REQUIRE(prPdfDocumentPageCount(d.document) == 2);
    PrPdfPage second = prPdfDocumentPage(d.document, 1);
    CHECK(prPdfPageExtent(&second).y == 40);
    CHECK(d.count(PrPdfDiagnosticKind_XrefRebuilt) == 1);
    CHECK(d.count(PrPdfDiagnosticKind_PageTreeDamaged) == 0);
}

TEST_CASE("pdf document: a page tree that loops or miscounts is walked once, and diagnosed") {
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    // The node lists itself among its kids, and a count that its kids do not have.
    b.object(2, "<< /Type /Pages /Kids [3 0 R 2 0 R 4 0 R] /Count 7 /MediaBox [0 0 10 10] >>");
    b.object(3, "<< /Type /Page /Parent 2 0 R >>");
    // A kid that is neither a page nor a node.
    b.object(4, "(not a page)");
    b.finish();
    Loaded d(b.text);
    REQUIRE(d.document != nullptr);
    CHECK(prPdfDocumentPageCount(d.document) == 1);
    CHECK(d.count(PrPdfDiagnosticKind_PageTreeDamaged) >= 2);
}

TEST_CASE("pdf document: a page without a media box is US Letter, and a rotation is a multiple of a quarter turn") {
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.object(2, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    b.object(3, "<< /Type /Page /Parent 2 0 R /Rotate -90 /MediaBox [0 0 0 5] >>");
    b.finish();
    Loaded d(b.text);
    REQUIRE(d.document != nullptr);
    PrPdfPage page = prPdfDocumentPage(d.document, 0);
    CHECK(page.boxes[PrPdfBox_Media] == PrRect{0, 0, 612, 792});
    CHECK(page.rotation == 270);
}

TEST_CASE("pdf document: pages written on their own keep what they inherit and what they reach, and no other page") {
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.object(2, "<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 /MediaBox [0 0 200 100] /Rotate 90 "
        "/Resources << /XObject << /X 6 0 R >> >> >>");
    b.object(3, "<< /Type /Page /Parent 2 0 R >>");
    b.object(4, "<< /Type /Pages /Parent 2 0 R /Kids [5 0 R] /Count 1 /Rotate 180 >>");
    // The page's link names the other page as its destination, and its own page as its parent.
    b.object(5, "<< /Type /Page /Parent 4 0 R /CropBox [10 10 300 50] /UserUnit 2 /Contents 8 0 R /Annots [7 0 R] >>");
    b.object(6, "(x)");
    b.object(7, "<< /Type /Annot /Subtype /Link /Rect [0 0 1 1] /P 5 0 R /Dest [3 0 R /Fit] >>");
    b.stream(8, "", "q Q");
    b.finish();
    Loaded source(b.text);
    REQUIRE(source.document != nullptr);

    Loaded one(writePages(source, {1}));
    REQUIRE(one.document != nullptr);
    CHECK(prPdfDiagnosticCount(one.diagnostics) == 0);
    REQUIRE(prPdfDocumentPageCount(one.document) == 1);
    PrPdfPage page = prPdfDocumentPage(one.document, 0);
    CHECK(page.rotation == 180);
    CHECK(page.userUnit == 2);
    CHECK(page.boxes[PrPdfBox_Media] == PrRect{0, 0, 200, 100});
    CHECK(page.boxes[PrPdfBox_Crop] == PrRect{10, 10, 200, 50});
    PrPdfValue x = prPdfDocumentFindResource(one.document, &page.resources, PrPdfResource_XObject, "X");
    REQUIRE(x.kind == PrPdfKind_String);
    CHECK(PrStringView{reinterpret_cast<const char*>(x.string), x.count} == "x");
    REQUIRE(page.contents.kind == PrPdfKind_Stream);
    CHECK(PrStringView{
        reinterpret_cast<const char*>(page.contents.stream->data.data),
        page.contents.stream->data.size,
    } == "q Q");
    // The link's parent is the written page, and its destination, the page that is not written, is null.
    PrPdfValue annots = pdfDocumentGet(one.file, page.dictionary, "Annots");
    PrPdfValue link = pdfDocumentItem(one.file, annots, 0);
    PrPdfValue parent = *prPdfDictionaryFind(&link, "P");
    CHECK(parent.kind == PrPdfKind_Reference);
    CHECK(parent.reference.number == page.object.number);
    PrPdfValue destination = pdfDocumentGet(one.file, link, "Dest");
    CHECK(pdfDocumentItem(one.file, destination, 0).kind == PrPdfKind_Null);

    // Pages are written in the order asked for.
    Loaded both(writePages(source, {1, 0}));
    REQUIRE(both.document != nullptr);
    REQUIRE(prPdfDocumentPageCount(both.document) == 2);
    CHECK(prPdfDocumentPage(both.document, 0).rotation == 180);
    CHECK(prPdfDocumentPage(both.document, 1).rotation == 90);
}

TEST_CASE("pdf document: the images that pages drew are kept for every draw, the least recently drawn forgotten first") {
    Loaded d(inherited());
    REQUIRE(d.document != nullptr);
    const PdfDocument& document = *d.document;
    uint8_t pixel[4] = {0, 0, 0, 255};
    const PrTextureSource* source = prTextureSourceCreateCopy(PrPixelView{pixel, 4, PrUVec2{1, 1}},
        PrPixelFormat_Rgba8, PrTextureAlpha_None);
    // Each image counts as a third of what the document keeps, by the extent that it gives.
    uint32_t side = uint32_t(kPdfDocumentImageBytes / 3 / 4);
    for (uint64_t key = 1; key <= 3; ++key)
        pdfDocumentKeepImage(document, PdfDocumentImage{.key = key, .source = source, .width = side, .height = 1});
    PdfDocumentImage found{};
    REQUIRE(pdfDocumentFindImage(document, 1, &found));
    CHECK(found.source == source);
    CHECK(found.width == side);
    prTextureSourceRelease(found.source);

    // A fourth forgets the image drawn least recently, which is the second now that the first was drawn again.
    pdfDocumentKeepImage(document, PdfDocumentImage{.key = 4, .source = source, .width = side, .height = 1});
    CHECK_FALSE(pdfDocumentFindImage(document, 2, &found));
    const uint64_t kept[] = {1, 3, 4};
    for (uint64_t key : kept) {
        REQUIRE(pdfDocumentFindImage(document, key, &found));
        prTextureSourceRelease(found.source);
    }
    CHECK(prTextureSourceReferences(source) == 4);
    prTextureSourceRelease(source);
}

TEST_CASE("pdf document: the outline is read in order, each item before its subtree, once, and found by page") {
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R /Outlines 10 0 R >>");
    b.object(2, "<< /Type /Pages /Kids [3 0 R 4 0 R 5 0 R 6 0 R] /Count 4 /MediaBox [0 0 200 300] >>");
    for (uint32_t i = 3; i <= 6; ++i)
        b.object(i, "<< /Type /Page /Parent 2 0 R >>");
    b.object(10, "<< /Type /Outlines /First 11 0 R /Last 16 0 R /Count 4 >>");
    b.object(11, "<< /Title (A) /Parent 10 0 R /Next 14 0 R /First 12 0 R /Last 13 0 R /Count 2 /Dest [4 0 R /XYZ 10 250 0] >>");
    b.object(12, "<< /Title (A.1) /Parent 11 0 R /Next 13 0 R /A << /S /GoTo /D [4 0 R /FitH 200] >> >>");
    b.object(13, "<< /Title (A.2) /Parent 11 0 R /Prev 12 0 R /Dest [4 0 R /Fit] >>");
    // A closed item, whose title is UTF-16BE, and whose child leads to a URI.
    b.object(14, "<< /Title <FEFF0042> /Parent 10 0 R /Prev 11 0 R /Next 16 0 R /First 15 0 R /Last 15 0 R /Count -1 "
        "/Dest [6 0 R /Fit] >>");
    b.object(15, "<< /Title (B.1) /Parent 14 0 R /A << /S /URI /URI (https://example.com/) >> >>");
    // An item that leads nowhere, whose Next loops back to the first.
    b.object(16, "<< /Title (C) /Parent 10 0 R /Prev 14 0 R /Next 11 0 R >>");
    b.finish();
    Loaded d(b.text);
    REQUIRE(d.document != nullptr);
    uint32_t count = 0;
    const PrPdfOutlineItem* items = prPdfDocumentOutline(d.document, &count);
    REQUIRE(count == 6);
    const char* titles[] = {"A", "A.1", "A.2", "B", "B.1", "C"};
    const uint32_t parents[] = {kPrPdfOutlineItemNone, 0, 0, kPrPdfOutlineItemNone, 3, kPrPdfOutlineItemNone};
    const uint32_t ends[] = {3, 2, 3, 5, 5, 6};
    for (uint32_t i = 0; i < count; ++i) {
        CHECK(items[i].title == titles[i]);
        CHECK(items[i].parent == parents[i]);
        CHECK(items[i].end == ends[i]);
        CHECK(items[i].depth == (parents[i] == kPrPdfOutlineItemNone ? 0u : 1u));
    }
    CHECK(items[0].open);
    CHECK_FALSE(items[3].open);
    CHECK(items[1].action.type == PrPdfActionType_GoTo);
    CHECK(items[1].action.destination.page == 1);
    CHECK(items[4].action.type == PrPdfActionType_URI);
    CHECK(items[4].action.uri == "https://example.com/");
    CHECK(items[5].action.type == PrPdfActionType_None);

    // A page's section is the first item that leads to it, or the last that leads to the nearest page before it.
    CHECK(prPdfDocumentOutlineItemAt(d.document, 0) == kPrPdfOutlineItemNone);
    CHECK(prPdfDocumentOutlineItemAt(d.document, 1) == 0);
    CHECK(prPdfDocumentOutlineItemAt(d.document, 2) == 2);
    CHECK(prPdfDocumentOutlineItemAt(d.document, 3) == 3);

    // The points that the destinations show at the top left, in the page's space.
    PrVec2 xyz = prPdfDestinationPoint(d.document, &items[0].action.destination);
    CHECK(xyz.x == doctest::Approx(10));
    CHECK(xyz.y == doctest::Approx(50));
    PrVec2 width = prPdfDestinationPoint(d.document, &items[1].action.destination);
    CHECK(prF32IsNan(width.x));
    CHECK(width.y == doctest::Approx(100));
    CHECK(prPdfDestinationPoint(d.document, &items[2].action.destination) == PrVec2{0, 0});
}

TEST_CASE("pdf document: a document without an outline has no items, and no page has a section") {
    Loaded d(inherited());
    REQUIRE(d.document != nullptr);
    uint32_t count = 1;
    CHECK(prPdfDocumentOutline(d.document, &count) == nullptr);
    CHECK(count == 0);
    CHECK(prPdfDocumentOutlineItemAt(d.document, 0) == kPrPdfOutlineItemNone);
}
