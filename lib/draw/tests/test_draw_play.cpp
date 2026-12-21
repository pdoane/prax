#include "pr/draw.h"
#include "pr/draw_items.h"
#include "pr/draw_picture.h"
#include "pr/draw_play.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "draw/src/draw_keyed.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

using namespace pr;

// The pictures that one test makes, released at its end.
struct Fixture {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    Array<const PrDrawPicture*> pictures;

    ~Fixture() {
        for (const PrDrawPicture* picture : pictures)
            prDrawPictureRelease(picture);
        prDrawRecorderDestroy(recorder);
    }

    void fill(PrRect rect) {
        prDrawShape(recorder, prDrawGeometryRect(rect), PrDrawPaint{.color = PR_COLOR16(1, 0, 0, 1)});
    }

    const PrDrawPicture* finish() {
        const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
        pictures.push(picture);
        return picture;
    }
};

String dumpOf(const PrDrawPicture* picture) {
    PrRawString dump = prDrawPictureDump(picture);
    String out(prRawStringView(&dump));
    prRawStringReset(&dump);
    return out;
}

// Returns the facts of the play's picture recorded with its values (prDrawPlayRecord), which prDrawPlayFacts must give.
PrDrawPictureFacts flattenedFacts(const PrDrawPlay& play) {
    const PrDrawPicture* picture = prDrawPlayPicture(&play);
    PrDrawPictureFacts facts = prDrawPictureFacts(picture);
    prDrawPictureRelease(picture);
    return facts;
}

bool sameRect(PrRect a, PrRect b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

String flattened(const PrDrawPlay& play) {
    const PrDrawPicture* picture = prDrawPlayPicture(&play);
    String out = dumpOf(picture);
    prDrawPictureRelease(picture);
    return out;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a scroll scope's facts hold its content at every offset of its range") {
    Fixture f;
    prDrawRecorderBegin(f.recorder);
    prDrawPushScroll(f.recorder, 1, PrRect{0, 0, 10, 100});
    f.fill(PrRect{0, 0, 20, 20});
    prDrawPop(f.recorder);
    PrDrawPictureFacts facts = prDrawPictureFacts(f.finish());
    CHECK(facts.bounds.left == -10);
    CHECK(facts.bounds.top == -100);
    CHECK(facts.bounds.right == 20);
    CHECK(facts.bounds.bottom == 20);
    CHECK((facts.flags & PrDrawPictureFlag_Keyed) != 0);
    // An infinite range may move the content anywhere, which a clip around it cuts.
    prDrawRecorderBegin(f.recorder);
    prDrawPushClip(f.recorder, PrDrawClip{.geometry = prDrawGeometryRect(PrRect{0, 0, 50, 50})});
    prDrawPushScroll(f.recorder, 1, PrRect{-kPrF32Infinity, -kPrF32Infinity, kPrF32Infinity, kPrF32Infinity});
    f.fill(PrRect{0, 0, 20, 20});
    prDrawPop(f.recorder);
    prDrawPop(f.recorder);
    facts = prDrawPictureFacts(f.finish());
    CHECK(!facts.unbounded);
    CHECK(facts.bounds.right == 50);
}

TEST_CASE("a keyed layer is recorded whatever its values, and marks its picture as keyed") {
    Fixture f;
    prDrawRecorderBegin(f.recorder);
    PrDrawLayer layer = prDrawLayerDefault();
    layer.key = 2;
    layer.opacity = 0;
    prDrawPushLayer(f.recorder, &layer);
    f.fill(PrRect{0, 0, 4, 4});
    prDrawPop(f.recorder);
    const PrDrawPicture* picture = f.finish();
    CHECK((prDrawPictureFacts(picture).flags & PrDrawPictureFlag_Keyed) != 0);
    CHECK(prStringContains(dumpOf(picture), "layer 0 0 4 4 key 2 opacity 0"));
}

TEST_CASE("slots and regions mark their pictures, and a scope that holds only regions is kept") {
    Fixture f;
    prDrawRecorderBegin(f.recorder);
    prDrawPushTransform(f.recorder, PrDrawTransform{.affine = prDAffine2Translate(5, 5)});
    prDrawRegion(f.recorder, 3, prDrawGeometryRect(PrRect{0, 0, 10, 10}));
    prDrawPop(f.recorder);
    prDrawSlot(f.recorder, 4, PrRect{0, 0, 8, 8});
    const PrDrawPicture* picture = f.finish();
    PrDrawPictureFacts facts = prDrawPictureFacts(picture);
    CHECK((facts.flags & PrDrawPictureFlag_Regions) != 0);
    CHECK((facts.flags & PrDrawPictureFlag_Slots) != 0);
    // A region widens no bounds; a slot's bounds are its own.
    CHECK(facts.bounds.right == 8);
    CHECK(dumpOf(picture) == "transform 1 0 0 1 5 5\n"
        "  region 3 rect 0 0 10 10\n"
        "slot 4 0 0 8 8\n");
}

TEST_CASE("a play's picture with no keys and no slots is its picture") {
    Fixture f;
    prDrawRecorderBegin(f.recorder);
    f.fill(PrRect{0, 0, 4, 4});
    const PrDrawPicture* picture = f.finish();
    PrDrawPlay play{.picture = picture};
    const PrDrawPicture* played = prDrawPlayPicture(&play);
    CHECK(played == picture);
    prDrawPictureRelease(played);
}

TEST_CASE("recording a play gives its keyed scopes their values, in every picture that it embeds, and fills its slots") {
    Fixture f;
    // A picture that a scroll scope's content embeds takes the play's values too.
    prDrawRecorderBegin(f.recorder);
    PrDrawLayer layer = prDrawLayerDefault();
    layer.key = 2;
    prDrawPushLayer(f.recorder, &layer);
    f.fill(PrRect{0, 0, 4, 4});
    prDrawPop(f.recorder);
    const PrDrawPicture* inner = f.finish();
    prDrawRecorderBegin(f.recorder);
    prDrawPushScroll(f.recorder, 1, PrRect{0, 0, 0, 100});
    prDrawEmbed(f.recorder, inner, PrDVec2{1, 1});
    prDrawPop(f.recorder);
    prDrawSlot(f.recorder, 7, PrRect{0, 0, 2, 2});
    const PrDrawPicture* outer = f.finish();
    prDrawRecorderBegin(f.recorder);
    f.fill(PrRect{0, 0, 6, 6});
    const PrDrawPicture* filling = f.finish();
    PrDrawValue values[2] = {
        {.key = 1, .flags = PrDrawValueFlag_Scroll, .scroll = PrDVec2{0, 3}},
        {
            .key = 2,
            .flags = PrDrawValueFlag_Opacity | PrDrawValueFlag_Transform,
            .opacity = 0.5f,
            .transform = {.affine = prDAffine2Translate(2, 0)},
        },
    };
    PrDrawSlotFill fill{.key = 7, .play = {.picture = filling}};
    PrDrawPlay play{.picture = outer, .values = values, .valueCount = 2, .slotCount = 1, .slots = &fill};
    CHECK(flattened(play) == "transform 1 0 0 1 0 -3\n"
        "  transform 1 0 0 1 1 1\n"
        "    transform 1 0 0 1 2 0\n"
        "      layer 0 0 4 4 opacity 0.5\n"
        "        shape rect 0 0 4 4 color 1 0 0 1\n"
        "clip rect 0 0 2 2\n"
        "  embed 0 0\n"
        "    shape rect 0 0 6 6 color 1 0 0 1\n");
    // Without values, the scopes play as recorded, and an empty slot draws nothing.
    PrDrawPlay bare{.picture = outer};
    CHECK(flattened(bare) == "transform 1 0 0 1 1 1\n"
        "  shape rect 0 0 4 4 color 1 0 0 1\n");
}

TEST_CASE("a play's facts place a moved keyed layer where its value moves it, at a cost that follows its keys") {
    Fixture f;
    prDrawRecorderBegin(f.recorder);
    // Siblings that no value moves, which reading the facts as played does not visit.
    for (int i = 0; i < 64; ++i)
        f.fill(PrRect{0, float(i), 4, float(i) + 1});
    prDrawPushTransform(f.recorder, PrDrawTransform{.affine = prDAffine2Translate(10, 0)});
    PrDrawLayer layer = prDrawLayerDefault();
    layer.key = 2;
    prDrawPushLayer(f.recorder, &layer);
    f.fill(PrRect{0, 0, 4, 4});
    prDrawPop(f.recorder);
    prDrawPop(f.recorder);
    const PrDrawPicture* picture = f.finish();
    CHECK(sameRect(prDrawPictureFacts(picture).bounds, PrRect{0, 0, 14, 64}));

    // The picture's keyed index holds its root and the one scope on the way to the keyed layer, and the root's facts of
    // what no value moves.
    const DrawKeyedIndex& index = drawKeyedIndex(picture);
    REQUIRE(index.entries.count == 3);
    CHECK(index.entries.data[0].childCount == 1);
    CHECK(sameRect(index.entries.data[0].still.bounds, PrRect{0, 0, 4, 64}));

    PrDrawValue value{
        .key = 2,
        .flags = PrDrawValueFlag_Transform,
        .transform = {.affine = prDAffine2Translate(0, 100)},
    };
    PrDrawPlay play{.picture = picture, .values = &value, .valueCount = 1};
    PrDrawPictureFacts facts = prDrawPlayFacts(&play);
    CHECK(sameRect(facts.bounds, PrRect{0, 0, 14, 104}));
    CHECK(sameRect(facts.bounds, flattenedFacts(play).bounds));
    CHECK(facts.flags == prDrawPictureFacts(picture).flags);

    // A scope's facts as played are in the space that it is recorded in.
    PrDrawItem moved{};
    for (PrDrawItem item : prDrawPictureItems(picture))
        moved = item;
    REQUIRE(prDrawItemKind(moved) == PrDrawItemKind_Transform);
    CHECK(sameRect(prDrawPlayItemFacts(&play, picture, moved).bounds, PrRect{10, 100, 14, 104}));

    // A value that does not place the layer, and a play without values, leave the facts as recorded.
    value.flags = PrDrawValueFlag_Opacity;
    value.opacity = 0.5f;
    CHECK(sameRect(prDrawPlayFacts(&play).bounds, PrRect{0, 0, 14, 64}));
    PrDrawPlay bare{.picture = picture};
    CHECK(sameRect(prDrawPlayFacts(&bare).bounds, PrRect{0, 0, 14, 64}));
    PrDrawPlay none{};
    CHECK(prRectIsEmpty(prDrawPlayFacts(&none).bounds));
}

TEST_CASE("a play's facts cover a projected keyed layer's plane, in a picture that it embeds") {
    Fixture f;
    prDrawRecorderBegin(f.recorder);
    PrDrawLayer layer = prDrawLayerDefault();
    layer.key = 3;
    layer.bounds = PrRect{0, 0, 10, 10};
    prDrawPushLayer(f.recorder, &layer);
    f.fill(PrRect{0, 0, 10, 10});
    prDrawPop(f.recorder);
    const PrDrawPicture* inner = f.finish();
    prDrawRecorderBegin(f.recorder);
    f.fill(PrRect{0, 0, 2, 2});
    prDrawPushScroll(f.recorder, 1, PrRect{0, 0, 0, 0});
    prDrawEmbed(f.recorder, inner, PrDVec2{5, 5});
    prDrawPop(f.recorder);
    const PrDrawPicture* outer = f.finish();
    CHECK(sameRect(prDrawPictureFacts(outer).bounds, PrRect{0, 0, 15, 15}));

    PrDrawValue value{
        .key = 3,
        .flags = PrDrawValueFlag_Projection,
        .projection = prMatrix4FromAffine2(prAffine2Concat(prAffine2Scale(PrVec2{2, 2}), prAffine2Translate(PrVec2{50, 0}))),
    };
    PrDrawPlay play{.picture = outer, .values = &value, .valueCount = 1};
    PrDrawPictureFacts facts = prDrawPlayFacts(&play);
    // The plane of the layer's bounds, scaled and moved, then moved with the embed.
    CHECK(sameRect(facts.bounds, PrRect{0, 0, 75, 25}));
    CHECK(sameRect(facts.bounds, flattenedFacts(play).bounds));

    // The facts of the embedded picture's layer, played in its own picture, are where the projection places it.
    PrDrawItem projected = *prDrawPictureItems(inner).begin();
    CHECK(sameRect(prDrawPlayItemFacts(&play, inner, projected).bounds, PrRect{50, 0, 70, 20}));
}
