// The geometry of laid out text: motion by tables of cases per script and writing mode, in flat text and in a tree of
// nodes, and hit testing, highlighting and copying what a layout shows.

#include "pr/array.h"
#include "pr/font_set.h"
#include "pr/layout_style.h"
#include "pr/layout_text_geometry.h"
#include "pr/layout_tree.h"
#include "pr/span.h"
#include "pr/string.h"
#include "pr/text_harfbuzz.h"
#include "pr/text_selection.h"

#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// Returns the offsets as text, each followed by a space.
String shownOf(Span<const uint32_t> offsets) {
    String shown;
    for (uint32_t offset : offsets)
        formatTo(shown, "{} ", offset);
    return shown;
}

// Each key of a walk until the caret stops, as the offsets that it stands at.
Array<uint32_t> walk(const PrTextGeometry& g, PrTextPosition at, PrTextMotion motion) {
    Array<uint32_t> offsets;
    for (uint32_t i = 0; i < 32; ++i) {
        float goal = 0;
        bool hasGoal = false;
        PrTextPosition next = prTextMotionMove(&g, at, motion, &goal, &hasGoal);
        if (next.node == at.node && next.offset == at.offset && next.affinity == at.affinity)
            break;
        at = next;
        offsets.push(at.offset);
    }
    return offsets;
}

// Returns true if a walk stands at the offsets `expected`, in order.
bool walks(const PrTextGeometry& g, PrTextPosition at, PrTextMotion motion, Span<const uint32_t> expected) {
    return walk(g, at, motion).span() == expected;
}

// A tree over Noto Sans Arabic and Arimo in an 800 by 600 px viewport.
struct Fixture {
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextHarfBuzzCreate();
    PrTextFont* font = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutNode root = kPrLayoutNodeNone;

    Fixture() {
        String path = format("{}/Arimo-Regular.ttf", PR_FONTS_DIR);
        const PrFont* PR_NULLABLE face = nullptr;
        REQUIRE(prFontCreate(openFile(path), 0, nullptr, &face) == PrStatus_Ok);
        PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
        prFontSetAdd(fonts, &descriptor, face);
        prFontRelease(face);
        String arabicPath = format("{}/NotoSansArabic[wdth,wght].ttf", PR_FONTS_DIR);
        REQUIRE(prFontCreate(openFile(arabicPath), 0, nullptr, &face) == PrStatus_Ok);
        prFontSetAdd(fonts, &descriptor, face);
        prFontRelease(face);
        prFontSetSetDefaultFamily(fonts, prFontFamilyFromName("Arimo"));
        PrFontStyle style = prFontStyleDefault();
        style.size = 20;
        PrFontFamily arabic = prFontFamilyFromName("Noto Sans Arabic");
        PrTextFontDesc fontDesc{.set = fonts, .families = &arabic, .familyCount = 1, .style = style};
        font = prTextFontCreate(&fontDesc);
        PrLayoutTreeDesc desc{.font = font, .shaper = shaper, .targetPixelRatio = 1};
        tree = prLayoutTreeCreate(&desc);
    }

    ~Fixture() {
        prLayoutTreeDestroy(tree);
        prTextFontRelease(font);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
    }

    PrLayoutNode element(PrLayoutNode parent, const PrLayoutBoxStyle& box,
            const PrLayoutFontStyle* PR_NULLABLE fontStyle = nullptr) {
        PrLayoutStyle record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
        if (fontStyle != nullptr)
            record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(tree, fontStyle);
        PrLayoutNode node = prLayoutNodeCreateElement(tree, parent, prLayoutStyleIntern(tree, &record));
        if (parent == kPrLayoutNodeNone)
            root = node;
        return node;
    }

    PrLayoutNode text(PrLayoutNode parent, const char* value) { return prLayoutNodeCreateText(tree, parent, value); }

    void layout() {
        PrLayoutViewport viewport{.root = root, .extent = prLayoutVecFromPx(PrVec2{800, 600})};
        prLayoutTreeLayout(tree, &viewport, nullptr, 0);
    }

    // Returns the font style of 20px text on 40px lines.
    PrLayoutFontStyle fontStyle() const {
        PrLayoutFontStyle style = prLayoutFontStyleDefault();
        style.font = font;
        style.lineHeight = prLayoutLineHeightPx(40);
        return style;
    }
};

PrLayoutBoxStyle blockBox() {
    PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
    box.display = PrLayoutDisplay_Block;
    return box;
}

// A block of 20px text on 40px lines, with its text in one node, which keeps white space.
struct Shown {
    Fixture f;
    PrLayoutNode root = kPrLayoutNodeNone;
    PrLayoutNode text = kPrLayoutNodeNone;
    PrTextGeometry geometry{};

    Shown(const char* value, PrTextDirection direction = PrTextDirection_Ltr,
            PrLayoutWritingMode mode = PrLayoutWritingMode_HorizontalTb, float width = 400) {
        PrLayoutFontStyle font = f.fontStyle();
        font.whiteSpaceCollapse = PrLayoutWhiteSpaceCollapse_Preserve;
        font.direction = direction;
        font.writingMode = mode;
        PrLayoutBoxStyle box = blockBox();
        box.width = prLayoutLengthPx(width);
        root = f.element(kPrLayoutNodeNone, box, &font);
        text = f.text(root, value);
        f.layout();
        geometry = prLayoutTextGeometryFromText(f.tree, text, value);
    }

    ~Shown() { prTextGeometryReset(&geometry); }

    PrTextPosition at(uint32_t offset, PrTextAffinity affinity = PrTextAffinity_Downstream) const {
        return PrTextPosition{text, offset, affinity};
    }
};

// Latin with a Hebrew word at its end: a space, then three letters of two bytes each.
const char* const kMixed = "abc \xd7\x90\xd7\x91\xd7\x92";

// A Hebrew word of four letters.
const char* const kHebrew = "\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d";

// An Arabic word of four letters, whose second and third join as a ligature in fonts that have one.
const char* const kArabic = "\xd8\xb3\xd9\x84\xd8\xa7\xd9\x85";

// Two Thai clusters, each a consonant, a vowel and a tone mark, of three bytes each.
const char* const kThai = "\xe0\xb8\x97\xe0\xb8\xb5\xe0\xb9\x88\xe0\xb8\x99\xe0\xb8\xb5\xe0\xb9\x88";

// Three Han characters.
const char* const kHan = "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e";

// A tree of a paragraph of two nodes, the second in an inline box, and a block after it.
struct Tree {
    Fixture f;
    PrLayoutNode root = kPrLayoutNodeNone;
    PrLayoutNode first = kPrLayoutNodeNone;
    PrLayoutNode second = kPrLayoutNodeNone;
    PrLayoutNode third = kPrLayoutNodeNone;
    PrTextGeometry geometry{};

    Tree(const char* a, const char* b, const char* c, PrTextDirection direction = PrTextDirection_Ltr,
            PrLayoutWritingMode mode = PrLayoutWritingMode_HorizontalTb) {
        PrLayoutFontStyle font = f.fontStyle();
        font.direction = direction;
        font.writingMode = mode;
        PrLayoutBoxStyle box = blockBox();
        box.width = prLayoutLengthPx(400);
        root = f.element(kPrLayoutNodeNone, box, &font);
        PrLayoutNode paragraph = f.element(root, blockBox(), &font);
        first = f.text(paragraph, a);
        PrLayoutBoxStyle span = prLayoutBoxStyleDefault();
        span.display = PrLayoutDisplay_Inline;
        second = f.text(f.element(paragraph, span, &font), b);
        third = f.text(f.element(root, blockBox(), &font), c);
        f.layout();
        geometry = prLayoutTextGeometry(f.tree, root, nullptr);
    }

    ~Tree() { prTextGeometryReset(&geometry); }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a logical motion runs through the text in order, and a stopping motion stops at a change of direction") {
    Shown s(kMixed);
    const uint32_t clusters[] = {1, 2, 3, 4, 6, 8, 10};
    CHECK(walks(s.geometry, s.at(0), PrTextMotion_ClusterAfter, clusters));
    const uint32_t clustersBack[] = {8, 6, 4, 3, 2, 1, 0};
    CHECK(walks(s.geometry, s.at(10), PrTextMotion_ClusterBefore, clustersBack));
    const uint32_t stops[] = {1, 2, 3, 4, 4, 6, 8, 10};
    CHECK(walks(s.geometry, s.at(0), PrTextMotion_StopAfter, stops));
    const uint32_t stopsBack[] = {8, 6, 4, 4, 3, 2, 1, 0};
    CHECK(walks(s.geometry, s.at(10), PrTextMotion_StopBefore, stopsBack));

    // At the boundary, a logical motion stands with the Latin, and a stop reaches each side in turn.
    float goal = 0;
    bool hasGoal = false;
    PrTextPosition at = s.at(3);
    at = prTextMotionMove(&s.geometry, at, PrTextMotion_ClusterAfter, &goal, &hasGoal);
    CHECK(at.affinity == PrTextAffinity_Upstream);
    at = prTextMotionMove(&s.geometry, s.at(3), PrTextMotion_StopAfter, &goal, &hasGoal);
    CHECK(at.affinity == PrTextAffinity_Upstream);
    at = prTextMotionMove(&s.geometry, at, PrTextMotion_StopAfter, &goal, &hasGoal);
    CHECK(at.offset == 4);
    CHECK(at.affinity == PrTextAffinity_Downstream);
}

TEST_CASE("the ends of a line in mixed text are its ends in the order of the text") {
    Shown s("abc \xd7\x90\xd7\x91\xd7\x92");
    float goal = 0;
    bool hasGoal = false;
    CHECK(prTextMotionMove(&s.geometry, s.at(1), PrTextMotion_LineRight, &goal, &hasGoal).offset == 10);
    CHECK(prTextMotionMove(&s.geometry, s.at(6), PrTextMotion_LineLeft, &goal, &hasGoal).offset == 0);
    CHECK(prTextMotionMove(&s.geometry, s.at(6), PrTextMotion_LineEnd, &goal, &hasGoal).offset == 10);
}

TEST_CASE("a visual motion walks a line in the order that it shows, in each script") {
    struct Case {
        const char* name;
        const char* text;
        PrTextDirection direction;
        uint32_t start;
        PrTextMotion motion;
        Span<const uint32_t> expected;
    };
    static constexpr uint32_t kLatin[] = {1, 2, 3};
    static constexpr uint32_t kLatinBack[] = {2, 1, 0};
    static constexpr uint32_t kForward[] = {2, 4, 6, 8};
    static constexpr uint32_t kBack[] = {6, 4, 2, 0};
    static constexpr uint32_t kThaiClusters[] = {9, 18};
    static constexpr uint32_t kHanCharacters[] = {3, 6, 9};
    static constexpr uint32_t kMixedForward[] = {1, 2, 3, 4, 8, 6, 4};
    static constexpr uint32_t kMixedEnd[] = {6, 8, 10, 3, 2, 1, 0};
    const Case cases[] = {
        {"latin", "abc", PrTextDirection_Ltr, 0, PrTextMotion_Right, kLatin},
        {"latin back", "abc", PrTextDirection_Ltr, 3, PrTextMotion_Left, kLatinBack},
        {"hebrew runs leftward", kHebrew, PrTextDirection_Rtl, 0, PrTextMotion_Left, kForward},
        {"hebrew back", kHebrew, PrTextDirection_Rtl, 8, PrTextMotion_Right, kBack},
        {"arabic stops inside a ligature", kArabic, PrTextDirection_Rtl, 0, PrTextMotion_Left, kForward},
        {"thai moves by cluster", kThai, PrTextDirection_Ltr, 0, PrTextMotion_Right, kThaiClusters},
        {"han", kHan, PrTextDirection_Ltr, 0, PrTextMotion_Right, kHanCharacters},
        {"mixed across a level", kMixed, PrTextDirection_Ltr, 0, PrTextMotion_Right, kMixedForward},
        {"mixed reaches the text's end", kMixed, PrTextDirection_Ltr, 4, PrTextMotion_Left, kMixedEnd},
    };
    for (const Case& c : cases) {
        INFO(c.name);
        Shown s(c.text, c.direction);
        Array<uint32_t> walked = walk(s.geometry, s.at(c.start), c.motion);
        INFO(shownOf(walked.span()));
        CHECK(walked.span() == c.expected);
    }
}

TEST_CASE("the ends of a line are visual or by the paragraph's direction") {
    Shown s(kHebrew, PrTextDirection_Rtl);
    float goal = 0;
    bool hasGoal = false;
    auto move = [&](PrTextMotion motion) {
        return prTextMotionMove(&s.geometry, s.at(4), motion, &goal, &hasGoal).offset;
    };
    CHECK(move(PrTextMotion_LineStart) == 0);
    CHECK(move(PrTextMotion_LineEnd) == 8);
    CHECK(move(PrTextMotion_LineLeft) == 8);
    CHECK(move(PrTextMotion_LineRight) == 0);
}

TEST_CASE("a word motion runs the way that its side runs in the paragraph") {
    const char* text = "\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d \xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d";
    Shown s(text, PrTextDirection_Rtl);
    float goal = 0;
    bool hasGoal = false;
    CHECK(prTextMotionMove(&s.geometry, s.at(0), PrTextMotion_WordLeft, &goal, &hasGoal).offset == 8);
    CHECK(prTextMotionMove(&s.geometry, s.at(8), PrTextMotion_WordRight, &goal, &hasGoal).offset == 0);
}

TEST_CASE("a press past a soft wrap moves past its offset, and a line's end is a place of its own") {
    Shown s("aaaa bbbb", PrTextDirection_Ltr, PrLayoutWritingMode_HorizontalTb, 60);
    const uint32_t rightward[] = {4, 5, 6, 7, 8, 9};
    CHECK(walks(s.geometry, s.at(3), PrTextMotion_Right, rightward));
    const uint32_t leftward[] = {6, 5, 4, 3, 2, 1, 0};
    CHECK(walks(s.geometry, s.at(7), PrTextMotion_Left, leftward));
}

TEST_CASE("motion between lines keeps its goal, and ends at the edge of the text") {
    Shown s("abcdef\nab\nabcdef");
    float goal = 0;
    bool hasGoal = false;
    PrTextPosition at = prTextMotionMove(&s.geometry, s.at(5), PrTextMotion_LineNext, &goal, &hasGoal);
    CHECK(hasGoal);
    CHECK(at.offset == 9);
    at = prTextMotionMove(&s.geometry, at, PrTextMotion_LineNext, &goal, &hasGoal);
    CHECK(at.offset == 15);
    at = prTextMotionMove(&s.geometry, at, PrTextMotion_LineNext, &goal, &hasGoal);
    CHECK(at.offset == 16);
}

TEST_CASE("vertical text moves along its lines and between them") {
    Shown s("\xe6\x97\xa5\xe6\x9c\xac\n\xe8\xaa\x9e", PrTextDirection_Ltr, PrLayoutWritingMode_VerticalRl);
    const uint32_t expected[] = {3, 6, 7, 10};
    CHECK(walks(s.geometry, s.at(0), PrTextMotion_Right, expected));
    float goal = 0;
    bool hasGoal = false;
    CHECK(prTextMotionMove(&s.geometry, s.at(0), PrTextMotion_LineNext, &goal, &hasGoal).offset == 7);
}

TEST_CASE("empty lines and the end of shown text are places for a caret") {
    Shown s("a\n\nb\n ");
    PrTextGeometry flat = prLayoutTextGeometryFromText(s.f.tree, s.text, "a\n\nb\n");
    const uint32_t expected[] = {1, 2, 3, 4, 5};
    CHECK(walks(flat, s.at(0), PrTextMotion_Right, expected));
    float goal = 0;
    bool hasGoal = false;
    CHECK(prTextMotionMove(&flat, s.at(0), PrTextMotion_LineNext, &goal, &hasGoal).offset == 2);
    prTextGeometryReset(&flat);
}

TEST_CASE("a layout that is out of date falls back on the text's own lines, in the direction that its style gives") {
    Shown s("ab");
    PrTextGeometry stale = prLayoutTextGeometryFromText(s.f.tree, s.text, "abc");
    const uint32_t expected[] = {3};
    CHECK(walks(stale, s.at(2), PrTextMotion_ClusterAfter, expected));
    prTextGeometryReset(&stale);

    Shown hebrew(kHebrew, PrTextDirection_Rtl);
    String longer = format("{}\xd7\x90", kHebrew);
    PrTextGeometry rtl = prLayoutTextGeometryFromText(hebrew.f.tree, hebrew.text, longer);
    PrTextLine line{};
    REQUIRE(rtl.line(rtl.context, hebrew.at(8), PrTextStep_Same, &line));
    CHECK(line.direction == PrTextDirection_Rtl);
    prTextGeometryReset(&rtl);
}

TEST_CASE("in a tree of nodes, Left and Right cross nodes with one press for each place") {
    Tree t("foo", "bar", "baz");
    PrTextPosition at{t.first, 2, PrTextAffinity_Downstream};
    float goal = 0;
    bool hasGoal = false;
    auto right = [&]() {
        at = prTextMotionMove(&t.geometry, at, PrTextMotion_Right, &goal, &hasGoal);
    };
    right();
    CHECK(at.node == t.first);
    CHECK(at.offset == 3);
    right();
    CHECK(at.node == t.second);
    CHECK(at.offset == 1);
    right();
    right();
    CHECK(at.node == t.second);
    CHECK(at.offset == 3);
    right();
    CHECK(at.node == t.third);
    CHECK(at.offset == 0);
    at = prTextMotionMove(&t.geometry, at, PrTextMotion_Left, &goal, &hasGoal);
    CHECK(at.node == t.second);
    CHECK(at.offset == 3);
}

TEST_CASE("in a tree of nodes, a word spans the nodes of a paragraph, and stops at a block") {
    Tree t("foo", "bar baz", "qux");
    float goal = 0;
    bool hasGoal = false;
    PrTextPosition at{t.first, 0, PrTextAffinity_Downstream};
    at = prTextMotionMove(&t.geometry, at, PrTextMotion_WordAfter, &goal, &hasGoal);
    CHECK(at.node == t.second);
    CHECK(at.offset == 3);
    at = prTextMotionMove(&t.geometry, at, PrTextMotion_WordAfter, &goal, &hasGoal);
    CHECK(at.node == t.second);
    CHECK(at.offset == 7);
    at = prTextMotionMove(&t.geometry, at, PrTextMotion_WordAfter, &goal, &hasGoal);
    CHECK(at.node == t.third);
    CHECK(at.offset == 3);
    at = prTextMotionMove(&t.geometry, at, PrTextMotion_WordBefore, &goal, &hasGoal);
    CHECK(at.node == t.third);
    CHECK(at.offset == 0);
    at = prTextMotionMove(&t.geometry, at, PrTextMotion_WordBefore, &goal, &hasGoal);
    CHECK(at.node == t.second);
    CHECK(at.offset == 4);
}

TEST_CASE("in a tree of nodes, motion between lines and to the text's edges reaches every node") {
    Tree t("aaa", "bbb", "ccc");
    float goal = 0;
    bool hasGoal = false;
    PrTextPosition at{t.first, 1, PrTextAffinity_Downstream};
    PrTextPosition below = prTextMotionMove(&t.geometry, at, PrTextMotion_LineNext, &goal, &hasGoal);
    CHECK(below.node == t.third);
    CHECK(below.offset == 1);
    PrTextPosition end = prTextMotionMove(&t.geometry, at, PrTextMotion_TextEnd, &goal, &hasGoal);
    CHECK(end.node == t.third);
    CHECK(end.offset == 3);
    PrTextPosition start = prTextMotionMove(&t.geometry, below, PrTextMotion_TextStart, &goal, &hasGoal);
    CHECK(start.node == t.first);
    CHECK(start.offset == 0);
    PrTextPosition lineEnd = prTextMotionMove(&t.geometry, at, PrTextMotion_LineEnd, &goal, &hasGoal);
    CHECK(lineEnd.node == t.second);
    CHECK(lineEnd.offset == 3);
}

TEST_CASE("in a tree of nodes, a visual motion walks each script through every node") {
    struct Case {
        const char* name;
        const char* text;
        PrTextDirection direction;
        PrLayoutWritingMode mode;
        PrTextMotion motion;
        Span<const uint32_t> expected;
    };
    static constexpr uint32_t kLatinNodes[] = {1, 2, 3, 1, 2, 3, 0, 1, 2, 3};
    static constexpr uint32_t kRtlNodes[] = {2, 4, 6, 8, 2, 4, 6, 8, 0, 2, 4, 6, 8};
    static constexpr uint32_t kThaiNodes[] = {9, 18, 9, 18, 0, 9, 18};
    static constexpr uint32_t kHanNodes[] = {3, 6, 9, 3, 6, 9, 0, 3, 6, 9};
    const Case cases[] = {
        {"latin", "abc", PrTextDirection_Ltr, PrLayoutWritingMode_HorizontalTb, PrTextMotion_Right, kLatinNodes},
        {"arabic", kArabic, PrTextDirection_Rtl, PrLayoutWritingMode_HorizontalTb, PrTextMotion_Left, kRtlNodes},
        {"hebrew", kHebrew, PrTextDirection_Rtl, PrLayoutWritingMode_HorizontalTb, PrTextMotion_Left, kRtlNodes},
        {"thai", kThai, PrTextDirection_Ltr, PrLayoutWritingMode_HorizontalTb, PrTextMotion_Right, kThaiNodes},
        {"han", kHan, PrTextDirection_Ltr, PrLayoutWritingMode_HorizontalTb, PrTextMotion_Right, kHanNodes},
        {"vertical han", kHan, PrTextDirection_Ltr, PrLayoutWritingMode_VerticalRl, PrTextMotion_Right, kHanNodes},
    };
    for (const Case& c : cases) {
        INFO(c.name);
        Tree t(c.text, c.text, c.text, c.direction, c.mode);
        PrTextPosition start{t.first, 0, PrTextAffinity_Downstream};
        Array<uint32_t> walked = walk(t.geometry, start, c.motion);
        INFO(shownOf(walked.span()));
        CHECK(walked.span() == c.expected);
    }
}

TEST_CASE("in a tree of nodes in Hebrew, Left runs forward through the text") {
    Tree t(kHebrew, kHebrew, kHebrew, PrTextDirection_Rtl);
    float goal = 0;
    bool hasGoal = false;
    PrTextPosition at{t.first, 6, PrTextAffinity_Downstream};
    at = prTextMotionMove(&t.geometry, at, PrTextMotion_Left, &goal, &hasGoal);
    CHECK(at.node == t.first);
    CHECK(at.offset == 8);
    at = prTextMotionMove(&t.geometry, at, PrTextMotion_Left, &goal, &hasGoal);
    CHECK(at.node == t.second);
    CHECK(at.offset == 2);
}

TEST_CASE("a point hits the caret that the layout's own query finds, in each direction and writing mode") {
    struct Case {
        const char* name;
        const char* text;
        PrTextDirection direction;
        PrLayoutWritingMode mode;
    };
    const Case cases[] = {
        {"latin", "abc def", PrTextDirection_Ltr, PrLayoutWritingMode_HorizontalTb},
        {"hebrew", kHebrew, PrTextDirection_Rtl, PrLayoutWritingMode_HorizontalTb},
        {"arabic", kArabic, PrTextDirection_Rtl, PrLayoutWritingMode_HorizontalTb},
        {"vertical han", kHan, PrTextDirection_Ltr, PrLayoutWritingMode_VerticalRl},
        {
            "vertical lines", "\xe6\x97\xa5\xe6\x9c\xac\n\xe8\xaa\x9e", PrTextDirection_Ltr,
            PrLayoutWritingMode_VerticalLr,
        },
        {"sideways", "abc", PrTextDirection_Ltr, PrLayoutWritingMode_SidewaysLr},
    };
    for (const Case& c : cases) {
        INFO(c.name);
        Shown s(c.text, c.direction, c.mode);
        PrRect bounds = prLayoutRectToPx(prLayoutNodeBounds(s.f.tree, s.text, PrLayoutCoordinates_Layout));
        // Points between the carets, away from any place that two carets share.
        for (float u = 0.13f; u < 1; u += 0.1f) {
            PrVec2 point{bounds.left + (bounds.right - bounds.left) * u, bounds.top + (bounds.bottom - bounds.top) * u};
            PrTextPosition hit{};
            REQUIRE(prTextPositionFromPoint(&s.geometry, point, &hit));
            uint32_t offset = 0;
            PrTextAffinity affinity = 0;
            REQUIRE(prLayoutTextOffsetNear(s.f.tree, s.text, prLayoutVecFromPx(point), &offset, &affinity));
            CAPTURE(u);
            CHECK(hit.node == s.text);
            CHECK(hit.offset == offset);
        }
    }
}

TEST_CASE("a caret from the geometry stands where the layout's caret does, across its line") {
    Shown s("abc def");
    PrRect caret{};
    REQUIRE(prTextCaretRect(&s.geometry, s.at(3), &caret));
    PrLayoutRect laid{};
    REQUIRE(prLayoutNodeTextCaret(s.f.tree, s.text, 3, PrTextAffinity_Downstream, PrLayoutCoordinates_Layout, &laid));
    PrRect expected = prLayoutRectToPx(laid);
    CHECK(caret.left == doctest::Approx(expected.left).epsilon(0.01));
    CHECK(caret.right == caret.left);
    CHECK(caret.top == 0);
    CHECK(caret.bottom == 40);
}

TEST_CASE("a range's rectangles cover what the layout's boxes of it do along each line, one for each run") {
    struct Case {
        const char* name;
        const char* text;
        PrTextDirection direction;
        uint32_t start;
        uint32_t end;
        uint32_t count;
    };
    const Case cases[] = {
        {"latin", "abc def", PrTextDirection_Ltr, 1, 5, 1},
        {"hebrew", kHebrew, PrTextDirection_Rtl, 2, 6, 1},
        {"mixed across a level", kMixed, PrTextDirection_Ltr, 1, 6, 2},
    };
    for (const Case& c : cases) {
        INFO(c.name);
        Shown s(c.text, c.direction);
        PrRect rects[4];
        uint32_t count = prTextRangeRects(&s.geometry, s.at(c.start), s.at(c.end), rects, 4);
        REQUIRE(count == c.count);
        PrLayoutRect boxes[4];
        uint32_t boxCount = prLayoutNodeTextRangeBoxes(s.f.tree, s.text, c.start, c.end, PrLayoutCoordinates_Layout, boxes, 4);
        REQUIRE(boxCount == count);
        // The layout's boxes are in the order of the text, and the geometry's along the line.
        float left = 1e9f;
        float right = -1e9f;
        float covered = 0;
        float spans = 0;
        for (uint32_t i = 0; i < count; ++i) {
            PrRect box = prLayoutRectToPx(boxes[i]);
            left = box.left < left ? box.left : left;
            right = box.right > right ? box.right : right;
            covered += box.right - box.left;
            spans += rects[i].right - rects[i].left;
            CHECK(rects[i].top == 0);
            CHECK(rects[i].bottom == 40);
        }
        CHECK(rects[0].left == doctest::Approx(left).epsilon(0.01));
        CHECK(rects[count - 1].right == doctest::Approx(right).epsilon(0.01));
        CHECK(spans == doctest::Approx(covered).epsilon(0.01));
    }
}

TEST_CASE("in a tree of nodes, a range's rectangles cross lines, and lie across vertical lines") {
    Tree t("aaa", "bbb", "ccc");
    PrRect rects[4];
    uint32_t count = prTextRangeRects(&t.geometry, PrTextPosition{t.first, 1, PrTextAffinity_Downstream},
        PrTextPosition{t.third, 2, PrTextAffinity_Downstream}, rects, 4);
    REQUIRE(count == 2);
    CHECK(rects[0].top == 0);
    CHECK(rects[1].top == 40);
    CHECK(rects[1].left == 0);

    Tree vertical(kHan, kHan, kHan, PrTextDirection_Ltr, PrLayoutWritingMode_VerticalRl);
    count = prTextRangeRects(&vertical.geometry, PrTextPosition{vertical.first, 0, PrTextAffinity_Downstream},
        PrTextPosition{vertical.third, 3, PrTextAffinity_Downstream}, rects, 4);
    REQUIRE(count == 2);
    // Lines stack leftward, each a column along y.
    CHECK(rects[1].right <= rects[0].left);
    CHECK(rects[0].bottom - rects[0].top > rects[0].right - rects[0].left);
}

TEST_CASE("in a tree of nodes, a copy joins a paragraph's nodes and puts a line feed between blocks") {
    Tree t("foo", "bar baz", "qux");
    PrRawString text = prTextRangeText(&t.geometry, PrTextPosition{t.first, 1, PrTextAffinity_Downstream},
        PrTextPosition{t.third, 2, PrTextAffinity_Downstream});
    CHECK(String(prRawStringView(&text)) == "oobar baz\nqu");
    prRawStringReset(&text);
}

TEST_CASE("in a tree of nodes, a double press selects a word across the nodes of a paragraph") {
    Tree t("foo", "bar baz", "qux");
    PrRect caret{};
    REQUIRE(prTextCaretRect(&t.geometry, PrTextPosition{t.first, 1, PrTextAffinity_Downstream}, &caret));
    PrTextSelection selection{};
    REQUIRE(prTextSelectionAtPoint(&t.geometry, PrVec2{caret.left + 2, 20}, PrTextUnit_Word, &selection));
    CHECK(selection.anchor.node == t.first);
    CHECK(selection.anchor.offset == 0);
    CHECK(selection.focus.node == t.second);
    CHECK(selection.focus.offset == 3);
    REQUIRE(prTextSelectionAtPoint(&t.geometry, PrVec2{5, 60}, PrTextUnit_Line, &selection));
    CHECK(selection.anchor.node == t.third);
    CHECK(selection.focus.node == t.third);
    CHECK(selection.focus.offset == 3);
}
