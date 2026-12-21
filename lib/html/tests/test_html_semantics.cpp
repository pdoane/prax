#include "pr/dom.h"
#include "pr/html_page.h"
#include "pr/html_semantics.h"
#include "pr/html_view.h"
#include "pr/semantic.h"
#include "pr/set.h"
#include "pr/string.h"
#include "pr/text_builtin.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_draw.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// A page presented by a view, over Tinos, painted with its content marked.
struct Structured {
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextBuiltinCreate();
    PrTextFont* defaultFont = nullptr;
    PrHtmlPage* page = nullptr;
    PrHtmlView* view = nullptr;
    TestClock stillClock;          // the clock that the compositor reads, which stands still
    PrLayoutCompositor* compositor = nullptr;
    PrLayoutPlayer* player = prLayoutPlayerCreate();
    PrDrawPlay play{};
    PrSemanticTree* structure = prSemanticTreeCreate(nullptr);

    explicit Structured(const char* html, const PrHtmlResponseHeaders* PR_NULLABLE headers = nullptr) {
        const PrFont* font = nullptr;
        REQUIRE(prFontCreate(openFile(PR_FONTS_DIR "/Tinos-Regular.ttf"), 0, nullptr, &font) == PrStatus_Ok);
        PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
        prFontSetAdd(fonts, &descriptor, font);
        prFontRelease(font);
        prFontSetSetDefaultFamily(fonts, prFontFamilyFromName("Tinos"));
        PrTextFontDesc defaultFontDesc{.set = fonts, .style = prFontStyleDefault()};
        defaultFont = prTextFontCreate(&defaultFontDesc);
        PrHtmlHost host = prHtmlHostDefault(manualClock());
        host.font = defaultFont;
        host.shaper = shaper;
        page = prHtmlPageCreate(&host);
        REQUIRE(prHtmlPageLoad(page, html, "https://example.org/page.html", headers) == PrStatus_Ok);
        PrLayoutCompositorDesc compositorDesc{.clock = stillClock.get()};
        compositor = prLayoutCompositorCreate(&compositorDesc);
        PrHtmlViewDesc viewDesc{.page = page, .compositor = compositor};
        view = prHtmlViewCreate(&viewDesc);
        prHtmlViewSetViewport(view, PrVec2{400, 400});
        prHtmlViewSetMarking(view, PrLayoutMarking_Content);
        prHtmlViewFlush(view);
        prLayoutCompositorPlay(compositor, 0, prAffine2Identity(), player, &play);
        prHtmlSemanticsAppend(page, structure, kPrSemanticRoot, 0);
    }

    ~Structured() {
        prSemanticTreeDestroy(structure);
        prLayoutPlayerDestroy(player);
        prHtmlViewDestroy(view);
        prLayoutCompositorDestroy(compositor);
        prHtmlPageDestroy(page);
        prTextFontRelease(defaultFont);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
    }

    // Returns the structure as text, each key as the text of the node that it is, quoted.
    String dump() const { return dumpNode(kPrSemanticRoot, 0); }

    String dumpNode(PrSemanticNode node, uint32_t depth) const {
        String out = format("{:{}}", "", depth * 2);
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(structure, node);
        out.append(prSemanticNodeStructureName(&desc));
        auto attribute = [&](const char* label, PrStringView value) {
            if (value.size != 0)
                formatTo(out, " {}=\"{}\"", label, value);
        };
        attribute("name", desc.name);
        attribute("lang", desc.language);
        attribute("title", desc.title);
        attribute("uri", desc.uri);
        attribute("expansion", desc.expansion);
        if (desc.destination.key != 0)
            formatTo(out, " destination={}", textOf(desc.destination.key));
        attribute("named", desc.destination.name);
        out.append("\n");
        for (uint32_t i = 0; i < prSemanticTreeItemCount(structure, node); ++i) {
            PrSemanticItem item = prSemanticTreeItem(structure, node, i);
            if (item.node != kPrSemanticNodeNone)
                out.append(dumpNode(item.node, depth + 1));
            else
                formatTo(out, "{:{}}{}\n", "", (depth + 1) * 2, textOf(item.key));
        }
        return out;
    }

    // Returns the node of the subtree of `root` whose serial is `key`, or null.
    static PrDomNode* PR_NULLABLE nodeOf(PrDomNode* root, uint64_t key) {
        if (prDomNodeSerial(root) == key)
            return root;
        for (PrDomNode* child = prDomNodeFirstChild(root); child != nullptr; child = prDomNodeNextSibling(child)) {
            if (PrDomNode* found = nodeOf(child, key))
                return found;
        }
        return nullptr;
    }

    // Returns the text of the node that `key` is, quoted, or the element's name in angle brackets.
    String textOf(uint64_t key) const {
        PrDomNode* node = nodeOf(prDomDocumentAsNode(prHtmlWindowDocument(prHtmlPageWindow(page))), key);
        REQUIRE(node != nullptr);
        if (prDomNodeType(node) != PrDomNodeType_Text)
            return format("<{}>", prDomElementLocalName(prDomElementQuery(prDomNodeAsEventTarget(node))));
        String text = String::adopt(prDomNodeTextContent(node));
        return format("\"{}\"", text);
    }

    // Returns the keys of the marks that the paint recorded, through the pictures that it plays.
    static void markKeys(const PrDrawPicture* picture, Set<uint64_t>& out) {
        harnessWalkPicture(picture, [&](PrDrawItem item, const PrDrawPlace&) {
            if (prDrawItemKind(item) == PrDrawItemKind_Mark)
                out.add(prDrawItemMark(item));
        });
    }

    // Returns the keys that the structure names.
    void structureKeys(PrSemanticNode node, Set<uint64_t>& out) const {
        for (uint32_t i = 0; i < prSemanticTreeItemCount(structure, node); ++i) {
            PrSemanticItem item = prSemanticTreeItem(structure, node, i);
            if (item.node != kPrSemanticNodeNone)
                structureKeys(item.node, out);
            else
                out.add(item.key);
        }
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a document's structure follows its roles in reading order, and leaves out what does not render") {
    Structured s("<!DOCTYPE html><html lang=en><body><h1>Title</h1>"
        "<p>Hello <a href='https://example.com/'>link</a> <em>world</em></p><ul><li>One</li><li lang=fr>Deux</li></ul>"
        "<div aria-hidden=true>secret</div><div style='display: none'>gone</div>"
        "<div>loose <span>text</span><p>block</p>after</div><p><abbr title='HyperText Markup Language'>HTML</abbr></p>"
        "</body></html>");
    CHECK(s.dump() == "Document lang=\"en\"\n"
        "  H1 name=\"Title\" title=\"Title\"\n"
        "    \"Title\"\n"
        "  P\n"
        "    \"Hello \"\n"
        "    Link name=\"link\" uri=\"https://example.com/\"\n"
        "      \"link\"\n"
        "    \" \"\n"
        "    Em\n"
        "      \"world\"\n"
        "  L\n"
        "    LI\n"
        "      LBody\n"
        "        \"One\"\n"
        "    LI lang=\"fr\"\n"
        "      LBody\n"
        "        \"Deux\"\n"
        "  P\n"
        "    \"loose \"\n"
        "    \"text\"\n"
        "  P\n"
        "    \"block\"\n"
        "  P\n"
        "    \"after\"\n"
        "  P\n"
        "    Span name=\"HyperText Markup Language\" expansion=\"HyperText Markup Language\"\n"
        "      \"HTML\"\n");
    // Every key that the structure names was painted with a mark.
    Set<uint64_t> painted;
    const PrDrawPicture* picture = prDrawPlayPicture(&s.play);
    Structured::markKeys(picture, painted);
    prDrawPictureRelease(picture);
    Set<uint64_t> named;
    s.structureKeys(kPrSemanticRoot, named);
    for (uint64_t key : named)
        CHECK(painted.contains(key));
}

TEST_CASE("a document's language is its root's, or else its default, from a pragma or the Content-Language header") {
    Structured pragma("<!DOCTYPE html><meta http-equiv=content-language content=de><p>Text</p><p lang=de>Mehr</p>");
    CHECK(pragma.dump() == "Document lang=\"de\"\n  P\n    \"Text\"\n  P\n    \"Mehr\"\n");

    PrHtmlResponseHeaders headers{.contentType = "text/html", .contentLanguage = "fr, en"};
    Structured header("<!DOCTYPE html><p>Texte</p>", &headers);
    CHECK(header.dump() == "Document lang=\"fr\"\n  P\n    \"Texte\"\n");
    Structured declared("<!DOCTYPE html><html lang=en><p>Text</p>", &headers);
    CHECK(declared.dump() == "Document lang=\"en\"\n  P\n    \"Text\"\n");

    // Markdown declares its language in its front matter, and a host gives the language of Markdown that declares none
    // as the Content-Language of its response.
    headers.contentType = "text/markdown";
    Structured served("# Titre\n", &headers);
    CHECK(served.dump() == "Document lang=\"fr\"\n  H1 name=\"Titre\" title=\"Titre\"\n    \"Titre\"\n");
    Structured fronted("---\nlang: de\n---\n# Titel\n", &headers);
    CHECK(fronted.dump() == "Document lang=\"de\"\n  H1 name=\"Titel\" title=\"Titel\"\n    \"Titel\"\n");
}

TEST_CASE("a link to a fragment leads to the first text of its target, and aria-owns moves what it owns") {
    Structured s("<!DOCTYPE html><body><p><a href='#end'>jump</a></p><div id=owner aria-owns=moved role=list></div>"
        "<p id=end>the <b>end</b></p><div role=listitem id=moved>moved</div><img alt='' src=x></body>");
    CHECK(s.dump() == "Document\n"
        "  P\n"
        "    Link name=\"jump\" destination=\"the \" named=\"end\"\n"
        "      \"jump\"\n"
        "  L\n"
        "    LI\n"
        "      LBody\n"
        "        \"moved\"\n"
        "  P\n"
        "    \"the \"\n"
        "    \"end\"\n");
}

TEST_CASE("an inline element that holds a block splits the paragraph around it") {
    Structured s("<!DOCTYPE html><body>before <q>said<ul><li>item</li></ul></q> after</body>");
    CHECK(s.dump() == "Document\n"
        "  P\n"
        "    \"before \"\n"
        "  Quote\n"
        "    \"said\"\n"
        "    L\n"
        "      LI\n"
        "        LBody\n"
        "          \"item\"\n"
        "  P\n"
        "    \" after\"\n");
}

TEST_CASE("each node has the role that its element states, or that HTML-AAM maps its element to, with its name") {
    Structured s("<!DOCTYPE html><body><nav aria-label=Site><ul><li>Home</li></ul></nav><h3>Part</h3>"
        "<div role=heading aria-level=5>Minor</div><div role=heading aria-level=12>Deep</div>"
        "<img alt='A chart' src=x><section>Body</section></body>");
    // The roles of the nodes in the order that the tree holds them.
    Array<String> roles;
    for (PrSemanticNode node = 1; node < prSemanticTreeNodeCount(s.structure); ++node) {
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(s.structure, node);
        String role(prSemanticRoleName(desc.role));
        if (desc.level != 0)
            formatTo(role, " {}", desc.level);
        if (desc.name.size != 0)
            formatTo(role, " \"{}\"", desc.name);
        roles.push(move(role));
    }
    CHECK(roles == Array<String>({
        "navigation \"Site\"", "list", "listitem", "generic", "heading 3 \"Part\"", "heading 5 \"Minor\"",
        "heading 12 \"Deep\"", "paragraph", "image \"A chart\"", "region", "paragraph",
    }));
    // A heading past the sixth level keeps its level in its type.
    PrSemanticNode deep = kPrSemanticNodeNone;
    PrSemanticQuery query{.role = PrSemanticRole_Heading, .name = "Deep"};
    REQUIRE(prSemanticTreeFind(s.structure, kPrSemanticRoot, &query, &deep) == 1);
    PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(s.structure, deep);
    CHECK(prSemanticNodeStructureName(&desc) == "H12");
}

TEST_CASE("each base of a ruby and its annotation are a ruby of their own, the base in an RB") {
    // The parentheses of rp show only where ruby does not, so they are not in the structure.
    Structured s("<!DOCTYPE html><body><p><ruby>a<rp>(</rp><rt>x</rt><rp>)</rp> b<rt>y</rt></ruby>"
        "<ruby><rb>c</rb><rt>z</rt></ruby><ruby>d<rt>u</rt><rt>v</rt></ruby></p></body>");
    CHECK(s.dump() == "Document\n"
        "  P\n"
        "    Ruby\n"
        "      RB\n"
        "        \"a\"\n"
        "      RT\n"
        "        \"x\"\n"
        "    Ruby\n"
        "      RB\n"
        "        \" b\"\n"
        "      RT\n"
        "        \"y\"\n"
        "    Ruby\n"
        "      RB\n"
        "        \"c\"\n"
        "      RT\n"
        "        \"z\"\n"
        "    Ruby\n"
        "      RB\n"
        "        \"d\"\n"
        "      RT\n"
        "        \"u\"\n"
        "        \"v\"\n");
}

TEST_CASE("a cell's headers attribute names its header cells, those of its row first") {
    Structured s("<!DOCTYPE html><body><table><tr><td headers='west q1 missing'>10</td>"
        "<th id=q1 scope=col>Q1</th><th id=west scope=row>West</th></tr></table></body>");
    PrSemanticNode cell = kPrSemanticNodeNone;
    PrSemanticQuery query{.role = PrSemanticRole_Cell};
    REQUIRE(prSemanticTreeFind(s.structure, kPrSemanticRoot, &query, &cell) == 1);
    uint32_t count = 0;
    const PrSemanticNode* headers = prSemanticTreeNodeHeaders(s.structure, cell, &count);
    REQUIRE(count == 2);
    CHECK(prSemanticTreeNodeDesc(s.structure, headers[0]).name == "West");
    CHECK(prSemanticTreeNodeDesc(s.structure, headers[0]).headerScope == PrSemanticScope_Row);
    CHECK(prSemanticTreeNodeDesc(s.structure, headers[1]).name == "Q1");
}

TEST_CASE("aria-current gives the kind of item that an element is the current one of, true for a value that is none") {
    Structured s("<!DOCTYPE html><body><nav aria-label=Pages><a href='#1' aria-current=page>One</a>"
        "<a href='#2' aria-current=false>Two</a><a href='#3'>Three</a><a href='#4' aria-current=STEP>Four</a>"
        "<a href='#5' aria-current=''>Five</a><a href='#6' aria-current=true>Six</a><a href='#7' aria-current=here>Seven</a>"
        "<a href='#8' aria-current=date>Eight</a></nav></body></html>");
    // The links in the order that the tree holds them, each with the kind of item that it is the current one of.
    Array<PrSemanticCurrent> current;
    for (PrSemanticNode node = 1; node < prSemanticTreeNodeCount(s.structure); ++node) {
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(s.structure, node);
        if (desc.role == PrSemanticRole_Link)
            current.push(desc.current);
    }
    CHECK(current == Array<PrSemanticCurrent>({
        PrSemanticCurrent_Page, PrSemanticCurrent_None, PrSemanticCurrent_None, PrSemanticCurrent_Step,
        PrSemanticCurrent_None, PrSemanticCurrent_True, PrSemanticCurrent_True, PrSemanticCurrent_Date,
    }));
}

TEST_CASE("a text control's placeholder, or else aria-placeholder, is its placeholder, which names it last") {
    Structured s("<!DOCTYPE html><body><input placeholder=Search><textarea aria-label=Note placeholder=Write>"
        "</textarea><input type=checkbox placeholder=No aria-label=Check>"
        "<div role=textbox aria-placeholder=Mail tabindex=0></div></body></html>");
    // The controls in the order that the tree holds them, each with its name and placeholder.
    Array<String> controls;
    for (PrSemanticNode node = 1; node < prSemanticTreeNodeCount(s.structure); ++node) {
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(s.structure, node);
        if (desc.role == PrSemanticRole_Textbox || desc.role == PrSemanticRole_Checkbox)
            controls.push(format("{}/{}", desc.name, desc.placeholder));
    }
    CHECK(controls == Array<String>({"Search/Search", "Note/Write", "Check/", "Mail/Mail"}));
}

TEST_CASE("aria-haspopup gives the kind of popup that an element opens, a menu for true, and a combobox a listbox") {
    Structured s("<!DOCTYPE html><body><button aria-haspopup=menu>A</button><button aria-haspopup=true>B</button>"
        "<button aria-haspopup=DIALOG>C</button><button aria-haspopup=false>D</button><button aria-haspopup=list>E</button>"
        "<button>F</button><div role=combobox tabindex=0>G</div><div role=combobox aria-haspopup=tree tabindex=0>H</div>"
        "<div role=combobox aria-haspopup=false tabindex=0>I</div></body></html>");
    // The controls in the order that the tree holds them, each with the kind of popup that it opens.
    Array<PrSemanticPopup> popups;
    for (PrSemanticNode node = 1; node < prSemanticTreeNodeCount(s.structure); ++node) {
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(s.structure, node);
        if (desc.role == PrSemanticRole_Button || desc.role == PrSemanticRole_Combobox)
            popups.push(desc.popup);
    }
    CHECK(popups == Array<PrSemanticPopup>({
        PrSemanticPopup_Menu, PrSemanticPopup_Menu, PrSemanticPopup_Dialog, PrSemanticPopup_None, PrSemanticPopup_None,
        PrSemanticPopup_None, PrSemanticPopup_Listbox, PrSemanticPopup_Tree, PrSemanticPopup_None,
    }));
}

TEST_CASE("aria-controls and aria-activedescendant name the nodes that an element controls and that are active in it") {
    Structured s("<!DOCTYPE html><body><input role=combobox aria-label=Fruit aria-controls=\"gone list\" "
        "aria-activedescendant=pear><ul role=listbox id=list aria-label=Fruits><li role=option id=apple>Apple</li>"
        "<li role=option id=pear>Pear</li></ul><input role=combobox aria-label=Other aria-activedescendant=gone>"
        "</body></html>");
    PrSemanticNodeDesc fruit{};
    PrSemanticNodeDesc other{};
    uint64_t list = 0;
    uint64_t pear = 0;
    for (PrSemanticNode node = 1; node < prSemanticTreeNodeCount(s.structure); ++node) {
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(s.structure, node);
        if (desc.role == PrSemanticRole_Combobox)
            (desc.name == "Fruit" ? fruit : other) = desc;
        if (desc.role == PrSemanticRole_Listbox)
            list = desc.key;
        if (desc.role == PrSemanticRole_Option && desc.name == "Pear")
            pear = desc.key;
    }
    // A list of ids names the first element that one of them names, and an id that names nothing names no node.
    CHECK(list != 0);
    CHECK(fruit.controls == list);
    CHECK(pear != 0);
    CHECK(fruit.activeDescendant == pear);
    CHECK(other.controls == 0);
    CHECK(other.activeDescendant == 0);
}

TEST_CASE("aria-sort gives a header cell the order of its column, and only a header cell") {
    Structured s("<!DOCTYPE html><body><table><tr><th aria-sort=ascending>Name</th><th aria-sort=DESCENDING>Size</th>"
        "<th aria-sort=other>Kind</th><th aria-sort=sideways>Date</th><th>Owner</th></tr>"
        "<tr><td aria-sort=ascending>a</td><td>1</td><td>x</td><td>d</td><td>o</td></tr></table></body></html>");
    // The cells in the order that the tree holds them, each with its order.
    Array<PrSemanticSort> sorts;
    for (PrSemanticNode node = 1; node < prSemanticTreeNodeCount(s.structure); ++node) {
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(s.structure, node);
        if (desc.role == PrSemanticRole_ColumnHeader || desc.role == PrSemanticRole_Cell)
            sorts.push(desc.sort);
    }
    CHECK(sorts == Array<PrSemanticSort>({
        PrSemanticSort_Ascending, PrSemanticSort_Descending, PrSemanticSort_Other, PrSemanticSort_None,
        PrSemanticSort_None, PrSemanticSort_None, PrSemanticSort_None, PrSemanticSort_None, PrSemanticSort_None,
        PrSemanticSort_None,
    }));
}
