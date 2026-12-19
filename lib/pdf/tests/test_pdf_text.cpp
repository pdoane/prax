#include "pr/array.h"
#include "pr/pdf.h"
#include "pr/pdf_document.h"
#include "pr/pdf_text.h"
#include "pr/raw_string.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/text_geometry.h"
#include "pr/text_motion.h"
#include "pr/text_selection.h"

#include "pdf/src/pdf_text.h"
#include "pdf/tests/pdf_document_fixture.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// The text of a document read from `file`.
struct Read {
    Loaded loaded;
    PrPdfText* text = nullptr;
    PrTextGeometry geometry{};

    explicit Read(PrStringView file) : loaded(file) {
        REQUIRE(loaded.document != nullptr);
        text = prPdfTextCreate(loaded.document, loaded.diagnostics);
        geometry = prPdfTextGeometry(text);
    }
    ~Read() { prPdfTextDestroy(text); }
    Read(const Read&) = delete;
    Read& operator=(const Read&) = delete;

    String page(uint32_t index) {
        PrRawString read = prPdfTextPageString(text, index);
        String out(prRawStringView(&read));
        prRawStringReset(&read);
        return out;
    }

    // The text from `start` to `end`, as a copy gives it.
    String between(PrTextPosition start, PrTextPosition end) {
        PrRawString read = prTextRangeText(&geometry, start, end);
        String out(prRawStringView(&read));
        prRawStringReset(&read);
        return out;
    }

    // The position nearest the point (x, y) of page `index`'s space.
    PrTextPosition at(float x, float y, uint32_t index = 0) {
        PrVec2 origin = prPdfTextPageOrigin(text, index);
        PrTextPosition position{};
        REQUIRE(prTextPositionFromPoint(&geometry, PrVec2{origin.x + x, origin.y + y}, &position));
        return position;
    }

    // The line that holds `position`.
    PrTextLine line(PrTextPosition position) {
        PrTextLine out{};
        REQUIRE(geometry.line(geometry.context, position, PrTextStep_Same, &out));
        return out;
    }

    String nodeText(uint64_t node) { return String(geometry.nodeText(geometry.context, node)); }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("pdf text: characters that continue one another make a line, and a gap between them is a word space") {
    // Each character is 10 points wide. The 15 points between the words, and TJ's 3, are word spaces; TJ's half point
    // of kerning is not, and a space that shows is not doubled. The second line lies 12 points under the first, aligned
    // with it, in its block.
    Read read(textFile("BT /F 10 Tf 10 180 Td (Hello) Tj 65 0 Td (world) Tj ET "
        "BT /F 10 Tf 10 168 Td [(ab) -300 (cd) -50 (ef) ( gh)] TJ ET"));
    CHECK(read.page(0) == "Hello world\nab cdef gh");
    // The word space lies between the words, and a point in it is nearest one of its ends.
    PrTextPosition space = read.at(66, 15);
    CHECK(read.nodeText(space.node) == "Hello world");
    CHECK(space.offset == 5);
    CHECK(read.at(74, 15).offset == 6);
    PrTextLine line = read.line(space);
    CHECK(line.flow == PrTextFlow_HorizontalTb);
    CHECK(line.direction == PrTextDirection_Ltr);
    CHECK(line.bounds.left == doctest::Approx(10));
    CHECK(line.bounds.right == doctest::Approx(125));
}

TEST_CASE("pdf text: the columns of a page read one after the other, whatever order the content shows them in") {
    // The content shows each line of the left column and then the line beside it of the right.
    Read read(textFile("BT /F 10 Tf 10 180 Td (aaaa) Tj ET BT /F 10 Tf 110 180 Td (dddd) Tj ET "
        "BT /F 10 Tf 10 168 Td (bbbb) Tj ET BT /F 10 Tf 110 168 Td (eeee) Tj ET "
        "BT /F 10 Tf 10 156 Td (cccc) Tj ET BT /F 10 Tf 110 156 Td (ffff) Tj ET"));
    CHECK(read.page(0) == "aaaa\nbbbb\ncccc\n\ndddd\neeee\nffff");
    // A block above another reads first, though the content shows it last.
    Read stacked(textFile("BT /F 10 Tf 10 100 Td (body) Tj ET BT /F 10 Tf 10 180 Td (Title) Tj ET"));
    CHECK(stacked.page(0) == "Title\n\nbody");
}

TEST_CASE("pdf text: a tagged page reads in the order of its structure tree, and what no element holds after it") {
    // The content shows the second paragraph first, at the top, and a footer that no element holds. The first paragraph
    // has two sequences, on two lines.
    PrStringView content = "/P << /MCID 0 >> BDC BT /F 10 Tf 10 180 Td (Second) Tj ET EMC "
        "/Artifact BMC BT /F 10 Tf 10 10 Td (Footer) Tj ET EMC /P << /MCID 1 >> BDC BT /F 10 Tf 10 100 Td (First) Tj ET EMC "
        "/P << /MCID 2 >> BDC BT /F 10 Tf 10 88 Td (again) Tj ET EMC";
    String file = textFile(Span<const PrStringView>(&content, 1), simpleFont().view(), [](Builder& b) {
        b.object(6, "<< /Type /StructTreeRoot /K [7 0 R 8 0 R] >>");
        b.object(7, "<< /Type /StructElem /S /P /P 6 0 R /Pg 100 0 R /K [1 << /Type /MCR /MCID 2 >>] >>");
        b.object(8, "<< /Type /StructElem /S /P /P 6 0 R /Pg 100 0 R /K 0 >>");
    }, "/StructTreeRoot 6 0 R /MarkInfo << /Marked true >>");
    Read read(file);
    CHECK(read.page(0) == "First\nagain\n\nSecond\n\nFooter");
}

TEST_CASE("pdf text: a ToUnicode CMap gives the characters their text, and a ligature's text shares its place") {
    // f is the ligature fi, and a is é.
    PrStringView cmap = "/CIDInit /ProcSet findresource begin 12 dict begin begincmap /CMapName /Test def "
        "1 begincodespacerange <00> <FF> endcodespacerange 2 beginbfchar <66> <00660069> <61> <00E9> endbfchar "
        "endcmap CMapName currentdict /CMap defineresource pop end end";
    PrStringView content = "BT /F 10 Tf 10 180 Td (fa) Tj ET";
    Read read(textFile(Span<const PrStringView>(&content, 1), simpleFont("/ToUnicode 6 0 R").view(),
        [&](Builder& b) { b.stream(6, "", cmap); }));
    CHECK(read.page(0) == "fi\xc3\xa9");
    PrTextPosition start = read.at(11, 15);
    CHECK(start.offset == 0);
    CHECK(read.at(19, 15).offset == 2);
    CHECK(read.at(29, 15).offset == 4);
    // The i of the ligature covers the second half of its glyph.
    PrTextPosition i{.node = start.node, .offset = 1};
    PrTextPosition after{.node = start.node, .offset = 2};
    PrRect rect{};
    REQUIRE(prTextRangeRects(&read.geometry, i, after, &rect, 1) == 1);
    CHECK(rect.left == doctest::Approx(15));
    CHECK(rect.right == doctest::Approx(20));
}

TEST_CASE("pdf text: right-to-left text that the content shows from the left reads from the right") {
    // a, b and c are alef, bet and gimel. The content shows gimel, bet, alef from the left, as Hebrew shows.
    PrStringView cmap = "/CIDInit /ProcSet findresource begin 12 dict begin begincmap /CMapName /Test def "
        "1 begincodespacerange <00> <FF> endcodespacerange 1 beginbfrange <61> <63> <05D0> endbfrange "
        "endcmap CMapName currentdict /CMap defineresource pop end end";
    PrStringView content = "BT /F 10 Tf 10 180 Td (cba) Tj ET";
    Read read(textFile(Span<const PrStringView>(&content, 1), simpleFont("/ToUnicode 6 0 R").view(),
        [&](Builder& b) { b.stream(6, "", cmap); }));
    CHECK(read.page(0) == "\xd7\x90\xd7\x91\xd7\x92");
    // The text starts at the right.
    PrTextPosition right = read.at(39, 15);
    CHECK(right.offset == 0);
    CHECK(read.at(11, 15).offset == 6);
    CHECK(read.at(31, 15).offset == 2);
    CHECK(read.line(right).direction == PrTextDirection_Rtl);
}

TEST_CASE("pdf text: rotated lines and vertical writing read along their own direction") {
    // Text that runs up the page, down it, and at 45 degrees.
    Read up(textFile("BT /F 10 Tf 0 1 -1 0 100 20 Tm (Up) Tj ET"));
    CHECK(up.page(0) == "Up");
    PrTextPosition u = up.at(96, 168);
    CHECK(u.offset == 1);
    CHECK(up.line(u).flow == PrTextFlow_SidewaysLr);

    Read down(textFile("BT /F 10 Tf 0 -1 1 0 150 180 Tm (Down) Tj ET"));
    CHECK(down.page(0) == "Down");
    PrTextPosition d = down.at(154, 33);
    CHECK(d.offset == 1);
    CHECK(down.line(d).flow == PrTextFlow_VerticalRl);

    Read slanted(textFile("BT /F 10 Tf 0.7071 0.7071 -0.7071 0.7071 20 20 Tm (Slanted text) Tj ET"));
    CHECK(slanted.page(0) == "Slanted text");

    // A composite font of vertical writing: each character a thousandth of the size per unit down from the one before.
    PrStringView cmap = "/CIDInit /ProcSet findresource begin 12 dict begin begincmap /CMapName /Test def "
        "1 begincodespacerange <0000> <FFFF> endcodespacerange 1 beginbfrange <0001> <0003> <3042> endbfrange "
        "endcmap CMapName currentdict /CMap defineresource pop end end";
    PrStringView content = "BT /F 10 Tf 100 180 Td <000100020003> Tj ET";
    Read vertical(textFile(Span<const PrStringView>(&content, 1),
        "<< /Type /Font /Subtype /Type0 /BaseFont /V /Encoding /Identity-V /DescendantFonts [6 0 R] "
            "/ToUnicode 7 0 R >>", [&](Builder& b) {
                b.object(6, "<< /Type /Font /Subtype /CIDFontType2 /BaseFont /V /CIDSystemInfo << /Registry (Adobe) "
                    "/Ordering (Identity) /Supplement 0 >> /DW 1000 >>");
                b.stream(7, "", cmap);
            }));
    CHECK(vertical.page(0) == "\xe3\x81\x82\xe3\x81\x83\xe3\x81\x84");
    PrTextPosition v = vertical.at(100, 32);
    CHECK(v.offset == 3);
    CHECK(vertical.line(v).flow == PrTextFlow_VerticalRl);
}

TEST_CASE("pdf text: a word, a drag and a copy select the page's text through the geometry") {
    Read read(textFile("BT /F 10 Tf 10 180 Td (Hello) Tj 65 0 Td (world) Tj ET BT /F 10 Tf 10 168 Td (second line) Tj ET"));
    PrVec2 origin = prPdfTextPageOrigin(read.text, 0);
    PrTextSelection word{};
    REQUIRE(prTextSelectionAtPoint(&read.geometry, PrVec2{origin.x + 95, origin.y + 15}, PrTextUnit_Word, &word));
    PrTextPosition start{};
    PrTextPosition end{};
    prTextSelectionRange(&read.geometry, word, &start, &end);
    CHECK(read.between(start, end) == "world");
    // A drag from the word to the next line takes whole words.
    PrTextSelection dragged{};
    REQUIRE(prTextSelectionExtendToPoint(&read.geometry, word, PrVec2{origin.x + 25, origin.y + 27}, PrTextUnit_Word,
        &dragged));
    prTextSelectionRange(&read.geometry, dragged, &start, &end);
    CHECK(read.between(start, end) == "world\nsecond");
    PrRect rects[4];
    CHECK(prTextRangeRects(&read.geometry, start, end, rects, 4) == 2);
    CHECK(rects[0].left == doctest::Approx(75));
    CHECK(rects[1].right == doctest::Approx(70));
}

TEST_CASE("pdf text: a long document keeps the text of the pages read last, and reads any other again") {
    constexpr uint32_t kPages = kPdfTextPagesKept + 6;
    Array<String> contents;
    Array<PrStringView> pages;
    for (uint32_t i = 0; i < kPages; ++i) {
        String content("BT /F 10 Tf 10 180 Td (p");
        content.append(decimal(i)).append(") Tj ET");
        contents.push(content);
    }
    for (const String& content : contents)
        pages.push(content.view());
    Read read(textFile(Span<const PrStringView>(pages.data(), uint32_t(pages.count())), simpleFont().view(),
        [](Builder&) {}));
    for (uint32_t i = 0; i < kPages; ++i)
        CHECK(read.page(i) == String("p").append(decimal(i)));
    CHECK(!prPdfTextPageIsRead(read.text, 0));
    CHECK(prPdfTextPageIsRead(read.text, kPages - 1));
    CHECK(read.page(0) == "p0");
    // A copy of every page reads each as it goes.
    PrTextPosition first = read.at(10, 15, 0);
    PrTextPosition last = read.at(30, 15, kPages - 1);
    String all = read.between(first, PrTextPosition{.node = last.node, .offset = 3});
    CHECK(prStringStartsWith(all.view(), "p0\n\np1\n\n"));
    CHECK(prStringEndsWith(all.view(), String("\n\np").append(decimal(kPages - 1)).view()));
}

TEST_CASE("pdf text: pages stack in the geometry's space, and the text runs from one to the next") {
    PrStringView pages[2] = {"BT /F 10 Tf 10 180 Td (one) Tj ET", "BT /F 10 Tf 10 180 Td (two) Tj ET"};
    Read read(textFile(Span<const PrStringView>(pages, 2), simpleFont().view(), [](Builder&) {}));
    CHECK(prPdfTextPageOrigin(read.text, 1).y == doctest::Approx(200));
    CHECK(prPdfTextPageAt(read.text, PrVec2{0, 250}) == 1);
    PrTextPosition two = read.at(15, 15, 1);
    CHECK(prPdfTextNodePage(two.node) == 1);
    PrTextPosition one = read.at(10, 15, 0);
    PrTextPosition last{.node = two.node, .offset = 3};
    CHECK(read.between(one, last) == "one\n\ntwo");
    // Motion runs across the pages.
    float goal = 0;
    bool hasGoal = false;
    PrTextPosition end = prTextMotionMove(&read.geometry, one, PrTextMotion_TextEnd, &goal, &hasGoal);
    CHECK(end.node == two.node);
    CHECK(end.offset == 3);
}

TEST_CASE("pdf text: the pages that Prince made read as their documents do") {
    // A letter: its paragraphs are blocks, and its lines keep the spaces between their words.
    Array<uint8_t> letter = readFile(PR_PDFS_DIR "/letter.pdf");
    Read read(PrStringView{reinterpret_cast<const char*>(letter.data()), letter.count()});
    String text = read.page(0);
    CHECK(prStringStartsWith(text.view(), "Campaign for Better Typography\nBaskerville\n\nMay 25, 2005"));
    CHECK(prStringContains(text.view(), "Dear Mr. Grapher,\n\nWe write you this letter to inform you that Prince "
        "comes with some embedded font\nfamilies:\n\n"));
    CHECK(prStringEndsWith(text.view(), "Sincerely,\n\nBo Doni"));

    // A paper set in two columns: the left column reads to its foot before the right one starts, and a figure's caption
    // reads between the paragraphs around it.
    Array<uint8_t> usenix = readFile(PR_PDFS_DIR "/usenix.pdf");
    Read paper(PrStringView{reinterpret_cast<const char*>(usenix.data()), usenix.count()});
    String first = paper.page(0);
    CHECK(prStringStartsWith(first.view(), "USENIX Example Paper\n\nPekka Nikander\nAalto University"));
    size_t left = prStringFind(first.view(), "Section 2 gives a brief overview of related work,");
    size_t right = prStringFind(first.view(), "2.1 Word and LaTeX templates\nThe USENIX website includes");
    size_t caption = prStringFind(first.view(), "\n\nFigure 1: This figure is showed for illustrational purpos-");
    CHECK(left < right);
    CHECK(right < caption);
    CHECK(caption != first.view().size);
}
