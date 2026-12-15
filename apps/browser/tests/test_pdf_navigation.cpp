#include "pr/blob.h"
#include "pr/pdf_file.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "apps/browser/pdf_navigation.h"
#include "tools/harness/harness_codecs.h"

#include "tools/harness/test.h"

using namespace browser;
using namespace harness;

namespace {

// A PDF read from its text, whose objects the reader finds without a cross-reference table.
struct Read {
    PrPdfFile* PR_NULLABLE file = nullptr;
    PrPdfDocument* PR_NULLABLE document = nullptr;

    explicit Read(PrStringView text) {
        const PrBlob* blob = prBlobCopy(prStringBytes(text));
        if (prPdfFileCreate(blob, harnessCompress(), nullptr, &file) == PrStatus_Ok)
            prPdfDocumentCreate(file, nullptr, &document);
        prBlobRelease(blob);
    }
    ~Read() {
        prPdfDocumentDestroy(document);
        prPdfFileDestroy(file);
    }
    Read(const Read&) = delete;
    Read& operator=(const Read&) = delete;
};

// Six pages, and an outline of two sections of two items each, the second closed, after an item that leads to no page:
//
//   0 Front           page 1
//   1 Part One        page 2, open
//   2   Chapter 1     page 2
//   3   Chapter 2     page 4
//   4 Part Two        page 5, closed
//   5   Chapter 3     page 6
String outlined() {
    String text("%PDF-1.7\n");
    auto object = [&](uint32_t number, PrStringView body) {
        text.append(format("{} 0 obj\n{}\nendobj\n", number, body));
    };
    object(1, "<< /Type /Catalog /Pages 2 0 R /Outlines 20 0 R >>");
    object(2, "<< /Type /Pages /Kids [3 0 R 4 0 R 5 0 R 6 0 R 7 0 R 8 0 R] /Count 6 /MediaBox [0 0 100 100] >>");
    for (uint32_t i = 3; i <= 8; ++i)
        object(i, "<< /Type /Page /Parent 2 0 R >>");
    object(20, "<< /Type /Outlines /First 21 0 R /Last 24 0 R /Count 3 >>");
    object(21, "<< /Title (Front) /Parent 20 0 R /Next 22 0 R /Dest [3 0 R /Fit] >>");
    object(22, "<< /Title (Part One) /Parent 20 0 R /Prev 21 0 R /Next 24 0 R /First 23 0 R /Last 25 0 R /Count 2 "
        "/Dest [4 0 R /Fit] >>");
    object(23, "<< /Title (Chapter 1) /Parent 22 0 R /Next 25 0 R /Dest [4 0 R /Fit] >>");
    object(25, "<< /Title (Chapter 2) /Parent 22 0 R /Prev 23 0 R /Dest [6 0 R /Fit] >>");
    object(24, "<< /Title (Part Two) /Parent 20 0 R /Prev 22 0 R /First 26 0 R /Last 26 0 R /Count -1 /Dest [7 0 R /Fit] >>");
    object(26, "<< /Title (Chapter 3) /Parent 24 0 R /Dest [8 0 R /Fit] >>");
    text.append("trailer\n<< /Root 1 0 R >>\n%%EOF\n");
    return text;
}

// Returns the items that the rows show.
Array<uint32_t> shown(const OutlineRows& outline) {
    Array<uint32_t> items;
    for (uint32_t item : outline.rowItems)
        items.push(item);
    return items;
}

} // namespace

TEST_CASE("an outline shows its items open as the PDF says, and keeps what the reader opens for the same PDF") {
    Read d(outlined());
    REQUIRE(d.document != nullptr);
    OutlineRows outline;
    outlineRowsShow(outline, d.document);
    REQUIRE(outline.itemCount == 6);
    CHECK(shown(outline) == Array<uint32_t>({0, 1, 2, 3, 4}));
    REQUIRE(outline.rows.count() == 5);
    CHECK_FALSE(outline.rows[0].hasChildren);
    CHECK(outline.rows[1].hasChildren);
    CHECK(outline.rows[1].open);
    CHECK(outline.rows[2].depth == 1);
    CHECK(outline.rows[4].hasChildren);
    CHECK_FALSE(outline.rows[4].open);

    // Closing Part One hides its chapters; opening Part Two shows Chapter 3.
    outlineRowsFold(outline, 1, false);
    CHECK(shown(outline) == Array<uint32_t>({0, 1, 4}));
    outlineRowsFold(outline, 2, true);
    CHECK(shown(outline) == Array<uint32_t>({0, 1, 4, 5}));
    CHECK(outline.rows[2].open);
    outlineRowsShow(outline, d.document);
    CHECK(shown(outline) == Array<uint32_t>({0, 1, 4, 5}));

    // No document shows no rows.
    outlineRowsShow(outline, nullptr);
    CHECK(outline.rows.isEmpty());
    CHECK(outlineRowsSectionRow(outline, 0) == kPrKitRowNone);
}

TEST_CASE("the section of a page is the row of its item, or of the closed item that hides it") {
    Read d(outlined());
    REQUIRE(d.document != nullptr);
    OutlineRows outline;
    outlineRowsShow(outline, d.document);
    CHECK(outlineRowsSectionRow(outline, 0) == 0);
    // Part One and Chapter 1 lead to the second page, and the first of them is its section.
    CHECK(outlineRowsSectionRow(outline, 1) == 1);
    // The third page is in Part One, the section of the page before it, whose last item is Chapter 1.
    CHECK(outlineRowsSectionRow(outline, 2) == 2);
    CHECK(outlineRowsSectionRow(outline, 3) == 3);
    CHECK(outlineRowsSectionRow(outline, 4) == 4);
    // Chapter 3 hides in the closed Part Two, which shows in its place, until Part Two opens.
    CHECK(outlineRowsSectionRow(outline, 5) == 4);
    outlineRowsFold(outline, 4, true);
    CHECK(outlineRowsSectionRow(outline, 5) == 5);
    outlineRowsFold(outline, 1, false);
    CHECK(outlineRowsSectionRow(outline, 3) == 1);
    // An item shows in its own row, or a closed ancestor stands in for it.
    CHECK(outlineRowsItemRow(outline, 2) == 1);
    CHECK(outlineRowsItemRow(outline, 5) == 3);
    CHECK(outlineRowsItemRow(outline, kPrPdfOutlineItemNone) == kPrKitRowNone);
}

TEST_CASE("the page field names a page by its number, and past the last page names the last") {
    uint32_t index = 99;
    CHECK(pageFieldParse("1", 10, &index));
    CHECK(index == 0);
    CHECK(pageFieldParse(" 7 ", 10, &index));
    CHECK(index == 6);
    CHECK(pageFieldParse("10", 10, &index));
    CHECK(index == 9);
    CHECK(pageFieldParse("4000000000000", 10, &index));
    CHECK(index == 9);
    index = 99;
    CHECK_FALSE(pageFieldParse("0", 10, &index));
    CHECK_FALSE(pageFieldParse("", 10, &index));
    CHECK_FALSE(pageFieldParse("  ", 10, &index));
    CHECK_FALSE(pageFieldParse("3a", 10, &index));
    CHECK_FALSE(pageFieldParse("-3", 10, &index));
    CHECK_FALSE(pageFieldParse("1 2", 10, &index));
    CHECK_FALSE(pageFieldParse("1", 0, &index));
    CHECK(index == 99);
}
