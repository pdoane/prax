#include "pr/array.h"
#include "pr/draw_items.h"
#include "pr/draw_picture.h"
#include "pr/font_set.h"
#include "pr/lottie.h"
#include "pr/path.h"
#include "pr/string.h"
#include "pr/text_builtin.h"
#include "pr/vec.h"

#include "lottie/src/lottie_eval.h"
#include "lottie/src/lottie_model.h"
#include "lottie/src/lottie_parse.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

extern "C" int prTestLottieCApi(void);

namespace pr_impl {

using namespace harness;

namespace {

PrLottieAnimation* read(PrStringView json) {
    PrLottieAnimation* animation = nullptr;
    REQUIRE(prLottieAnimationCreate(json, nullptr, &animation) == PrStatus_Ok);
    return animation;
}

// Returns a 100 by 100 animation with one shape layer that holds `shapes`, from frame 0 to 60.
String shapeLayer(PrStringView shapes, PrStringView ks = "{}") {
    return concat(R"({"w": 100, "h": 100, "fr": 30, "ip": 0, "op": 60, "layers": [{"ty": 4, "ip": 0, "op": 60, "st": 0, "ks": )",
        ks, R"(, "shapes": [)", shapes, "]}]}");
}

// Returns a 100 by 100 animation with a 3D solid square, 40 on a side, centered, and a camera with `zoom` at `camera`,
// facing the composition, if `camera` is not empty.
String cameraScene(PrStringView camera, float zoom) {
    String layers =
        R"({"ty": 1, "ddd": 1, "ip": 0, "op": 60, "st": 0, "sw": 40, "sh": 40, "sc": "#ff0000",
            "ks": {"a": {"k": [20, 20, 0]}, "p": {"k": [50, 50, 0]}}})";
    // The zoom is written with six decimals.
    if (!camera.isEmpty())
        layers = concat(R"({"ty": 13, "ip": 0, "op": 60, "st": 0, "pe": {"k": )", format("{:.6f}", zoom),
            R"(}, "ks": {"p": {"k": )", camera, "}}}, ", layers);
    return concat(R"({"w": 100, "h": 100, "fr": 30, "ip": 0, "op": 60, "layers": [)", layers, "]}");
}

// An item that a frame recorded, as a test reads it: its kind, and a shape's geometry and paint, or a layer.
struct Drawn {
    PrDrawItemKind kind;
    PrDrawGeometryKind geometry;                   // Shape
    const PrPath* PR_NULLABLE path;                // Shape of a path
    PrColor16 color;                               // Shape
    const PrDrawStroke* PR_NULLABLE stroke;        // Shape
    const PrDrawLayer* PR_NULLABLE layer;          // Layer
};

// A frame recorded into a picture, and its items in order, a scope before what it holds. The items point into the
// picture, which the frame holds.
class Frame {
public:
    Frame(const PrDrawPicture* picture, Array<Drawn> items) : picture_(picture), items_(move(items)) {}
    Frame(Frame&& other) : picture_(other.picture_), items_(move(other.items_)) { other.picture_ = nullptr; }
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;
    ~Frame() { prDrawPictureRelease(picture_); }

    uint32_t count() const { return items_.count(); }
    const Drawn& operator[](uint32_t index) const { return items_[index]; }
    const Drawn* begin() const { return items_.data(); }
    const Drawn* end() const { return items_.data() + items_.count(); }

    // Returns a frame of the same picture with only its shapes of paths.
    Frame paths() const {
        Array<Drawn> kept;
        for (const Drawn& d : items_) {
            if (d.kind == PrDrawItemKind_Shape && d.geometry == PrDrawGeometryKind_Path)
                kept.push(d);
        }
        prDrawPictureRetain(picture_);
        return Frame(picture_, move(kept));
    }

private:
    const PrDrawPicture* PR_NULLABLE picture_;
    Array<Drawn> items_;
};

void collect(PrDrawItems items, Array<Drawn>& out) {
    for (PrDrawItem item : items) {
        Drawn d{.kind = prDrawItemKind(item)};
        if (d.kind == PrDrawItemKind_Shape) {
            PrDrawGeometry geometry = prDrawItemGeometry(item);
            d.geometry = geometry.kind;
            d.path = geometry.kind == PrDrawGeometryKind_Path ? geometry.path : nullptr;
            d.color = prDrawItemColor(item);
            d.stroke = prDrawItemStroke(item);
        } else if (d.kind == PrDrawItemKind_Layer) {
            d.layer = prDrawItemLayer(item);
        }
        out.push(d);
        if (d.kind == PrDrawItemKind_Embed)
            collect(prDrawPictureItems(prDrawItemEmbed(item)->picture), out);
        else if (prDrawItemIsScope(item))
            collect(prDrawItemChildren(item), out);
    }
}

// Returns the items recorded for a frame.
Frame render(PrLottieAnimation* animation, double frame) {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    prLottieAnimationDraw(animation, frame, recorder);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    prDrawRecorderDestroy(recorder);
    Array<Drawn> items;
    collect(prDrawPictureItems(picture), items);
    return Frame(picture, move(items));
}

// Returns true if the item fills or strokes a rectangle.
bool isRect(const Drawn& d) {
    return d.kind == PrDrawItemKind_Shape && d.geometry == PrDrawGeometryKind_Rect;
}

// Returns the layer of the item if it is a projected layer, or null.
const PrDrawLayer* PR_NULLABLE projectedOf(const Drawn& d) {
    return d.kind == PrDrawItemKind_Layer && d.layer->projection != nullptr ? d.layer : nullptr;
}

// Returns a number property's value at `frame`, read from the property's JSON.
float valueAt(PrStringView property, double frame) {
    LottieAnimation a{};
    String json = concat(R"({"w": 1, "h": 1, "layers": [{"ty": 3, "ks": {"o": )", property, "}}]}");
    REQUIRE(lottieParse(json, PrLottieOptions{}, a) == PrStatus_Ok);
    uint32_t opacity = a.transforms.data[a.layers.data[0].transform].opacity;
    float value = lottieScalar(a, opacity, frame, -1);
    lottieReset(a);
    return value;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the C API reads, describes and draws") {
    CHECK(prTestLottieCApi() == 0);
}

TEST_CASE("text that is not JSON, or JSON that is not an animation, is refused") {
    PrLottieAnimation* animation = nullptr;
    CHECK(prLottieAnimationCreate("{", nullptr, &animation) == PrStatus_Syntax);
    CHECK(animation == nullptr);
    CHECK(prLottieAnimationCreate("{\"w\": 1}", nullptr, &animation) == PrStatus_InvalidData);
    CHECK(prLottieAnimationCreate("[]", nullptr, &animation) == PrStatus_InvalidData);
}

TEST_CASE("under a camera, a 3D layer is a projected group of its plane, and without one it draws flat") {
    PrLottieAnimation* flat = read(cameraScene("", 0));
    for (const Drawn& d : render(flat, 0))
        CHECK(projectedOf(d) == nullptr);
    // A camera at its default place, 200 in front of the center, leaves the plane where it was.
    PrLottieAnimation* centered = read(cameraScene("[50, 50, -200]", 200));
    Frame centeredFrame = render(centered, 0);
    const PrDrawLayer* projected = nullptr;
    for (const Drawn& d : centeredFrame) {
        if (projectedOf(d) != nullptr)
            projected = d.layer;
    }
    REQUIRE(projected != nullptr);
    // The layer's bounds hold the square, in the layer's plane.
    CHECK(projected->bounds.left <= 0.0f);
    CHECK(projected->bounds.right >= 40.0f);
    PrVec2 corner{};
    REQUIRE(prMatrix4MapPoint(projected->projection, PrVec2{0, 0}, &corner));
    CHECK(corner.x == doctest::Approx(30).epsilon(1e-4));
    CHECK(corner.y == doctest::Approx(30).epsilon(1e-4));
    // Moved 100 toward the plane, the camera sees it twice as large about the center.
    PrLottieAnimation* near = read(cameraScene("[50, 50, -100]", 200));
    Frame nearFrame = render(near, 0);
    for (const Drawn& d : nearFrame) {
        if (projectedOf(d) != nullptr)
            projected = d.layer;
    }
    REQUIRE(prMatrix4MapPoint(projected->projection, PrVec2{0, 0}, &corner));
    CHECK(corner.x == doctest::Approx(10).epsilon(1e-4));
    CHECK(corner.y == doctest::Approx(10).epsilon(1e-4));
    prLottieAnimationDestroy(near);
    prLottieAnimationDestroy(centered);
    prLottieAnimationDestroy(flat);
}

TEST_CASE("keyframes ease between their values and hold outside them") {
    PrStringView linear = R"({"a": 1, "k": [{"t": 10, "s": [0], "o": {"x": [0], "y": [0]}, "i": {"x": [1], "y": [1]}},
                                           {"t": 20, "s": [100]}]})";
    CHECK(valueAt(linear, 0) == 0.0f);
    CHECK(valueAt(linear, 15) == doctest::Approx(50));
    CHECK(valueAt(linear, 20) == 100.0f);
    CHECK(valueAt(linear, 99) == 100.0f);
    // The older form, in which a keyframe specifies its end value.
    PrStringView ending = R"({"a": 1, "k": [{"t": 0, "s": [10], "e": [30], "o": {"x": 0, "y": 0}, "i": {"x": 1, "y": 1}},
                                           {"t": 10}]})";
    CHECK(valueAt(ending, 5) == doctest::Approx(20));
    CHECK(valueAt(ending, 10) == 30.0f);
    PrStringView hold = R"({"a": 1, "k": [{"t": 0, "s": [10], "h": 1}, {"t": 10, "s": [30]}]})";
    CHECK(valueAt(hold, 9.9) == 10.0f);
    CHECK(valueAt(hold, 10) == 30.0f);
    // Ease in and out: slow at the ends, even at the middle.
    PrStringView eased = R"({"a": 1, "k": [{"t": 0, "s": [0], "o": {"x": [0.5], "y": [0]}, "i": {"x": [0.5], "y": [1]}},
                                          {"t": 10, "s": [100]}]})";
    CHECK(valueAt(eased, 5) == doctest::Approx(50));
    CHECK(valueAt(eased, 1) < 10.0f);
    CHECK(valueAt(eased, 9) > 90.0f);
}

TEST_CASE("easing is CSS's cubic bezier") {
    CHECK(lottieEase(0.25, 0.1, 0.25, 1, 0.5) == doctest::Approx(0.8024).epsilon(0.001));
    CHECK(lottieEase(0.42, 0, 1, 1, 0.5) == doctest::Approx(0.3153).epsilon(0.001));
    CHECK(lottieEase(0.3, 0.3, 0.7, 0.7, 0.2) == doctest::Approx(0.2));
}

TEST_CASE("a position moves along its spatial tangents") {
    LottieAnimation a{};
    PrStringView json = R"({"w": 1, "h": 1, "layers": [{"ty": 3, "ks": {"p": {"a": 1, "k": [
        {"t": 0, "s": [0, 0], "to": [0, -40], "ti": [0, -40], "o": {"x": 0, "y": 0}, "i": {"x": 1, "y": 1}},
        {"t": 10, "s": [100, 0]}]}}}]})";
    REQUIRE(lottieParse(json, PrLottieOptions{}, a) == PrStatus_Ok);
    const LottieTransform& t = a.transforms.data[a.layers.data[0].transform];
    PrVec2 middle = lottieTransformPosition(a, t, 5);
    CHECK(middle.x == doctest::Approx(50).epsilon(0.01));
    CHECK(middle.y == doctest::Approx(-30).epsilon(0.01));
    lottieReset(a);
}

TEST_CASE("a transform moves the anchor to the origin, scales, rotates and moves to the position") {
    LottieAnimation a{};
    PrStringView json = R"({"w": 1, "h": 1, "layers": [{"ty": 3, "ks": {"a": {"k": [10, 0]}, "p": {"k": [50, 50]},
        "s": {"k": [200, 200]}, "r": {"k": 90}}}]})";
    REQUIRE(lottieParse(json, PrLottieOptions{}, a) == PrStatus_Ok);
    PrAffine2 m = lottieTransformAffine(a, a.transforms.data[a.layers.data[0].transform], 0);
    PrVec2 p = prAffine2MapPoint(m, PrVec2{20, 0});
    // (20, 0) minus the anchor is (10, 0), doubled is (20, 0), rotated clockwise is (0, 20).
    CHECK(p.x == doctest::Approx(50));
    CHECK(p.y == doctest::Approx(70));
    lottieReset(a);
}

TEST_CASE("a fill paints the shapes before it, and a stroke after it paints first") {
    PrLottieAnimation* animation = read(shapeLayer(R"(
        {"ty": "rc", "p": {"k": [50, 50]}, "s": {"k": [20, 10]}, "r": {"k": 0}},
        {"ty": "st", "c": {"k": [0, 0, 1, 1]}, "o": {"k": 100}, "w": {"k": 2}},
        {"ty": "el", "p": {"k": [0, 0]}, "s": {"k": [4, 4]}},
        {"ty": "fl", "c": {"k": [1, 0, 0, 1]}, "o": {"k": 50}})"));
    Frame paths = render(animation, 0).paths();
    REQUIRE(paths.count() == 2);
    // The fill is last in the list, so it is found first and drawn first, and it applies to both shapes.
    CHECK(paths[0].stroke == nullptr);
    CHECK(prColorFromColor16(paths[0].color).r == 1.0f);
    CHECK(prColorFromColor16(paths[0].color).a == doctest::Approx(0.5));
    PrRect filled = prPathBounds(paths[0].path);
    CHECK(filled.left == doctest::Approx(-2));
    CHECK(filled.right == doctest::Approx(60));
    // The stroke applies only to the rectangle before it.
    REQUIRE(paths[1].stroke != nullptr);
    CHECK(paths[1].stroke->shape.width == 2.0f);
    PrRect stroked = prPathBounds(paths[1].path);
    CHECK(stroked.left == doctest::Approx(40));
    CHECK(stroked.top == doctest::Approx(45));
    prLottieAnimationDestroy(animation);
}

TEST_CASE("a group's shapes reach its parent's styles through its transform") {
    PrLottieAnimation* animation = read(shapeLayer(R"(
        {"ty": "gr", "it": [
            {"ty": "rc", "p": {"k": [0, 0]}, "s": {"k": [10, 10]}, "r": {"k": 0}},
            {"ty": "tr", "p": {"k": [30, 0]}, "o": {"k": 100}}]},
        {"ty": "fl", "c": {"k": [0, 1, 0, 1]}, "o": {"k": 100}})"));
    Frame paths = render(animation, 0).paths();
    REQUIRE(paths.count() == 1);
    PrRect bounds = prPathBounds(paths[0].path);
    CHECK(bounds.left == doctest::Approx(25));
    CHECK(bounds.right == doctest::Approx(35));
    prLottieAnimationDestroy(animation);
}

TEST_CASE("a layer draws only from its in point up to its out point") {
    PrLottieAnimation* animation = read(R"({"w": 10, "h": 10, "fr": 30, "ip": 0, "op": 60, "layers": [
        {"ty": 1, "ip": 10, "op": 20, "st": 0, "sw": 10, "sh": 10, "sc": "#ff0000", "ks": {}}]})");
    auto rects = [&](double frame) {
        uint32_t count = 0;
        for (const Drawn& c : render(animation, frame))
            count += isRect(c);
        return count;
    };
    CHECK(rects(5) == 0);
    CHECK(rects(10) == 1);
    CHECK(rects(19.5) == 1);
    CHECK(rects(20) == 0);
    prLottieAnimationDestroy(animation);
}

TEST_CASE("a precomp plays its composition at its own time, clipped to its size") {
    PrLottieAnimation* animation = read(R"({"w": 100, "h": 100, "fr": 30, "ip": 0, "op": 60,
        "assets": [{"id": "inner", "w": 10, "h": 10, "layers": [
            {"ty": 1, "ip": 0, "op": 5, "st": 0, "sw": 10, "sh": 10, "sc": "#00ff00", "ks": {}}]}],
        "layers": [{"ty": 0, "refId": "inner", "w": 10, "h": 10, "ip": 0, "op": 60, "st": 20, "ks": {}}]})");
    auto solids = [&](double frame) {
        uint32_t count = 0;
        for (const Drawn& c : render(animation, frame))
            count += isRect(c);
        return count;
    };
    // The layer starts its composition at frame 20, and the composition's solid lasts five frames.
    CHECK(solids(10) == 0);
    CHECK(solids(22) == 1);
    CHECK(solids(26) == 0);
    prLottieAnimationDestroy(animation);
}

TEST_CASE("a trim that wraps past the end of several contours joins none of them to another") {
    // Two separate squares, merged into one shape of two contours. The trim covers them whole, except for an offset
    // that moves the trim past the end and on from the start.
    PrLottieAnimation* animation = read(shapeLayer(R"(
        {"ty": "rc", "p": {"k": [15, 50]}, "s": {"k": [10, 10]}, "r": {"k": 0}},
        {"ty": "rc", "p": {"k": [75, 50]}, "s": {"k": [10, 10]}, "r": {"k": 0}},
        {"ty": "mm", "mm": 1},
        {"ty": "tm", "s": {"k": 0}, "e": {"k": 100}, "o": {"k": 36}, "m": 1},
        {"ty": "st", "c": {"k": [0, 0, 0, 1]}, "o": {"k": 100}, "w": {"k": 1}})"));
    Frame paths = render(animation, 0).paths();
    REQUIRE(paths.count() == 1);
    // Every segment stays on its own square's side of the gap between them.
    const PrPathVerb* verbs = prPathVerbs(paths[0].path);
    const PrVec2* points = prPathPoints(paths[0].path);
    uint32_t at = 0;
    PrVec2 last{0, 0};
    uint32_t crossings = 0;
    for (uint32_t i = 0; i < prPathVerbCount(paths[0].path); ++i) {
        uint32_t count = 0;
        if (verbs[i] == PrPathVerb_Move || verbs[i] == PrPathVerb_Line)
            count = 1;
        else if (verbs[i] == PrPathVerb_Quad)
            count = 2;
        else if (verbs[i] == PrPathVerb_Cubic)
            count = 3;
        if (count > 0) {
            PrVec2 end = points[at + count - 1];
            if (verbs[i] != PrPathVerb_Move && (last.x < 45) != (end.x < 45))
                ++crossings;
            last = end;
            at += count;
        }
    }
    CHECK(crossings == 0);
    prLottieAnimationDestroy(animation);
}

TEST_CASE("text is shaped a paragraph at a time, and each letter is its cluster's glyphs") {
    // Arabic letters join their neighbors, so in context each takes a form other than the one it has alone.
    PrFontSet* fonts = prFontSetCreate(nullptr);
    String path = format("{}/NotoSansArabic[wdth,wght].ttf", PR_FONTS_DIR);
    PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(path), 0, nullptr, &font) == PrStatus_Ok);
    prFontSetAdd(fonts, &descriptor, font);
    prFontRelease(font);
    PrTextShaper* shaper = prTextBuiltinCreate();
    PrLottieOptions options{};
    options.fonts = fonts;
    options.shaper = shaper;
    // Beh, yeh and teh, joined as a word, and alone as paragraphs of their own.
    auto layout = [&](const char* text, Array<Array<uint32_t>>& letters) {
        String json = concat(R"({"w": 100, "h": 100, "fr": 30, "ip": 0, "op": 60,
            "fonts": {"list": [{"fName": "Arabic", "fFamily": "Noto Sans Arabic", "fStyle": "Regular"}]},
            "layers": [{"ty": 5, "ip": 0, "op": 60, "st": 0, "ks": {},
                "t": {"d": {"k": [{"s": {"s": 20, "f": "Arabic", "t": ")", text, R"(", "j": 0}, "t": 0}]},
                      "p": {}, "m": {}, "a": []}}]})");
        LottieAnimation a{};
        REQUIRE(lottieParse(json, options, a) == PrStatus_Ok);
        for (uint32_t i = 0; i < a.letters.count; ++i) {
            const LottieLetter& letter = a.letters.data[i];
            if (letter.newline)
                continue;
            CHECK(letter.width > 0.0f);
            Array<uint32_t> ids;
            for (uint32_t g = 0; g < letter.glyphCount; ++g)
                ids.push(a.textGlyphs.data[letter.glyphs + g].id);
            letters.push(move(ids));
        }
        lottieReset(a);
    };
    Array<Array<uint32_t>> joined;
    Array<Array<uint32_t>> alone;
    layout("\\u0628\\u064a\\u062a", joined);
    layout("\\u0628\\r\\u064a\\r\\u062a", alone);
    REQUIRE(joined.count() == 3);
    REQUIRE(alone.count() == 3);
    for (uint32_t i = 0; i < 3; ++i) {
        CHECK(!joined[i].isEmpty());
        CHECK(joined[i] != alone[i]);
    }
    prTextShaperDestroy(shaper);
    prFontSetDestroy(fonts);
}

TEST_CASE("a gradient's stop count is read as a count of what its values hold, whatever the file says") {
    PrStringView rect = R"({"ty": "rc", "p": {"a": 0, "k": [50, 50]}, "s": {"a": 0, "k": [40, 40]}, "r": {"a": 0, "k": 0}})";
    // A count that the values cannot hold paints nothing. A fraction is truncated.
    struct Case {
        const char* count;
        uint32_t paths;
    };
    const Case cases[] = {{"1073741825", 0}, {"-1", 0}, {"1e30", 0}, {"2", 1}, {"1.5", 1}};
    for (auto [count, paths] : cases) {
        String fill = concat(R"({"ty": "gf", "o": {"a": 0, "k": 100}, "t": 1, "s": {"a": 0, "k": [0, 0]},
                               "e": {"a": 0, "k": [100, 0]}, "g": {"p": )"
            , count, R"(, "k": {"a": 0, "k": [0, 1, 0, 0, 1, 0, 0, 1]}}})");
        PrLottieAnimation* animation = read(shapeLayer(concat(rect, ", ", fill)));
        Frame commands = render(animation, 0).paths();
        CHECK(commands.count() == paths);
        prLottieAnimationDestroy(animation);
    }
}

TEST_CASE("a zig-zag's ridges are bounded, whatever the file asks for") {
    PrStringView rect = R"({"ty": "rc", "p": {"a": 0, "k": [50, 50]}, "s": {"a": 0, "k": [40, 40]}, "r": {"a": 0, "k": 0}})";
    PrStringView fill = R"({"ty": "fl", "o": {"a": 0, "k": 100}, "c": {"a": 0, "k": [1, 0, 0, 1]}})";
    const char* const ridges[] = {"1e30", "-1e30", "4"};
    for (const char* points : ridges) {
        String zigZag =
            concat(R"({"ty": "zz", "s": {"a": 0, "k": 5}, "r": {"a": 0, "k": )", points, R"(}, "pt": {"a": 0, "k": 1}})");
        PrLottieAnimation* animation = read(shapeLayer(concat(rect, ", ", zigZag, ", ", fill)));
        Frame commands = render(animation, 0).paths();
        REQUIRE(commands.count() == 1);
        CHECK(prPathPointCount(commands[0].path) < 1000000);
        prLottieAnimationDestroy(animation);
    }
}

TEST_CASE("a composition that holds precomps of itself draws its other layers once") {
    PrLottieAnimation* animation = read(R"({"w": 100, "h": 100, "fr": 30, "ip": 0, "op": 60,
        "assets": [{"id": "loop", "w": 10, "h": 10, "layers": [
            {"ty": 0, "refId": "loop", "w": 10, "h": 10, "ip": 0, "op": 60, "st": 0, "ks": {}},
            {"ty": 0, "refId": "loop", "w": 10, "h": 10, "ip": 0, "op": 60, "st": 0, "ks": {}},
            {"ty": 1, "ip": 0, "op": 60, "st": 0, "sw": 10, "sh": 10, "sc": "#00ff00", "ks": {}}]}],
        "layers": [{"ty": 0, "refId": "loop", "w": 10, "h": 10, "ip": 0, "op": 60, "st": 0, "ks": {}}]})");
    uint32_t solids = 0;
    for (const Drawn& c : render(animation, 0))
        solids += isRect(c);
    CHECK(solids == 1);
    prLottieAnimationDestroy(animation);
}
