#include "pr/array.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/pdf.h"
#include "pr/pdf_document.h"
#include "pr/pdf_semantics.h"
#include "pr/pdf_text.h"
#include "pr/raw_string.h"
#include "pr/semantic.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "pdf/tests/pdf_builder.h"
#include "pdf/tests/pdf_document_fixture.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// The semantics of a document read from `file`.
struct Semantics {
    Loaded loaded;
    PrPdfText* text = nullptr;
    PrPdfSemantics* semantics = nullptr;
    PrSemanticTree* tree = nullptr;

    explicit Semantics(PrStringView file) : loaded(file) {
        REQUIRE(loaded.document != nullptr);
        text = prPdfTextCreate(loaded.document, loaded.diagnostics);
        semantics = prPdfSemanticsCreate(text);
        tree = prPdfSemanticsTree(semantics);
    }
    ~Semantics() {
        prPdfSemanticsDestroy(semantics);
        prPdfTextDestroy(text);
    }
    Semantics(const Semantics&) = delete;
    Semantics& operator=(const Semantics&) = delete;

    // Reads every page, and returns the tree as an agent reads it.
    String outline() {
        for (uint32_t page = 1; page <= prSemanticTreePageCount(tree); ++page)
            prSemanticTreeReadPage(tree, page);
        PrRawString out = prRawStringEmpty();
        PrSemanticWriteDesc desc{.root = kPrSemanticRoot, .flags = 0};
        prSemanticTreeWriteOutline(tree, &desc, &out);
        String result(prRawStringView(&out));
        prRawStringReset(&out);
        return result;
    }

    // Returns the first node of `role` whose name is `name`, or whatever its name if `name` is empty.
    PrSemanticNode find(PrSemanticRole role, PrStringView name = {}) {
        PrSemanticNode found = kPrSemanticNodeNone;
        PrSemanticQuery query{.role = role, .name = name};
        prSemanticTreeFind(tree, kPrSemanticRoot, &query, &found);
        return found;
    }

    PrSemanticNodeDesc desc(PrSemanticNode node) { return prSemanticTreeNodeDesc(tree, node); }

    // Returns the first node of `role` whose first key shows `shown`, apart from the space of a line's end, or
    // kPrSemanticNodeNone.
    PrSemanticNode showing(PrSemanticRole role, PrStringView shown) {
        for (PrSemanticNode node : all(role)) {
            if (prSemanticTreeItemCount(tree, node) != 0 && prStringTrim(prSemanticTreeItem(tree, node, 0).text) == shown)
                return node;
        }
        return kPrSemanticNodeNone;
    }

    // Returns the nodes of `role`, in the order that the tree holds them.
    Array<PrSemanticNode> all(PrSemanticRole role) {
        Array<PrSemanticNode> found;
        for (PrSemanticNode node = 0; node < prSemanticTreeNodeCount(tree); ++node) {
            if (desc(node).role == role)
                found.push(node);
        }
        return found;
    }
};

// A line of text at (x, y) of a page's default user space, in the sequence `mcid` tagged `tag`.
String shown(PrStringView tag, uint32_t mcid, uint32_t x, uint32_t y, PrStringView text) {
    return format("/{} << /MCID {} >> BDC BT /F 10 Tf {} {} Td ({}) Tj ET EMC\n", tag, mcid, x, y, text);
}

// A tagged document of two pages: a heading, a paragraph with a link to the second page, a figure, a custom type that
// the role map maps and one that it does not, a section that a custom name maps to, holding headings without a level
// and of a deep level, a description list, a table, a formula, a Private element and an artifact, and an outline.
String taggedFile() {
    String first;
    first.append(shown("H1", 0, 10, 180, "Title")).append(shown("P", 1, 10, 160, "Hello"));
    first.append(shown("Link", 2, 10, 140, "Go")).append("/Figure << /MCID 3 >> BDC 0 0 1 rg 10 80 20 20 re f EMC\n");
    first.append(shown("Comment", 4, 10, 60, "Aside")).append("/Artifact BMC BT /F 10 Tf 10 10 Td (Footer) Tj ET EMC\n");
    first.append(shown("Remark", 5, 10, 40, "Remark"));
    String second;
    second.append(shown("H", 0, 10, 180, "Chapter")).append(shown("H", 1, 10, 165, "Part"));
    second.append(shown("H12", 2, 10, 150, "Deep")).append(shown("Lbl", 3, 10, 130, "Term"));
    second.append(shown("LBody", 4, 60, 130, "Meaning")).append(shown("TH", 5, 10, 110, "Q1"));
    second.append(shown("TD", 6, 60, 110, "10")).append(shown("TH", 7, 10, 95, "West"));
    second.append(shown("TD", 8, 60, 95, "20")).append(shown("Formula", 9, 10, 75, "x"));
    second.append(shown("P", 10, 10, 60, "Hidden")).append(shown("Link", 11, 10, 40, "Web"));
    PrStringView contents[2] = {first.view(), second.view()};
    PrStringView annotations[2] = {"/Annots [60 0 R]", "/Annots [61 0 R]"};
    return textFile(Span<const PrStringView>(contents, 2), simpleFont().view(), [](Builder& b) {
        b.object(6, "<< /Type /StructTreeRoot /K 7 0 R /RoleMap << /Comment /Note /Chapter /Sect >> "
            "/ClassMap << /Boxed << /O /Layout /BBox [10 80 30 100] >> >> >>");
        b.object(7, "<< /Type /StructElem /S /Document /P 6 0 R /Lang (en) "
            "/K [8 0 R 9 0 R 11 0 R 12 0 R 13 0 R 14 0 R 15 0 R 16 0 R 30 0 R 40 0 R 50 0 R 51 0 R 52 0 R] >>");
        b.object(8, "<< /Type /StructElem /S /H1 /P 7 0 R /Pg 100 0 R /K 0 >>");
        b.object(9, "<< /Type /StructElem /S /P /P 7 0 R /Pg 100 0 R /K [1 10 0 R] >>");
        b.object(10, "<< /Type /StructElem /S /Link /P 9 0 R /Pg 100 0 R /K [2 << /Type /OBJR /Obj 60 0 R >>] >>");
        b.object(11, "<< /Type /StructElem /S /Figure /P 7 0 R /Pg 100 0 R /Alt (A square) /C /Boxed /K 3 >>");
        b.object(12, "<< /Type /StructElem /S /Comment /P 7 0 R /Pg 100 0 R /K 4 >>");
        b.object(13, "<< /Type /StructElem /S /Mystery /P 7 0 R /Pg 100 0 R /ActualText (Puzzle) >>");
        b.object(14, "<< /Type /StructElem /S /Artifact /P 7 0 R /Pg 100 0 R >>");
        b.object(15, "<< /Type /StructElem /S /Remark /NS 71 0 R /P 7 0 R /Pg 100 0 R /K 5 >>");
        // A section that holds a heading without a level, and a section within it with its own.
        b.object(16, "<< /Type /StructElem /S /Chapter /P 7 0 R /Pg 102 0 R /K [17 0 R 18 0 R] >>");
        b.object(17, "<< /Type /StructElem /S /H /P 16 0 R /Pg 102 0 R /K 0 >>");
        b.object(18, "<< /Type /StructElem /S /Sect /P 16 0 R /Pg 102 0 R /K [19 0 R 20 0 R] >>");
        b.object(19, "<< /Type /StructElem /S /H /P 18 0 R /Pg 102 0 R /K 1 >>");
        b.object(20, "<< /Type /StructElem /S /H12 /P 18 0 R /Pg 102 0 R /K 2 >>");
        // A description list.
        b.object(30, "<< /Type /StructElem /S /L /P 7 0 R /Pg 102 0 R /A << /O /List /ListNumbering /Description >> "
            "/K 31 0 R >>");
        b.object(31, "<< /Type /StructElem /S /LI /P 30 0 R /Pg 102 0 R /K [32 0 R 33 0 R] >>");
        b.object(32, "<< /Type /StructElem /S /Lbl /P 31 0 R /Pg 102 0 R /K 3 >>");
        b.object(33, "<< /Type /StructElem /S /LBody /P 31 0 R /Pg 102 0 R /K 4 >>");
        // A table of two rows: a header cell of its column, whose ID a data cell's Headers names, and one of its row.
        b.object(40, "<< /Type /StructElem /S /Table /P 7 0 R /Pg 102 0 R /A << /O /Table /Summary (Sales) >> "
            "/K [41 0 R 44 0 R] >>");
        b.object(41, "<< /Type /StructElem /S /TR /P 40 0 R /Pg 102 0 R /K [42 0 R 43 0 R] >>");
        b.object(42, "<< /Type /StructElem /S /TH /P 41 0 R /Pg 102 0 R /ID (q1) /K 5 >>");
        b.object(43, "<< /Type /StructElem /S /TD /P 41 0 R /Pg 102 0 R /A << /O /Table /Headers [(q1)] >> /K 6 >>");
        b.object(44, "<< /Type /StructElem /S /TR /P 40 0 R /Pg 102 0 R /K [45 0 R 46 0 R] >>");
        b.object(45, "<< /Type /StructElem /S /TH /P 44 0 R /Pg 102 0 R /K 7 >>");
        b.object(46, "<< /Type /StructElem /S /TD /P 44 0 R /Pg 102 0 R /K 8 >>");
        b.object(50, "<< /Type /StructElem /S /Formula /P 7 0 R /Pg 102 0 R /Alt (x squared) /K 9 >>");
        b.object(51, "<< /Type /StructElem /S /Private /P 7 0 R /Pg 102 0 R "
            "/K << /Type /StructElem /S /P /Pg 102 0 R /K 10 >> >>");
        b.object(52, "<< /Type /StructElem /S /Link /P 7 0 R /Pg 102 0 R /K [11 << /Type /OBJR /Obj 61 0 R >>] >>");
        // The link to the second page, and the link to a URI.
        b.object(60, "<< /Type /Annot /Subtype /Link /Rect [10 135 40 150] /Dest [102 0 R /XYZ 0 150 null] "
            "/StructParent 2 /P 100 0 R >>");
        b.object(61, "<< /Type /Annot /Subtype /Link /Rect [10 35 40 50] /A << /S /URI /URI (https://example.com/) >> "
            "/StructParent 3 /P 102 0 R >>");
        // PDF 2.0's namespace, and one of the document's own, whose Remark maps to PDF 2.0's Aside.
        b.object(70, "<< /Type /Namespace /NS (http://iso.org/pdf2/ssn) >>");
        b.object(71, "<< /Type /Namespace /NS (http://example.com/ns) /RoleMapNS << /Remark [/Aside 70 0 R] >> >>");
        // The outline: an item that fits the second page's width, and within it one that a named destination leads to.
        b.object(80, "<< /Type /Outlines /First 81 0 R /Last 81 0 R /Count 2 >>");
        b.object(81, "<< /Title (Chapter) /Parent 80 0 R /Dest [102 0 R /FitH 150] /First 82 0 R /Last 82 0 R /Count 1 >>");
        b.object(82, "<< /Title (Sales) /Parent 81 0 R /Dest (sales) >>");
        b.object(83, "<< /Dests << /Names [(sales) [102 0 R /XYZ 10 110 0]] >> >>");
    }, "/StructTreeRoot 6 0 R /MarkInfo << /Marked true >> /Lang (en) /Outlines 80 0 R /Names 83 0 R",
        Span<const PrStringView>(annotations, 2));
}

// A document of one empty page whose information dictionary is `info`, and whose metadata stream, if `xmp` is not
// empty, is the XMP packet `xmp`.
String titledFile(PrStringView info, PrStringView xmp) {
    Builder b;
    b.object(1, xmp.size != 0 ? "<< /Type /Catalog /Pages 2 0 R /Metadata 5 0 R >>" : "<< /Type /Catalog /Pages 2 0 R >>");
    b.object(2, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    b.object(3, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] >>");
    b.object(4, info);
    if (xmp.size != 0)
        b.stream(5, "/Type /Metadata /Subtype /XML", xmp);
    String trailer("<< /Size ");
    trailer.append(decimal(b.offsets.count())).append(" /Root 1 0 R /Info 4 0 R >>");
    b.end(b.table(trailer));
    return b.text;
}

// An XMP packet whose dc:title is `items`.
String xmpTitle(PrStringView items) {
    String xmp("<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
        "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:title>");
    xmp.append(items).append("</dc:title></rdf:Description></rdf:RDF></x:xmpmeta>\n<?xpacket end=\"w\"?>");
    return xmp;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("pdf semantics: a tagged document's structure maps to roles, and its pages' text fills it in") {
    Semantics s(taggedFile());
    CHECK(prPdfSemanticsTagged(s.semantics));
    // The structure tree root's one Document element is the document, the tree's root.
    CHECK(s.outline() == "document\n"
        "  heading 1\n"
        "    \"Title\"\n"
        "  paragraph\n"
        "    \"Hello\"\n"
        "    link\n"
        "      \"Go\"\n"
        "  image \"A square\" p1:10,100 20x20\n"
        "  note\n"
        "    \"Aside\"\n"
        "  generic\n"
        "  complementary\n"
        "    \"Remark\"\n"
        "  region \"Chapter\"\n"
        "    heading 1\n"
        "      \"Chapter\"\n"
        "    region \"Part\"\n"
        "      heading 2\n"
        "        \"Part\"\n"
        "      heading 12\n"
        "        \"Deep\"\n"
        "  list\n"
        "    listitem\n"
        "      term\n"
        "        \"Term\"\n"
        "      definition\n"
        "        \"Meaning\"\n"
        "  table\n"
        "    row\n"
        "      columnheader\n"
        "        \"Q1\"\n"
        "      cell\n"
        "        \"10\"\n"
        "    row\n"
        "      rowheader\n"
        "        \"West\"\n"
        "      cell\n"
        "        \"20\"\n"
        "  math \"x squared\"\n"
        "    \"x\"\n"
        "  generic\n"
        "    \"Hidden\"\n"
        "  link\n"
        "    \"Web\"\n"
        "  navigation \"Outline\"\n"
        "    list\n"
        "      listitem\n"
        "        link \"Chapter\"\n"
        "        list\n"
        "          listitem\n"
        "            link \"Sales\"\n");
}

TEST_CASE("pdf semantics: an element's attributes and its type's names say what a reader needs beyond its role") {
    Semantics s(taggedFile());
    s.outline();
    PrSemanticNodeDesc root = s.desc(kPrSemanticRoot);
    CHECK(root.role == PrSemanticRole_Document);
    CHECK(prSemanticNodeStructureName(&root) == "Document");
    CHECK(root.language == "en");

    // Headings keep their types: a level of any depth, and H without one, whose level its sections give.
    PrSemanticNodeDesc deep = s.desc(s.showing(PrSemanticRole_Heading, "Deep"));
    CHECK(prSemanticNodeStructureName(&deep) == "H12");
    PrSemanticNodeDesc chapter = s.desc(s.showing(PrSemanticRole_Heading, "Chapter"));
    CHECK(prSemanticNodeStructure(&chapter) == PrSemanticStructure_H);
    CHECK(chapter.level == 1);

    // A custom type that the role map maps keeps its name beside its standard type; one that maps to none is generic.
    PrSemanticNodeDesc note = s.desc(s.find(PrSemanticRole_Note));
    CHECK(note.structure == PrSemanticStructure_Note);
    CHECK(note.typeName == "Comment");
    PrSemanticNodeDesc aside = s.desc(s.find(PrSemanticRole_Complementary));
    CHECK(aside.structure == PrSemanticStructure_Aside);
    CHECK(aside.typeName == "Remark");
    PrSemanticNode mystery = kPrSemanticNodeNone;
    for (PrSemanticNode node = 0; node < prSemanticTreeNodeCount(s.tree); ++node) {
        if (s.desc(node).typeName == "Mystery")
            mystery = node;
    }
    REQUIRE(mystery != kPrSemanticNodeNone);
    CHECK(s.desc(mystery).role == PrSemanticRole_Generic);
    CHECK(s.desc(mystery).structure == PrSemanticStructure_NonStruct);
    CHECK(s.desc(mystery).actualText == "Puzzle");
    // A section that a custom name maps to is a section.
    PrSemanticNodeDesc section = s.desc(s.find(PrSemanticRole_Region, "Chapter"));
    CHECK(section.structure == PrSemanticStructure_Sect);
    CHECK(section.typeName == "Chapter");

    // A figure's Alt names it, and its class's layout attributes bound it, on its page, which runs downward from the
    // top.
    PrSemanticNodeDesc figure = s.desc(s.find(PrSemanticRole_Image));
    CHECK(figure.page == 1);
    CHECK(figure.bounds.left == doctest::Approx(10));
    CHECK(figure.bounds.top == doctest::Approx(100));
    CHECK(figure.bounds.bottom == doctest::Approx(120));

    // A table's summary describes it; a header cell's scope comes from its place; a cell's Headers name its headers.
    PrSemanticNode table = s.find(PrSemanticRole_Table);
    CHECK(s.desc(table).description == "Sales");
    PrSemanticNode q1 = s.find(PrSemanticRole_ColumnHeader);
    CHECK(s.desc(q1).headerScope == PrSemanticScope_Column);
    CHECK(s.desc(s.find(PrSemanticRole_RowHeader)).headerScope == PrSemanticScope_Row);
    uint32_t count = 0;
    const PrSemanticNode* headers = prSemanticTreeNodeHeaders(s.tree, s.find(PrSemanticRole_Cell), &count);
    REQUIRE(count == 1);
    CHECK(headers[0] == q1);

    // A Private element holds its descendants' content as its own.
    PrSemanticNode hidden = kPrSemanticNodeNone;
    for (PrSemanticNode node = 0; node < prSemanticTreeNodeCount(s.tree); ++node) {
        if (s.desc(node).structure == PrSemanticStructure_Private)
            hidden = node;
    }
    REQUIRE(hidden != kPrSemanticNodeNone);
    REQUIRE(prSemanticTreeItemCount(s.tree, hidden) == 1);
    CHECK(prSemanticTreeItem(s.tree, hidden, 0).node == kPrSemanticNodeNone);
    CHECK(prSemanticTreeItem(s.tree, hidden, 0).text == "Hidden ");
}

TEST_CASE("pdf semantics: links lead to a page and a position on it, by name too, or to a URI") {
    Semantics s(taggedFile());
    s.outline();
    // The link's destination is the top left of the second page's visible part that its XYZ names, in the page's space:
    // 150 points up a page 200 points high is 50 down.
    PrSemanticNode go = s.find(PrSemanticRole_Link);
    PrSemanticNodeDesc link = s.desc(go);
    CHECK(link.uri.size == 0);
    CHECK(link.destination.page == 2);
    CHECK(link.destination.point.x == doctest::Approx(0));
    CHECK(link.destination.point.y == doctest::Approx(50));
    // Its annotation is a key of its own, which its rectangle bounds.
    uint32_t items = prSemanticTreeItemCount(s.tree, go);
    REQUIRE(items == 2);
    PrSemanticItem annotation = prSemanticTreeItem(s.tree, go, 1);
    CHECK(annotation.key == prPdfAnnotationKey(60));
    CHECK(annotation.page == 1);
    CHECK(annotation.bounds.top == doctest::Approx(50));
    CHECK(annotation.bounds.bottom == doctest::Approx(65));
    // Its text's key is on its page, where its text shows.
    PrSemanticItem text = prSemanticTreeItem(s.tree, go, 0);
    CHECK(text.text == "Go ");
    CHECK(text.page == 1);
    CHECK(text.bounds.left == doctest::Approx(10));

    Array<PrSemanticNode> links = s.all(PrSemanticRole_Link);
    REQUIRE(links.count() == 4);
    PrSemanticNodeDesc web = s.desc(links[1]);
    CHECK(web.uri == "https://example.com/");

    // The outline's items: one that fits the page's width keeps the reader's x, and one by a named destination.
    PrSemanticNodeDesc chapter = s.desc(s.find(PrSemanticRole_Link, "Chapter"));
    CHECK(chapter.destination.page == 2);
    CHECK(prF32IsNan(chapter.destination.point.x));
    CHECK(chapter.destination.point.y == doctest::Approx(50));
    PrSemanticNodeDesc sales = s.desc(s.find(PrSemanticRole_Link, "Sales"));
    CHECK(sales.destination.page == 2);
    CHECK(sales.destination.name == "sales");
    CHECK(sales.destination.point.x == doctest::Approx(10));
    CHECK(sales.destination.point.y == doctest::Approx(90));
}

TEST_CASE("pdf semantics: the structure is there at once, and a page's content is read only as it is asked for") {
    Semantics s(taggedFile());
    // Asking about the structure interprets no page.
    CHECK(s.find(PrSemanticRole_Table) != kPrSemanticNodeNone);
    CHECK(!prPdfTextPageIsRead(s.text, 0));
    CHECK(!prPdfTextPageIsRead(s.text, 1));
    CHECK(!prSemanticTreePageIsRead(s.tree, 2));
    PrSemanticNode heading = s.find(PrSemanticRole_Heading, "");
    CHECK(prSemanticTreeItem(s.tree, heading, 0).text.size == 0);
    // Reading the first page reads it alone, and fills in its keys.
    prSemanticTreeReadPage(s.tree, 1);
    CHECK(prPdfTextPageIsRead(s.text, 0));
    CHECK(!prPdfTextPageIsRead(s.text, 1));
    CHECK(prSemanticTreeItem(s.tree, heading, 0).text == "Title ");
    // A section's heading names it once the heading's page is read.
    PrSemanticNode chapter = s.find(PrSemanticRole_Region);
    CHECK(s.desc(chapter).name.size == 0);
    prSemanticTreeReadPage(s.tree, 2);
    CHECK(s.desc(chapter).name == "Chapter");
}

TEST_CASE("pdf semantics: the text's reading order and the tree's are the structure tree's") {
    Semantics s(taggedFile());
    s.outline();
    PrRawString text = prPdfTextPageString(s.text, 1);
    // Sequences that continue one another on a line share it, whatever elements hold them.
    CHECK(String(prRawStringView(&text)) == "Chapter\n\nPart\n\nDeep\n\nTerm Meaning\n\nQ1\n\n10\n\nWest 20\n\nx\n\n"
        "Hidden\n\nWeb");
    prRawStringReset(&text);
}

TEST_CASE("pdf semantics: an untagged document's tree is its pages, their blocks of text, and their links") {
    PrStringView pages[2] = {
        "BT /F 10 Tf 10 180 Td (First) Tj 0 -12 Td (block) Tj ET BT /F 10 Tf 10 100 Td (Second) Tj ET",
        "BT /F 10 Tf 10 180 Td (Next) Tj ET",
    };
    // The first page links to the second, and its two blocks are a line apart.
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.object(2, "<< /Type /Pages /Kids [3 0 R 5 0 R] /Count 2 >>");
    b.object(3, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Resources << /Font << /F 7 0 R >> >> "
        "/Contents 4 0 R /Annots [8 0 R] >>");
    b.stream(4, "", pages[0]);
    b.object(5, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Resources << /Font << /F 7 0 R >> >> /Contents 6 0 R >>");
    b.stream(6, "", pages[1]);
    b.object(7, simpleFont());
    b.object(8, "<< /Type /Annot /Subtype /Link /Rect [10 95 70 110] /Dest [5 0 R /Fit] >>");
    b.finish();
    Semantics s(b.text.view());
    CHECK(!prPdfSemanticsTagged(s.semantics));
    CHECK(prSemanticTreeNodeCount(s.tree) == 3);
    CHECK(!prPdfTextPageIsRead(s.text, 0));
    CHECK(s.outline() == "document\n"
        "  region \"Page 1\"\n"
        "    paragraph\n"
        "      \"First block\"\n"
        "    paragraph\n"
        "      \"Second\"\n"
        "    link\n"
        "  region \"Page 2\"\n"
        "    paragraph\n"
        "      \"Next\"\n");
    PrSemanticNodeDesc link = s.desc(s.find(PrSemanticRole_Link));
    CHECK(link.destination.page == 2);
    CHECK(link.destination.point.y == doctest::Approx(0));
    // A paragraph's keys are the lines of the text's geometry.
    PrSemanticNode paragraph = s.find(PrSemanticRole_Paragraph);
    PrSemanticItem line = prSemanticTreeItem(s.tree, paragraph, 0);
    CHECK(prPdfTextNodePage(line.key) == 0);
    CHECK(line.text == "First");
}

TEST_CASE("pdf semantics: the pages that Prince made, which are not tagged, map to their pages' blocks") {
    const char* names[] = {PR_PDFS_DIR "/letter.pdf", PR_PDFS_DIR "/usenix.pdf"};
    for (const char* name : names) {
        CAPTURE(name);
        Array<uint8_t> bytes = readFile(name);
        Semantics s(PrStringView{reinterpret_cast<const char*>(bytes.data()), bytes.count()});
        uint32_t pages = prSemanticTreePageCount(s.tree);
        CHECK(pages == prPdfDocumentPageCount(s.loaded.document));
        // The tree is there with no page read.
        for (uint32_t i = 0; i < pages; ++i)
            CHECK(!prPdfTextPageIsRead(s.text, i));
        CHECK(!prPdfSemanticsTagged(s.semantics));
        String outline = s.outline();
        CHECK(prStringStartsWith(outline.view(), "document\n  region \"Page 1\"\n    paragraph\n"));
        // Each key is on a page of the document, and the pages' text shows in the tree.
        uint32_t shown = 0;
        for (PrSemanticNode node = 0; node < prSemanticTreeNodeCount(s.tree); ++node) {
            for (uint32_t i = 0; i < prSemanticTreeItemCount(s.tree, node); ++i) {
                PrSemanticItem item = prSemanticTreeItem(s.tree, node, i);
                CHECK((item.node != kPrSemanticNodeNone || (item.page != kPrSemanticPageNone && item.page <= pages)));
                shown += item.node == kPrSemanticNodeNone && item.text.size != 0;
            }
        }
        CHECK(shown > 10);
    }
}

TEST_CASE("pdf semantics: a form field's widget gives its role, its name and its state") {
    PrStringView content = "/Form << /MCID 0 >> BDC 0 0 0 rg 10 10 10 10 re f EMC";
    PrStringView annotations = "/Annots [9 0 R 10 0 R]";
    String file = textFile(Span<const PrStringView>(&content, 1), simpleFont().view(), [](Builder& b) {
        b.object(6, "<< /Type /StructTreeRoot /K [7 0 R 8 0 R] >>");
        b.object(7, "<< /Type /StructElem /S /Form /Pg 100 0 R /K [0 << /Type /OBJR /Obj 9 0 R >>] >>");
        b.object(8, "<< /Type /StructElem /S /Form /Pg 100 0 R /Alt (Name) /K << /Type /OBJR /Obj 10 0 R >> >>");
        b.object(9, "<< /Type /Annot /Subtype /Widget /Rect [10 10 20 20] /P 100 0 R /AS /Yes /Parent 11 0 R >>");
        b.object(10, "<< /Type /Annot /Subtype /Widget /FT /Tx /T (name) /V (Ada) /Rect [30 10 90 20] /P 100 0 R >>");
        b.object(11, "<< /FT /Btn /T (agree) /TU (I agree) /Kids [9 0 R] >>");
    }, "/StructTreeRoot 6 0 R", Span<const PrStringView>(&annotations, 1));
    Semantics s(file);
    PrSemanticNodeDesc box = s.desc(s.find(PrSemanticRole_Checkbox));
    CHECK(box.name == "I agree");
    CHECK((box.states & PrSemanticStateFlag_Checked) != 0);
    // The element's Alt names a field before the field's own names do.
    PrSemanticNodeDesc text = s.desc(s.find(PrSemanticRole_Textbox));
    CHECK(text.name == "Name");
    CHECK(text.value == "Ada");
    // The widget is a key, which its rectangle bounds.
    PrSemanticItem widget = prSemanticTreeItem(s.tree, s.find(PrSemanticRole_Checkbox), 1);
    CHECK(widget.key == prPdfAnnotationKey(9));
    CHECK(widget.bounds.top == doctest::Approx(180));
}

TEST_CASE("pdf semantics: a printed field's attributes give its role and state, in either version's spelling") {
    PrStringView content = "/Form << /MCID 0 >> BDC 0 0 0 rg 10 10 10 10 re f EMC";
    String file = textFile(Span<const PrStringView>(&content, 1), simpleFont().view(), [](Builder& b) {
        b.object(6, "<< /Type /StructTreeRoot /K [7 0 R 8 0 R 9 0 R] >>");
        b.object(7, "<< /Type /StructElem /S /Form /Pg 100 0 R /Alt (New) /K 0 "
            "/A << /O /PrintField /Role /cb /Checked /on >> >>");
        b.object(8, "<< /Type /StructElem /S /Form /Pg 100 0 R /Alt (Old) /A << /O /PrintField /Role /cb /checked /on >> >>");
        b.object(9, "<< /Type /StructElem /S /Form /Pg 100 0 R /Alt (Some) "
            "/A << /O /PrintField /Role /cb /Checked /neutral >> >>");
    }, "/StructTreeRoot 6 0 R");
    Semantics s(file);
    CHECK((s.desc(s.find(PrSemanticRole_Checkbox, "New")).states & PrSemanticStateFlag_Checked) != 0);
    CHECK((s.desc(s.find(PrSemanticRole_Checkbox, "Old")).states & PrSemanticStateFlag_Checked) != 0);
    PrSemanticNodeDesc some = s.desc(s.find(PrSemanticRole_Checkbox, "Some"));
    CHECK((some.states & PrSemanticStateFlag_Mixed) != 0);
    CHECK((some.states & PrSemanticStateFlag_Checked) == 0);
}

TEST_CASE("pdf semantics: a line's end keeps apart the words of sequences that a name joins") {
    // A heading of two lines, each its own sequence, as a writer that tags each line writes it.
    String content = shown("H1", 0, 10, 180, "Anatomy of the");
    content.append(shown("H1", 1, 10, 160, "Senses"));
    PrStringView page = content.view();
    String file = textFile(Span<const PrStringView>(&page, 1), simpleFont().view(), [](Builder& b) {
        b.object(6, "<< /Type /StructTreeRoot /K 7 0 R >>");
        b.object(7, "<< /Type /StructElem /S /Sect /Pg 100 0 R /K 8 0 R >>");
        b.object(8, "<< /Type /StructElem /S /H1 /Pg 100 0 R /K [0 1] >>");
    }, "/StructTreeRoot 6 0 R");
    Semantics s(file);
    prSemanticTreeReadPage(s.tree, 1);
    PrSemanticNode heading = s.find(PrSemanticRole_Heading);
    CHECK(prSemanticTreeItem(s.tree, heading, 0).text == "Anatomy of the ");
    CHECK(s.desc(s.find(PrSemanticRole_Region)).name == "Anatomy of the Senses");
}

TEST_CASE("pdf semantics: the document is named by its metadata's title, or else by its information's") {
    // The language alternative's default, in whichever order its items come; the information's title is a fallback.
    String both = titledFile("<< /Title (Info title) >>", xmpTitle("<rdf:Alt><rdf:li xml:lang=\"de\">Titel</rdf:li>"
        "<rdf:li xml:lang=\"x-default\">Metadata &amp; title</rdf:li></rdf:Alt>"));
    Semantics metadata(both);
    PrSemanticNodeDesc root = metadata.desc(kPrSemanticRoot);
    CHECK(root.role == PrSemanticRole_Document);
    CHECK(root.name == "Metadata & title");
    // Without a default, the first item.
    Semantics first(titledFile("<< >>", xmpTitle("<rdf:Alt><rdf:li xml:lang=\"fr\">Titre</rdf:li>"
        "<rdf:li xml:lang=\"en\">Title</rdf:li></rdf:Alt>")));
    CHECK(first.desc(kPrSemanticRoot).name == "Titre");
    // Metadata without a title, or with an empty one, leaves the information's.
    Semantics untitled(titledFile("<< /Title (Info title) >>", xmpTitle("")));
    CHECK(untitled.desc(kPrSemanticRoot).name == "Info title");
    Semantics info(titledFile("<< /Title <FEFF00480069> >>", ""));
    CHECK(info.desc(kPrSemanticRoot).name == "Hi");
    Semantics none(titledFile("<< >>", ""));
    CHECK(none.desc(kPrSemanticRoot).name.size == 0);
}

TEST_CASE("pdf semantics: a tagged paper of the PDF/UA Reference Suite, which pdfTeX made") {
    Array<uint8_t> bytes = readFile(PR_PDFS_DIR "/pdfua-abstract.pdf");
    Semantics s(PrStringView{reinterpret_cast<const char*>(bytes.data()), bytes.count()});
    CHECK(prPdfSemanticsTagged(s.semantics));
    String outline = s.outline();
    // The document is named by its metadata's title, and its Document element is the document.
    PrSemanticNodeDesc root = s.desc(kPrSemanticRoot);
    CHECK(root.role == PrSemanticRole_Document);
    CHECK(root.name == "More than just digital paper\u2014hidden features of the PDF format");
    CHECK(root.language == "en-GB");
    // The title, then the first author, whose address is a link, in the structure's order.
    CHECK(prStringStartsWith(outline.view(), "document \"More than just digital paper\u2014hidden features of the PDF format\"\n"
        "  heading 1\n"
        "    \"More than just digital paper\u2014hidden features of the PDF format\"\n"
        "  paragraph\n"
        "    \"Dietrich von Seggern Vice Chair, PDF Association callas software Berlin, Germany\"\n"
        "    link\n"
        "      \"d.seggern@callassoftware.com\"\n"));
    // The headings, in reading order.
    Array<String> headings;
    for (PrSemanticNode node : s.all(PrSemanticRole_Heading)) {
        if (prSemanticTreeItemCount(s.tree, node) != 0)
            headings.push(String(prStringTrim(prSemanticTreeItem(s.tree, node, 0).text)));
    }
    const char* expected[] = {
        "More than just digital paper\u2014hidden features of the PDF format", "ABSTRACT",
        "CCS CONCEPTS", "KEYWORDS", "ACM Reference Format:", "1 SUMMARY", "2 TOPICS", "3 ABOUT THE ORGANIZERS",
    };
    REQUIRE(headings.count() == countOf(expected));
    for (uint32_t i = 0; i < countOf(expected); ++i)
        CHECK(headings[i] == PrStringView(expected[i]));
    CHECK(s.desc(s.showing(PrSemanticRole_Heading, "ACM Reference Format:")).level == 2);
    // The lists of topics, and the outline's links to the sections.
    CHECK(s.all(PrSemanticRole_List).count() >= 2);
    CHECK(s.find(PrSemanticRole_Link, "2 Topics") != kPrSemanticNodeNone);
    CHECK(prStringEndsWith(outline.view(), "  navigation \"Outline\"\n    list\n      listitem\n        link \"Abstract\"\n"
        "      listitem\n        link \"1 Summary\"\n      listitem\n        link \"2 Topics\"\n"
        "      listitem\n        link \"3 About the Organizers\"\n"));
}
