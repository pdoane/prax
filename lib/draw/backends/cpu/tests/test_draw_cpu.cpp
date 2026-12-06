#include "pr/array.h"
#include "pr/color_space.h"
#include "pr/draw_cpu.h"
#include "pr/draw_filter.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/span.h"
#include "pr/string.h"
#include "pr/vec.h"

#include "tools/harness/harness_gpu.h"
#include "tools/harness/harness_textures.h"

#include "tools/harness/test.h"

using namespace harness;

extern "C" int prTestDrawCpuCApi(void);

namespace pr_impl {

namespace {

using namespace pr;

// Returns a cpu renderer on the memory device that the tests' textures are on (harnessMemoryDevice).
PrDrawRenderer* memoryRenderer() {
    PrDrawCpuOptions options = prDrawCpuOptionsDefault();
    return prDrawCpuCreate(harnessMemoryDevice(), &options);
}

// Creates a texture of Rgba8 texels on the shared memory device. The caller releases the texture.
PrGpuTexture memoryTexture(PrPixelView texels) {
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, texels.extent, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureCreate(harnessMemoryDevice(), &desc, &texture) == PrStatus_Ok);
    prGpuTextureWrite(harnessMemoryDevice(), texture, PrIVec2{0, 0}, texels);
    return texture;
}

// Records a rectangle filled with the source placed over it.
void drawImageRect(PrDrawList* list, const PrDrawSource& source, PrRect destination, PrDrawSampling sampling) {
    PrDrawBrush brush = prDrawBrushImage(source, destination, sampling);
    prDrawListRect(list, destination, {.brush = &brush});
}

struct Target {
    Array<uint8_t> bytes;
    PrPixels pixels;
    PrPixelFormat format;
};

Target target(uint32_t width, uint32_t height, PrPixelFormat format = PrPixelFormat_Rgba8) {
    Target t;
    t.bytes = Array<uint8_t>(size_t(width) * height * 4);
    t.pixels = PrPixels{t.bytes.data(), size_t(width) * 4, {width, height}};
    t.format = format;
    return t;
}

PrStatus render(Target& t, const PrDrawList* list) {
    PrDrawRenderer* renderer = memoryRenderer();
    PrStatus status = prDrawRendererRenderPixels(renderer, list, t.pixels, t.format);
    prDrawRendererDestroy(renderer);
    return status;
}

// Returns one pixel's bytes as "r g b a".
String pixel(const Target& t, uint32_t x, uint32_t y) {
    const uint8_t* p = t.bytes.data() + y * t.pixels.stride + x * 4;
    return format("{} {} {} {}", p[0], p[1], p[2], p[3]);
}

// Returns the alpha of each pixel of a row, as text.
String alphaRow(const Target& t, uint32_t y) {
    String text;
    for (uint32_t x = 0; x < t.pixels.extent.x; ++x) {
        if (x != 0)
            text.append(' ');
        formatTo(text, "{}", t.bytes[uint32_t(y * t.pixels.stride + x * 4 + 3)]);
    }
    return text;
}

PrDrawStroke stroke(float width) {
    PrDrawStroke s = prDrawStrokeDefault();
    s.shape.width = width;
    return s;
}

constexpr PrColor kBlack{0, 0, 0, 1};
constexpr PrColor kWhite{1, 1, 1, 1};

// Returns a filter of `nodes`, in order, over `region`.
const PrDrawFilter* graphOf(Span<const PrDrawFilterNode> nodes, PrRect region) {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    prDrawFilterBuilderSetRegion(builder, region);
    for (const PrDrawFilterNode& node : nodes)
        prDrawFilterBuilderAdd(builder, &node);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    return filter;
}

// Draws `rect` in `color` through the filter, which the call releases.
void drawFiltered(PrDrawList* list, const PrDrawFilter* filter, PrRect rect, PrColor color) {
    PrDrawGroup group = prDrawGroupDefault();
    group.bounds = prDrawFilterRegion(filter);
    group.filter = filter;
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, rect, {.color = color});
    prDrawListPopGroup(list);
    prDrawFilterRelease(filter);
}

// Creates a list of two halves, red then blue, over (0, 0) to (2, 1).
PrDrawList* halves() {
    PrDrawList* list = prDrawListCreate();
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.color = PrColor{1, 0, 0, 1}});
    prDrawListRect(list, PrRect{1, 0, 2, 1}, {.color = PrColor{0, 0, 1, 1}});
    return list;
}

// A plane tilted back about its horizontal center line by `radians`, seen from `distance` in front, and placed at
// `center`.
PrMatrix4 tiltedPlane(float radians, float distance, PrVec2 center) {
    PrMatrix4 tilt = prMatrix4Rotate(PrVec3{1, 0, 0}, radians);
    PrMatrix4 eye = prMatrix4Perspective(distance);
    PrMatrix4 place = prMatrix4Translate(PrVec3{center.x, center.y, 0});
    PrMatrix4 seen = prMatrix4Concat(&tilt, &eye);
    return prMatrix4Concat(&seen, &place);
}

// Returns the 4x4 matrix that applies `plane` to the z = 0 plane.
PrMatrix4 liftPlane(const PrMatrix3& plane) {
    PrMatrix4 m{};
    const uint32_t index[3] = {0, 1, 3};
    for (uint32_t row = 0; row < 3; ++row) {
        for (uint32_t column = 0; column < 3; ++column)
            m.m[index[row]][index[column]] = plane.m[row][column];
    }
    m.m[2][2] = 1;
    return m;
}

void pushProjected(PrDrawList* list, const PrMatrix4* projection, PrRect bounds) {
    PrDrawGroup group = prDrawGroupDefault();
    group.bounds = bounds;
    group.projection = projection;
    prDrawListPushGroup(list, &group);
}

// Returns the number of bytes in which two renders differ by more than `tolerance`.
uint32_t differences(const Target& a, const Target& b, uint32_t tolerance) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < a.bytes.count(); ++i)
        count += a.bytes[i] > b.bytes[i] + tolerance || b.bytes[i] > a.bytes[i] + tolerance;
    return count;
}

uint32_t alphaAt(const Target& t, uint32_t x, uint32_t y) {
    return t.bytes[uint32_t(y * t.pixels.stride + x * 4 + 3)];
}

constexpr PrColor kRed{1, 0, 0, 1};
constexpr PrColor kGreen{0, 1, 0, 1};
constexpr PrColor kBlue{0, 0, 1, 1};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public header compiles as C") {
    CHECK(prTestDrawCpuCApi() == 0);
}

TEST_CASE("clearing replaces every pixel with the premultiplied tint") {
    Target t = target(2, 2);
    PrDrawList* list = prDrawListCreate();
    prDrawListClearRect(list, PrRect{0, 0, 64, 64}, PrColor{1, 0.5f, 0, 0.5f});
    CHECK(render(t, list) == PrStatus_Ok);
    CHECK(pixel(t, 0, 0) == "128 64 0 128");
    CHECK(pixel(t, 1, 1) == "128 64 0 128");
    prDrawListRelease(list);
}

TEST_CASE("an isolated group whose contents read nothing beneath them draws as it does in an offscreen") {
    // `layered` adds a rectangle off the target that multiplies, which needs the offscreen and draws nothing.
    // `surround` draws the group onto the target, into a knockout group, or under an antialiased clip whose edges cut
    // the pixels where the group's shapes overlap. The last two draw the group into an offscreen anyway.
    auto record = [](uint32_t surround, bool layered) {
        PrDrawList* list = prDrawListCreate();
        prDrawListRect(list, PrRect{0, 0, 32, 32}, {.color = PrColor{0.9f, 0.8f, 0.2f, 1}});
        PrDrawGroup knockout = prDrawGroupDefault();
        knockout.bounds = PrRect{0, 0, 32, 32};
        knockout.knockout = true;
        if (surround == 1)
            prDrawListPushGroup(list, &knockout);
        if (surround == 2)
            prDrawListPushClipRect(list, PrRect{3.5f, 3.5f, 16.5f, 15.5f}, PrDrawEdges_Antialiased);
        // A clip whose edges cut pixels outside the group's box covers the box whole.
        if (surround == 3)
            prDrawListPushClipRect(list, PrRect{1.5f, 1.5f, 30.5f, 31.5f}, PrDrawEdges_Antialiased);
        PrDrawGroup group = prDrawGroupDefault();
        group.bounds = PrRect{2, 2, 30, 30};
        group.isolated = true;
        prDrawListPushGroup(list, &group);
        prDrawListRect(list, PrRect{1.5f, 1.5f, 20, 20}, {.color = PrColor{1, 0, 0, 0.7f}});
        prDrawListEllipse(list, PrVec2{18, 18}, PrVec2{12, 9}, 0, {.color = PrColor{0, 1, 0, 0.5f}});
        if (layered)
            prDrawListRect(list, PrRect{-9, -9, -8, -8}, {.color = kBlack, .blendMode = PrDrawBlendMode_Multiply});
        prDrawListPopGroup(list);
        if (surround >= 2)
            prDrawListPopClip(list);
        if (surround == 1)
            prDrawListPopGroup(list);
        return list;
    };
    for (uint32_t surround = 0; surround < 4; ++surround) {
        CAPTURE(surround);
        PrDrawList* direct = record(surround, false);
        PrDrawList* layered = record(surround, true);
        Target drawn = target(32, 32);
        Target expected = target(32, 32);
        render(drawn, direct);
        render(expected, layered);
        // The offscreen holds 8 bits, which round once more than a direct draw. The group's box clips the rectangle
        // that starts outside it in both.
        uint32_t most = 0;
        for (uint32_t i = 0; i < drawn.bytes.count(); ++i) {
            int32_t d = int32_t(drawn.bytes[i]) - int32_t(expected.bytes[i]);
            uint32_t size = uint32_t(d < 0 ? -d : d);
            most = size > most ? size : most;
        }
        CHECK(most <= 1);
        prDrawListRelease(direct);
        prDrawListRelease(layered);
    }
}

TEST_CASE("fills blend over what is drawn, by coverage") {
    Target t = target(4, 1);
    PrDrawList* list = prDrawListCreate();
    prDrawListClearRect(list, PrRect{0, 0, 64, 64}, kWhite);
    prDrawListRect(list, PrRect{0, 0, 1.5f, 1}, {.color = kBlack});
    prDrawListRect(list, PrRect{3, 0, 4, 1}, {.color = PrColor{1, 0, 0, 0.5f}});
    render(t, list);
    CHECK(pixel(t, 0, 0) == "0 0 0 255");
    CHECK(pixel(t, 1, 0) == "127 127 127 255");
    CHECK(pixel(t, 2, 0) == "255 255 255 255");
    CHECK(pixel(t, 3, 0) == "255 127 127 255");
    prDrawListRelease(list);
}

TEST_CASE("shapes take the transform in force and the antialiasing they were recorded with") {
    Target t = target(4, 2);
    PrDrawList* list = prDrawListCreate();
    prDrawListPushTransformAffine2(list, prAffine2Translate(PrVec2{2, 0}));
    prDrawListRect(list, PrRect{0, 0, 1.4f, 1}, {.color = PrColor{0, 1, 0, 1}, .edges = PrDrawEdges_Aliased});
    prDrawListPopTransform(list);
    render(t, list);
    CHECK(pixel(t, 1, 0) == "0 0 0 0");
    CHECK(pixel(t, 2, 0) == "0 255 0 255");
    CHECK(pixel(t, 3, 0) == "0 0 0 0");
    CHECK(pixel(t, 2, 1) == "0 0 0 0");
    prDrawListRelease(list);
}

TEST_CASE("transforms nest, the inner one applied first") {
    Target t = target(8, 1);
    PrDrawList* list = prDrawListCreate();
    prDrawListPushTransformAffine2(list, prAffine2Translate(PrVec2{4, 0}));
    prDrawListPushTransformAffine2(list, prAffine2Scale(PrVec2{2, 1}));
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.color = kBlack});
    prDrawListPopTransform(list);
    prDrawListPopTransform(list);
    render(t, list);
    CHECK(alphaRow(t, 0) == "0 0 0 0 255 255 0 0");
    prDrawListRelease(list);
}

TEST_CASE("a part of a list renders as its commands do in place") {
    PrDrawList* list = prDrawListCreate();
    prDrawListPushTransformAffine2(list, prAffine2Translate(PrVec2{4, 0}));
    prDrawListRect(list, PrRect{-4, 0, -3, 1}, {.color = kBlack});
    PrDrawGroup group = prDrawGroupDefault();
    group.opacity = 0.5f;
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, PrRect{0, 0, 2, 1}, {.color = kBlack});
    prDrawListPopGroup(list);
    prDrawListPopTransform(list);
    const PrDrawCommand* commands = prDrawListCommands(list);
    PrDrawTransform root = prDrawTransformFromAffine2(prAffine2Identity());
    PrDrawPart part{.first = 2, .count = 3, .transform = prDrawTransformPush(&root, &commands[0])};
    Target t = target(8, 1);
    PrDrawRenderer* renderer = memoryRenderer();
    CHECK(prDrawRendererRenderPartPixels(renderer, list, &part, t.pixels, t.format) == PrStatus_Ok);
    prDrawRendererDestroy(renderer);
    CHECK(alphaRow(t, 0) == "0 0 0 0 128 128 0 0");
    prDrawListRelease(list);
}

TEST_CASE("paths, rounded rectangles and ellipses fill, clipped to the target") {
    Target t = target(8, 8, PrPixelFormat_Bgra8);
    PrDrawList* list = prDrawListCreate();
    PrPath* path = prPathCreate();
    prPathAddRect(path, PrRect{-4, -4, 2, 2});
    prDrawListPath(list, path, PrPathFillRule_NonZero, {.color = PrColor{1, 0, 0, 1}});
    prPathDestroy(path);
    prDrawListCornerRect(list, PrCornerRect{PrRect{4, 4, 8, 8}, {prCornerRound(PrVec2{4, 4}), {}, {}, {}}},
        {.color = PrColor{0, 0, 1, 1}});
    render(t, list);
    CHECK(pixel(t, 0, 0) == "0 0 255 255");
    CHECK(pixel(t, 2, 2) == "0 0 0 0");
    CHECK(pixel(t, 7, 7) == "255 0 0 255");
    CHECK(pixel(t, 4, 4) == "0 0 0 0");
    prDrawListRelease(list);
}

TEST_CASE("a stroke covers its width along the shape") {
    Target t = target(6, 6);
    PrDrawList* list = prDrawListCreate();
    PrDrawStroke two = stroke(2);
    prDrawListRect(list, PrRect{1, 1, 5, 5}, {.color = kBlack, .stroke = &two});
    render(t, list);
    CHECK(alphaRow(t, 0) == "255 255 255 255 255 255");
    CHECK(alphaRow(t, 1) == "255 255 255 255 255 255");
    CHECK(alphaRow(t, 2) == "255 255 0 0 255 255");
    prDrawListRelease(list);
}

TEST_CASE("clips intersect, each lasting until its pop") {
    Target t = target(8, 1);
    PrDrawList* list = prDrawListCreate();
    prDrawListPushClipRect(list, PrRect{1, 0, 6, 1}, PrDrawEdges_Antialiased);
    PrPath* path = prPathCreate();
    prPathAddRect(path, PrRect{3, 0, 8, 1});
    prDrawListPushClipPath(list, path, PrPathFillRule_NonZero, PrDrawEdges_Antialiased);
    prPathDestroy(path);
    prDrawListRect(list, PrRect{0, 0, 8, 1}, {.color = kBlack});
    prDrawListPopClip(list);
    prDrawListRect(list, PrRect{0, 0, 2.5f, 1}, {.color = kBlack});
    prDrawListPopClip(list);
    render(t, list);
    CHECK(alphaRow(t, 0) == "0 255 128 255 255 255 0 0");
    prDrawListRelease(list);
}

TEST_CASE("a clip's edge is antialiased unless it was recorded aliased") {
    Target t = target(4, 1);
    PrDrawList* list = prDrawListCreate();
    prDrawListPushClipRect(list, PrRect{0, 0, 1.5f, 1}, PrDrawEdges_Antialiased);
    prDrawListRect(list, PrRect{0, 0, 4, 1}, {.color = kBlack});
    prDrawListPopClip(list);
    prDrawListPushClipRect(list, PrRect{2, 0, 3.4f, 1}, PrDrawEdges_Aliased);
    prDrawListRect(list, PrRect{0, 0, 4, 1}, {.color = kBlack, .edges = PrDrawEdges_Aliased});
    prDrawListPopClip(list);
    render(t, list);
    CHECK(alphaRow(t, 0) == "255 128 255 0");
    prDrawListRelease(list);
}

TEST_CASE("composite operators combine by their factors") {
    // Each operator in a clip that covers its own pixel, over white.
    Target t = target(4, 1);
    PrDrawList* list = prDrawListCreate();
    prDrawListClearRect(list, PrRect{0, 0, 64, 64}, kWhite);
    auto cell = [&](uint32_t x, PrDrawComposite op, PrColor tint) {
        prDrawListPushClipRect(list, PrRect{float(x), 0, float(x + 1), 1}, PrDrawEdges_Antialiased);
        prDrawListRect(list, PrRect{float(x), 0, float(x + 1), 1}, {.color = tint, .composite = op});
        prDrawListPopClip(list);
    };
    cell(0, PrDrawComposite_Clear, kBlack);
    cell(1, PrDrawComposite_Copy, PrColor{1, 0, 0, 0.5f});
    cell(2, PrDrawComposite_DestinationOut, PrColor{0, 0, 0, 0.5f});
    cell(3, PrDrawComposite_DestinationOver, kBlack);
    render(t, list);
    CHECK(pixel(t, 0, 0) == "0 0 0 0");
    CHECK(pixel(t, 1, 0) == "128 0 0 128");
    CHECK(pixel(t, 2, 0) == "128 128 128 128");
    CHECK(pixel(t, 3, 0) == "255 255 255 255");
    prDrawListRelease(list);
}

TEST_CASE("an operator acts where its shape covers, and a group's reaches the whole clip") {
    Target t = target(4, 1);
    PrDrawList* list = prDrawListCreate();
    prDrawListClearRect(list, PrRect{0, 0, 64, 64}, kWhite);
    prDrawListPushClipRect(list, PrRect{0, 0, 3, 1}, PrDrawEdges_Antialiased);
    prDrawListRect(list, PrRect{1, 0, 2, 1}, {.color = PrColor{1, 0, 0, 1}, .composite = PrDrawComposite_Copy});
    prDrawListPopClip(list);
    render(t, list);
    CHECK(pixel(t, 0, 0) == "255 255 255 255");
    CHECK(pixel(t, 1, 0) == "255 0 0 255");
    CHECK(pixel(t, 2, 0) == "255 255 255 255");
    // The shape in a group whose operator replaces the whole clip, which is how Canvas 2D composites.
    prDrawListClear(list);
    prDrawListClearRect(list, PrRect{0, 0, 64, 64}, kWhite);
    prDrawListPushClipRect(list, PrRect{0, 0, 3, 1}, PrDrawEdges_Antialiased);
    PrDrawGroup copy = prDrawGroupDefault();
    copy.composite = PrDrawComposite_Copy;
    prDrawListPushGroup(list, &copy);
    prDrawListRect(list, PrRect{1, 0, 2, 1}, {.color = PrColor{1, 0, 0, 1}, .composite = PrDrawComposite_Copy});
    prDrawListPopGroup(list);
    prDrawListPopClip(list);
    render(t, list);
    CHECK(pixel(t, 0, 0) == "0 0 0 0");
    CHECK(pixel(t, 1, 0) == "255 0 0 255");
    CHECK(pixel(t, 2, 0) == "0 0 0 0");
    CHECK(pixel(t, 3, 0) == "255 255 255 255");
    prDrawListRelease(list);
}

TEST_CASE("a shape's coverage mixes its operator's result with what lies beneath") {
    // Destination-in with half alpha keeps half of the destination where the shape covers, three quarters where it
    // covers half a pixel, and all of it outside.
    Target t = target(4, 1);
    PrDrawList* list = prDrawListCreate();
    prDrawListClearRect(list, PrRect{0, 0, 64, 64}, kWhite);
    prDrawListRect(list, PrRect{0, 0, 1.5f, 1},
        {.color = PrColor{0, 0, 0, 0.5f}, .composite = PrDrawComposite_DestinationIn});
    render(t, list);
    CHECK(pixel(t, 0, 0) == "128 128 128 128");
    CHECK(pixel(t, 1, 0) == "191 191 191 191");
    CHECK(pixel(t, 2, 0) == "255 255 255 255");
    prDrawListRelease(list);
}

TEST_CASE("clearing replaces the target within the clip only") {
    Target t = target(3, 1);
    PrDrawList* list = prDrawListCreate();
    prDrawListClearRect(list, PrRect{0, 0, 64, 64}, kWhite);
    prDrawListPushClipRect(list, PrRect{1, 0, 2, 1}, PrDrawEdges_Antialiased);
    prDrawListClearRect(list, PrRect{0, 0, 64, 64}, PrColor{0, 0, 1, 1});
    prDrawListPopClip(list);
    render(t, list);
    CHECK(pixel(t, 0, 0) == "255 255 255 255");
    CHECK(pixel(t, 1, 0) == "0 0 255 255");
    CHECK(pixel(t, 2, 0) == "255 255 255 255");
    prDrawListRelease(list);
}

TEST_CASE("blend modes mix the colors before compositing") {
    Target t = target(3, 1);
    PrDrawList* list = prDrawListCreate();
    prDrawListClearRect(list, PrRect{0, 0, 64, 64}, PrColor{0.5f, 0.5f, 0.5f, 1});
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.color = PrColor{1, 0, 0.5f, 1}, .blendMode = PrDrawBlendMode_Multiply});
    prDrawListRect(list, PrRect{1, 0, 2, 1}, {.color = PrColor{1, 0, 0.5f, 1}, .blendMode = PrDrawBlendMode_Screen});
    prDrawListRect(list, PrRect{2, 0, 3, 1},
        {.color = PrColor{1, 0, 0.5f, 1}, .blendMode = PrDrawBlendMode_Difference});
    render(t, list);
    CHECK(pixel(t, 0, 0) == "128 0 64 255");
    CHECK(pixel(t, 1, 0) == "255 128 192 255");
    CHECK(pixel(t, 2, 0) == "127 128 1 255");
    prDrawListRelease(list);
}

TEST_CASE("a render larger than the limit is refused") {
    PrDrawRenderer* renderer = memoryRenderer();
    PrDrawList* list = prDrawListCreate();
    PrGpuDevice* device = prDrawRendererDevice(renderer);
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
    PrDrawTarget huge{.extent = {kPrDrawRenderMaxSize + 1, 1}, .format = PrPixelFormat_Rgba8, .commands = commands};
    PrDrawFrame* frame = prDrawFrameCreate(renderer);
    CHECK(prDrawFramePrepare(frame, list, &huge) == PrStatus_Limit);
    prGpuDeviceWait(device, prGpuCommandsSubmit(commands));
    prDrawFrameDestroy(frame);
    prDrawListRelease(list);
    prDrawRendererDestroy(renderer);
}

TEST_CASE("a group composites its result by its own operator") {
    Target t = target(3, 1);
    PrDrawList* list = prDrawListCreate();
    prDrawListClearRect(list, PrRect{0, 0, 64, 64}, kWhite);
    PrDrawGroup difference = prDrawGroupDefault();
    difference.blendMode = PrDrawBlendMode_Difference;
    prDrawListPushGroup(list, &difference);
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.color = kWhite});
    prDrawListPopGroup(list);
    PrDrawGroup group = prDrawGroupDefault();
    group.opacity = 0.5f;
    group.composite = PrDrawComposite_DestinationOut;
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, PrRect{1, 0, 2, 1}, {.color = kBlack});
    prDrawListPopGroup(list);
    render(t, list);
    CHECK(pixel(t, 0, 0) == "0 0 0 255");
    CHECK(pixel(t, 1, 0) == "127 127 127 127");
    CHECK(pixel(t, 2, 0) == "255 255 255 255");
    prDrawListRelease(list);
}

TEST_CASE("a gradient brush paints each pixel at its center's parameter") {
    Target t = target(4, 1);
    PrDrawList* list = prDrawListCreate();
    PrDrawColorStop stops[] = {{.offset = 0, .color = kBlack}, {.offset = 1, .color = kWhite}};
    PrDrawBrush brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{4, 0}, stops, 2);
    prDrawListRect(list, PrRect{0, 0, 4, 1}, {.brush = &brush});
    render(t, list);
    CHECK(pixel(t, 0, 0) == "32 32 32 255");
    CHECK(pixel(t, 3, 0) == "223 223 223 255");
    prDrawListRelease(list);
}

TEST_CASE("an image maps its texels onto the destination") {
    Target t = target(4, 2);
    const uint8_t texels[8] = {255, 0, 0, 255, 0, 0, 255, 255};
    const PrTextureSource* image =
        prTextureSourceCreateCopy(PrPixelView{texels, 8, {2, 1}}, PrPixelFormat_Rgba8, PrTextureAlpha_Straight);
    PrDrawList* list = prDrawListCreate();
    PrDrawSource source = harnessMemoryImage(image, PrRect{0, 0, 2, 1});
    drawImageRect(list, source, PrRect{0, 0, 4, 2}, PrDrawSampling_Nearest);
    // The list's texture keeps the image's realization in the cache after the test lets go of the image.
    prTextureSourceRelease(image);
    render(t, list);
    CHECK(pixel(t, 1, 1) == "255 0 0 255");
    CHECK(pixel(t, 2, 0) == "0 0 255 255");
    prDrawListRelease(list);
}

TEST_CASE("copies filtered on their own read their own edge texels, and paint nothing between them") {
    // Red and blue texels, magnified so that the filter at each copy's edge reaches past it.
    const uint8_t texels[8] = {255, 0, 0, 255, 0, 0, 255, 255};
    const PrTextureSource* image =
        prTextureSourceCreateCopy(PrPixelView{texels, 8, {2, 1}}, PrPixelFormat_Rgba8, PrTextureAlpha_Premultiplied);
    auto draw = [&](PrDrawTileFlags flags, float spacing) {
        Target t = target(12, 1);
        PrDrawList* list = prDrawListCreate();
        PrDrawBrush brush = prDrawBrushImage(harnessMemoryImage(image, PrRect{0, 0, 2, 1}), PrRect{0, 0, 4, 1},
            PrDrawSampling_Linear);
        brush.image.tiles.x = PrDrawExtend_Repeat;
        brush.image.tiles.spacing = PrVec2{spacing, 0};
        brush.image.tiles.flags = flags;
        prDrawListRect(list, PrRect{0, 0, 12, 1}, {.brush = &brush});
        render(t, list);
        prDrawListRelease(list);
        return t;
    };
    // The last pixel of the first copy and the first of the next are each copy's own edge texel.
    Target clamped = draw(PrDrawTileFlag_Clamped, 0);
    CHECK(pixel(clamped, 3, 0) == "0 0 255 255");
    CHECK(pixel(clamped, 4, 0) == "255 0 0 255");
    // As one periodic image, the filter reads across the copies' edge.
    Target periodic = draw(0, 0);
    CHECK(pixel(periodic, 3, 0) != "0 0 255 255");
    // Spaced copies keep their edges, and the gap between them is empty.
    Target spaced = draw(PrDrawTileFlag_Clamped, 2);
    CHECK(pixel(spaced, 3, 0) == "0 0 255 255");
    CHECK(pixel(spaced, 4, 0) == "0 0 0 0");
    CHECK(pixel(spaced, 6, 0) == "255 0 0 255");
    prTextureSourceRelease(image);
}

TEST_CASE("an embedded list plays as if its commands were recorded in its place, moved by its offset") {
    Target direct = target(6, 3);
    Target played = target(6, 3);
    PrDrawList* list = prDrawListCreate();
    prDrawListEllipse(list, PrVec2{2, 1.5f}, PrVec2{1.7f, 1.2f}, 0, {.color = kBlack});
    prDrawListPushTransformAffine2(list, prAffine2Translate(PrVec2{3, 0}));
    prDrawListEllipse(list, PrVec2{2, 1.5f}, PrVec2{1.7f, 1.2f}, 0, {.color = kBlack});
    prDrawListPopTransform(list);
    render(direct, list);
    prDrawListClear(list);
    PrDrawList* inner = prDrawListCreate();
    prDrawListEllipse(inner, PrVec2{2, 1.5f}, PrVec2{1.7f, 1.2f}, 0, {.color = kBlack});
    prDrawListEmbed(list, inner, PrDVec2{0, 0});
    prDrawListPushTransformAffine2(list, prAffine2Translate(PrVec2{3, 0}));
    prDrawListEmbed(list, inner, PrDVec2{0, 0});
    prDrawListPopTransform(list);
    render(played, list);
    CHECK(direct.bytes == played.bytes);
    Target moved = target(6, 3);
    prDrawListClear(list);
    prDrawListEmbed(list, inner, PrDVec2{0, 0});
    prDrawListEmbed(list, inner, PrDVec2{3, 0});
    prDrawListRelease(inner);
    render(moved, list);
    CHECK(direct.bytes == moved.bytes);
    prDrawListRelease(list);
}

TEST_CASE("a group's opacity applies to its result, not to each of its children") {
    Target t = target(3, 1);
    PrDrawList* list = prDrawListCreate();
    PrDrawGroup group = prDrawGroupDefault();
    group.opacity = 0.5f;
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, PrRect{0, 0, 2, 1}, {.color = kBlack});
    prDrawListRect(list, PrRect{1, 0, 3, 1}, {.color = kBlack});
    prDrawListPopGroup(list);
    render(t, list);
    CHECK(alphaRow(t, 0) == "128 128 128");
    prDrawListRelease(list);
}

TEST_CASE("a group in sRGB-linear composites onto what lies beneath in linear light") {
    Target t = target(3, 1);
    PrDrawList* list = prDrawListCreate();
    prDrawListRect(list, PrRect{0, 0, 3, 1}, {.color = kBlack});
    PrDrawGroup group = prDrawGroupDefault();
    group.space = PrColorSpace_SrgbLinear;
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.color = PrColor{1, 1, 1, 0.5f}});
    prDrawListPopGroup(list);
    // With opacity, the group's result is halved before it composites.
    group.opacity = 0.5f;
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, PrRect{1, 0, 2, 1}, {.color = kWhite});
    prDrawListPopGroup(list);
    REQUIRE(prDrawListDepth(list) == 0);
    render(t, list);
    // Half of white over black is 0.5 in linear light, which is 188 in sRGB.
    CHECK(pixel(t, 0, 0) == "188 188 188 255");
    CHECK(pixel(t, 1, 0) == "188 188 188 255");
    // What lies beneath and outside the group's contents is unchanged.
    CHECK(pixel(t, 2, 0) == "0 0 0 255");
    prDrawListRelease(list);
}

TEST_CASE("knockout lets each child replace those before it") {
    Target t = target(3, 1);
    PrDrawList* list = prDrawListCreate();
    PrDrawGroup group = prDrawGroupDefault();
    group.knockout = true;
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, PrRect{0, 0, 2, 1}, {.color = PrColor{1, 0, 0, 1}});
    prDrawListRect(list, PrRect{1, 0, 3, 1}, {.color = PrColor{0, 0, 1, 0.5f}});
    prDrawListPopGroup(list);
    render(t, list);
    CHECK(pixel(t, 0, 0) == "255 0 0 255");
    CHECK(pixel(t, 1, 0) == "0 0 128 128");
    prDrawListRelease(list);
}

TEST_CASE("a mask multiplies the group's result by its value") {
    Target t = target(2, 1);
    PrDrawList* list = prDrawListCreate();
    PrDrawColorStop stops[] = {
        {.offset = 0, .color = kWhite},
        {.offset = 0.5f, .color = kWhite},
        {.offset = 0.5f, .color = PrColor{1, 1, 1, 0}},
        {.offset = 1, .color = PrColor{1, 1, 1, 0}},
    };
    PrDrawBrush brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{2, 0}, stops, 4);
    PrDrawMask mask = prDrawMaskDefault(&brush);
    PrDrawGroup group = prDrawGroupDefault();
    group.mask = &mask;
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, PrRect{0, 0, 2, 1}, {.color = kBlack});
    prDrawListPopGroup(list);
    render(t, list);
    CHECK(alphaRow(t, 0) == "255 0");
    prDrawListRelease(list);
}

TEST_CASE("a mask over a huge area renders as the same mask cut to what its group shows") {
    PrDrawList* shape = prDrawListCreate();
    prDrawListEllipse(shape, PrVec2{16, 16}, PrVec2{12, 10}, 0, {.color = kWhite});
    prDrawListFreeze(shape);
    // The group at (10, 12), 32 pixels on a side, under a clip that cuts it, masked over `area`.
    auto render = [&](PrRect area) {
        PrDrawMask mask = prDrawMaskFromList(shape, area, PrDrawMaskMode_Alpha, PrColorSpace_Srgb);
        PrDrawGroup group = prDrawGroupDefault();
        group.mask = &mask;
        group.bounds = PrRect{0, 0, 32, 32};
        PrDrawList* list = prDrawListCreate();
        prDrawListPushClipRect(list, PrRect{0, 0, 30, 64}, PrDrawEdges_Antialiased);
        prDrawListPushTransformAffine2(list, prAffine2Translate(PrVec2{10, 12}));
        prDrawListPushGroup(list, &group);
        prDrawListRect(list, PrRect{0, 0, 32, 32}, {.color = kBlack});
        prDrawListPopGroup(list);
        prDrawListPopTransform(list);
        prDrawListPopClip(list);
        Target t = target(64, 64);
        CHECK(::render(t, list) == PrStatus_Ok);
        prDrawListRelease(list);
        return t.bytes;
    };
    // An area 100000 pixels on a side, which the renderer reads only where the group shows.
    CHECK(render(PrRect{-50000, -50000, 50000, 50000}) == render(PrRect{0, 0, 32, 32}));
    prDrawListRelease(shape);
}

TEST_CASE("a pattern of a huge tile renders as the same pattern cut to what its shape shows") {
    PrDrawList* shape = prDrawListCreate();
    prDrawListEllipse(shape, PrVec2{16, 16}, PrVec2{12, 10}, 0, {.color = kBlack});
    prDrawListFreeze(shape);
    // A rectangle at (10, 12), 32 pixels on a side, under a clip that cuts it, filled with a tile of `period` pixels on
    // a side that shows the shape in its corner, extended by `extend`.
    auto render = [&](float period, PrDrawExtend extend) {
        PrRect tile{0, 0, period, period};
        PrDrawBrush brush = prDrawBrushImage(prDrawSourceList(shape, tile), tile, PrDrawSampling_Linear);
        brush.image.tiles.x = extend;
        brush.image.tiles.y = extend;
        PrDrawList* list = prDrawListCreate();
        prDrawListPushClipRect(list, PrRect{0, 0, 30, 64}, PrDrawEdges_Antialiased);
        prDrawListPushTransformAffine2(list, prAffine2Translate(PrVec2{10, 12}));
        prDrawListRect(list, PrRect{0, 0, 32, 32}, {.brush = &brush});
        prDrawListPopTransform(list);
        prDrawListPopClip(list);
        Target t = target(64, 64);
        CHECK(::render(t, list) == PrStatus_Ok);
        prDrawListRelease(list);
        return t.bytes;
    };
    // Tiles 100000 pixels on a side that repeat, which the renderer reads only where the rectangle shows, as it reads
    // the shape's own tile.
    CHECK(render(100000, PrDrawExtend_Repeat) == render(32, PrDrawExtend_None));
    prDrawListRelease(shape);
}

TEST_CASE("clips of shaped corners and device rects") {
    Target t = target(10, 10);
    PrDrawList* list = prDrawListCreate();
    prDrawListPushClipCornerRect(list, prCornerRectRound(PrRect{0, 0, 10, 10}, 5), PrDrawEdges_Antialiased);
    prDrawListPushTransformAffine2(list, prAffine2Scale(PrVec2{3, 3}));
    prDrawListPushClipTargetRect(list, PrRect{0, 0, 10, 5}, PrDrawEdges_Antialiased);
    prDrawListRect(list, PrRect{0, 0, 10, 10}, {.color = kBlack});
    prDrawListPopClip(list);
    prDrawListPopTransform(list);
    prDrawListPopClip(list);
    render(t, list);
    CHECK(pixel(t, 0, 0) == "0 0 0 0");
    CHECK(pixel(t, 5, 2) == "0 0 0 255");
    CHECK(pixel(t, 5, 6) == "0 0 0 0");
    prDrawListRelease(list);
}

TEST_CASE("a stroke aligned inside covers only the shape's interior") {
    Target t = target(10, 1);
    PrDrawList* list = prDrawListCreate();
    PrDrawStroke inside = stroke(2);
    inside.align = PrDrawStrokeAlign_Inside;
    prDrawListRect(list, PrRect{2, -5, 8, 6}, {.color = kBlack, .stroke = &inside});
    render(t, list);
    CHECK(alphaRow(t, 0) == "0 0 255 255 0 0 255 255 0 0");
    prDrawListRelease(list);
}

TEST_CASE("a side as wide as its box antialiases both of its edges") {
    Target t = target(8, 2);
    PrDrawList* list = prDrawListCreate();
    PrDrawBorder border{.shape = {.rect = PrRect{3.75f, -1, 4.75f, 3}}};
    border.sides[PrRectSide_Right] = PrDrawBorderSide{.width = 1, .style = PrDrawBorderStyle_Solid, .color = kBlack};
    prDrawListBorder(list, &border, {.color = kWhite});
    render(t, list);
    CHECK(alphaRow(t, 0) == "0 0 0 64 191 0 0 0");
    prDrawListRelease(list);
}

TEST_CASE("a border of sides that differ covers its ring alone, where its contours share an edge between pixels") {
    // A bottom side under a box whose left and right edges lie between pixels, where the side's outer and inner
    // contours run together.
    Target t = target(10, 3);
    PrDrawList* list = prDrawListCreate();
    PrDrawBorder border{.shape = {.rect = PrRect{1.5f, -2, 8.25f, 3}}};
    border.sides[PrRectSide_Bottom] = PrDrawBorderSide{.width = 1, .style = PrDrawBorderStyle_Solid, .color = kBlack};
    prDrawListBorder(list, &border, {.color = kWhite});
    render(t, list);
    CHECK(alphaRow(t, 1) == "0 0 0 0 0 0 0 0 0 0");
    CHECK(alphaRow(t, 2) == "0 128 255 255 255 255 255 255 64 0");
    prDrawListRelease(list);
}

TEST_CASE("a drop shadow falls outside its caster only") {
    Target t = target(30, 10);
    PrDrawList* list = prDrawListCreate();
    PrDrawShadow shadow{};
    shadow.shape.rect = PrRect{5, 0, 10, 10};
    shadow.offset = PrVec2{4, 0};
    shadow.sigma = 0;
    prDrawListDropShadow(list, &shadow, {.color = kBlack});
    render(t, list);
    CHECK(alphaRow(t, 5) == "0 0 0 0 0 0 0 0 0 0 255 255 255 255 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0");
    prDrawListRelease(list);
}

TEST_CASE("a group with the bounds that its list gives it renders as one bounded to the target") {
    auto node = [](PrDrawFilterKind kind) {
        PrDrawFilterNode n{};
        n.kind = kind;
        n.inputs[0] = PrDrawFilterInput_Source;
        n.inputs[1] = PrDrawFilterInput_Source;
        return n;
    };
    PrDrawFilterNode shadow = node(PrDrawFilterKind_DropShadow);
    shadow.shadow = PrDrawFilterShadow{.offset = {9, 12}, .sigma = {3, 3}, .color = PR_COLOR16(0, 0, 0, 0.7f)};
    PrDrawFilterNode blur = node(PrDrawFilterKind_Blur);
    blur.blur.sigma = PrVec2{4, 2};
    PrDrawFilterNode dilate = node(PrDrawFilterKind_Morphology);
    dilate.morphology = PrDrawFilterMorphology{.radius = {3, 2}, .op = PrDrawMorphologyOp_Dilate};
    PrDrawFilterNode flood = node(PrDrawFilterKind_Flood);
    flood.flood = PR_COLOR16(0.1f, 0.5f, 0.9f, 1);
    PrDrawFilterNode in = node(PrDrawFilterKind_Composite);
    in.inputs[0] = 0;
    in.composite = PrDrawComposite_SourceIn;
    const PrDrawFilterNode tinted[] = {flood, in};
    const PrDrawFilter* filters[4] = {
        graphOf(Span<const PrDrawFilterNode>(&shadow, 1), PrRect{}),
        graphOf(Span<const PrDrawFilterNode>(&blur, 1), PrRect{}),
        graphOf(Span<const PrDrawFilterNode>(&dilate, 1), PrRect{}),
        graphOf(tinted, PrRect{}),
    };
    // Each filter over shapes in a cell, under a transform that scales, and a translucent group of overlapping shapes
    // around a filtered one, recorded without bounds and with the target's.
    const PrRect whole{0, 0, 256, 220};
    auto record = [&](bool bounded) {
        PrDrawList* list = prDrawListCreate();
        PrAffine2 scaled{1.5f, 0, 0, 1.25f, 3.5f, 2.25f};
        prDrawListPushTransformAffine2(list, scaled);
        PrAffine2 back{};
        REQUIRE(prAffine2Invert(scaled, &back));
        for (uint32_t i = 0; i < 4; ++i) {
            float x = float(i % 3) * 52 + 6;
            float y = float(i / 3) * 60 + 6;
            PrDrawGroup g = prDrawGroupDefault();
            g.filter = filters[i];
            if (bounded)
                g.bounds = prAffine2MapRect(back, whole);
            prDrawListPushGroup(list, &g);
            prDrawListRect(list, PrRect{x + 4, y + 4, x + 24, y + 30}, {.color = PrColor{0.9f, 0.2f, 0.1f, 1}});
            prDrawListEllipse(list, PrVec2{x + 26, y + 26}, PrVec2{10, 8}, 0, {.color = PrColor{0.1f, 0.7f, 0.3f, 0.6f}});
            prDrawListPopGroup(list);
        }
        prDrawListPopTransform(list);
        PrDrawGroup faded = prDrawGroupDefault();
        faded.opacity = 0.6f;
        if (bounded)
            faded.bounds = whole;
        prDrawListPushGroup(list, &faded);
        prDrawListRect(list, PrRect{180, 150, 230, 190}, {.color = PrColor{0.2f, 0.3f, 0.9f, 1}});
        PrDrawGroup inner = prDrawGroupDefault();
        inner.filter = filters[0];
        if (bounded)
            inner.bounds = whole;
        prDrawListPushGroup(list, &inner);
        prDrawListEllipse(list, PrVec2{220, 180}, PrVec2{16, 12}, 0, {.color = PrColor{0.9f, 0.8f, 0.1f, 1}});
        prDrawListPopGroup(list);
        prDrawListPopGroup(list);
        return list;
    };
    PrDrawList* derived = record(false);
    PrDrawList* bounded = record(true);
    Target tight = target(256, 220);
    Target wide = target(256, 220);
    REQUIRE(render(tight, derived) == PrStatus_Ok);
    REQUIRE(render(wide, bounded) == PrStatus_Ok);
    uint32_t differing = 0;
    uint32_t inked = 0;
    for (uint32_t i = 0; i < tight.bytes.count(); ++i) {
        differing += tight.bytes[i] != wide.bytes[i];
        inked += (i % 4 == 3) && tight.bytes[i] != 0;
    }
    CHECK(differing == 0);
    CHECK(inked > 5000);
    prDrawListRelease(derived);
    prDrawListRelease(bounded);
    for (const PrDrawFilter* filter : filters)
        prDrawFilterRelease(filter);
}

TEST_CASE("a filter moves a group's contents") {
    Target t = target(6, 1);
    PrDrawList* list = prDrawListCreate();
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode offset{};
    offset.kind = PrDrawFilterKind_Offset;
    offset.inputs[0] = PrDrawFilterInput_Source;
    offset.offset = PrVec2{3, 0};
    prDrawFilterBuilderAdd(builder, &offset);
    const PrDrawFilter* filter = nullptr;
    filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    PrDrawGroup group = prDrawGroupDefault();
    group.filter = filter;
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, PrRect{0, 0, 2, 1}, {.color = kBlack});
    prDrawListPopGroup(list);
    prDrawFilterRelease(filter);
    render(t, list);
    CHECK(alphaRow(t, 0) == "0 0 0 255 255 0");
    prDrawListRelease(list);
}

TEST_CASE("written pixels ignore transforms, clips and compositing") {
    Target t = target(3, 1);
    const uint8_t texels[4] = {10, 20, 30, 40};
    const PrTextureSource* image =
        prTextureSourceCreateCopy(PrPixelView{texels, 4, {1, 1}}, PrPixelFormat_Rgba8, PrTextureAlpha_Premultiplied);
    PrDrawList* list = prDrawListCreate();
    prDrawListClearRect(list, PrRect{0, 0, 64, 64}, kWhite);
    prDrawListPushTransformAffine2(list, prAffine2Scale(PrVec2{5, 5}));
    prDrawListPushClipRect(list, PrRect{0, 0, 0.1f, 0.1f}, PrDrawEdges_Antialiased);
    prDrawListWritePixels(list, harnessMemoryImage(image, PrRect{0, 0, 1, 1}), PrIVec2{1, 0});
    prDrawListPopClip(list);
    prDrawListPopTransform(list);
    prTextureSourceRelease(image);
    render(t, list);
    CHECK(pixel(t, 1, 0) == "10 20 30 40");
    CHECK(pixel(t, 2, 0) == "255 255 255 255");
    prDrawListRelease(list);
}

TEST_CASE("a write of pixels takes only the whole texels of its rect that lie inside the texture") {
    const uint8_t texels[8] = {10, 20, 30, 40, 50, 60, 70, 80};
    PrGpuTexture texture = memoryTexture(PrPixelView{texels, 8, {2, 1}});
    PrTexture* drawn = harnessTexture(harnessMemoryDevice(), texture, PrTextureAlpha_Premultiplied);
    auto write = [&](PrRect rect) {
        Target t = target(4, 1);
        PrDrawList* list = prDrawListCreate();
        prDrawListClearRect(list, PrRect{0, 0, 4, 1}, kWhite);
        prDrawListWritePixels(list, prDrawSourceTexture(drawn, rect, 0), PrIVec2{0, 0});
        render(t, list);
        prDrawListRelease(list);
        return t;
    };
    // A rect that starts one texel before the texture and ends one texel past it writes the two texels between.
    Target past = write(PrRect{-1, 0, 3, 1});
    CHECK(pixel(past, 0, 0) == "255 255 255 255");
    CHECK(pixel(past, 1, 0) == "10 20 30 40");
    CHECK(pixel(past, 2, 0) == "50 60 70 80");
    CHECK(pixel(past, 3, 0) == "255 255 255 255");
    // A rect that starts between texels starts at the texel that holds its top left, here the one before the texture.
    Target between = write(PrRect{-0.5f, 0, 1.5f, 1});
    CHECK(pixel(between, 0, 0) == "255 255 255 255");
    CHECK(pixel(between, 1, 0) == "10 20 30 40");
    CHECK(pixel(between, 2, 0) == "255 255 255 255");
    // A rect that misses the texture writes nothing.
    Target missed = write(PrRect{2, 0, 4, 1});
    CHECK(pixel(missed, 0, 0) == "255 255 255 255");
    prTextureRelease(drawn);
    prGpuTextureRelease(harnessMemoryDevice(), texture);
}

TEST_CASE("a texture without alpha draws opaque, whatever its alpha channel stores") {
    // Red with a stored alpha of zero, and blue with a stored alpha of a half.
    const uint8_t texels[8] = {255, 0, 0, 0, 0, 0, 255, 128};
    PrGpuTexture texture = memoryTexture(PrPixelView{texels, 8, {2, 1}});
    PrTexture* drawn = harnessTexture(harnessMemoryDevice(), texture, PrTextureAlpha_None);
    PrDrawSource source = prDrawSourceTexture(drawn, PrRect{0, 0, 2, 1}, 0);
    Target t = target(4, 2);
    PrDrawList* list = prDrawListCreate();
    drawImageRect(list, source, PrRect{0, 0, 4, 1}, PrDrawSampling_Nearest);
    prDrawListWritePixels(list, source, PrIVec2{0, 1});
    render(t, list);
    CHECK(pixel(t, 0, 0) == "255 0 0 255");
    CHECK(pixel(t, 3, 0) == "0 0 255 255");
    CHECK(pixel(t, 0, 1) == "255 0 0 255");
    CHECK(pixel(t, 1, 1) == "0 0 255 255");
    prDrawListRelease(list);
    prTextureRelease(drawn);
    prGpuTextureRelease(harnessMemoryDevice(), texture);
}

TEST_CASE("nothing draws under a transform that collapses as it composes, until its pop") {
    Target t = target(4, 1);
    PrDrawList* list = prDrawListCreate();
    prDrawListPushTransformAffine2(list, prAffine2Scale(PrVec2{1e-30f, 1e-30f}));
    prDrawListPushTransformAffine2(list, prAffine2Scale(PrVec2{1e-30f, 1e-30f}));
    prDrawListClearRect(list, PrRect{0, 0, 64, 64}, kBlack);
    PrDrawGroup group = prDrawGroupDefault();
    group.opacity = 0.5f;
    prDrawListPushGroup(list, &group);
    prDrawListPushClipRect(list, PrRect{0, 0, 1, 1}, PrDrawEdges_Antialiased);
    prDrawListRect(list, PrRect{0, 0, 1e30f, 1e30f}, {.color = kBlack});
    prDrawListPopClip(list);
    prDrawListPopGroup(list);
    prDrawListPopTransform(list);
    prDrawListPopTransform(list);
    prDrawListRect(list, PrRect{3, 0, 4, 1}, {.color = kBlack});
    CHECK(render(t, list) == PrStatus_Ok);
    CHECK(alphaRow(t, 0) == "0 0 0 255");
    prDrawListRelease(list);
}

TEST_CASE("a list brush mapped along a stroke renders at the stroke's size") {
    // A list of a red square beside a blue square, spanning the stroke's unit square. The left half of the stroke's
    // length is red, and the right half is blue.
    PrDrawList* drawn = prDrawListCreate();
    prDrawListRect(drawn, PrRect{0, 0, 1, 1}, {.color = PrColor{1, 0, 0, 1}});
    prDrawListRect(drawn, PrRect{1, 0, 2, 1}, {.color = PrColor{0, 0, 1, 1}});
    PrDrawList* list = prDrawListCreate();
    PrDrawBrush brush = prDrawBrushDefault(PrDrawBrushKind_Image);
    brush.image.source = prDrawSourceList(drawn, PrRect{0, 0, 2, 1});
    brush.image.tiles.tile = PrRect{0, 0, 1, 1};
    brush.image.sampling = PrDrawSampling_Linear;
    PrDrawStroke s = stroke(10);
    s.mapping = PrDrawStrokeMapping_Along;
    prDrawListLine(list, PrVec2{0, 10}, PrVec2{100, 10}, {.brush = &brush, .stroke = &s});
    Target t = target(100, 20);
    CHECK(render(t, list) == PrStatus_Ok);
    CHECK(pixel(t, 20, 10) == "255 0 0 255");
    CHECK(pixel(t, 80, 10) == "0 0 255 255");
    prDrawListRelease(drawn);
    prDrawListRelease(list);
}

TEST_CASE("a backdrop filter under a rotation computes in the group's space") {
    // A band across the top, beneath a group rotated a quarter turn. The offset of the group's backdrop filter along
    // the group's x axis moves the band down on the device.
    Target t = target(20, 20);
    PrDrawList* list = prDrawListCreate();
    prDrawListRect(list, PrRect{0, 0, 20, 4}, {.color = kBlack});
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode offset{};
    offset.kind = PrDrawFilterKind_Offset;
    offset.inputs[0] = PrDrawFilterInput_Backdrop;
    offset.offset = PrVec2{6, 0};
    prDrawFilterBuilderAdd(builder, &offset);
    const PrDrawFilter* filter = nullptr;
    filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    PrAffine2 turn = prAffine2Concat(prAffine2Concat(prAffine2Translate(PrVec2{-10, -10}), prAffine2Rotate(3.14159265f / 2)),
        prAffine2Translate(PrVec2{10, 10}));
    prDrawListPushTransformAffine2(list, turn);
    PrDrawGroup group = prDrawGroupDefault();
    group.bounds = PrRect{0, 0, 20, 20};
    group.backdrop = filter;
    prDrawListPushGroup(list, &group);
    prDrawListPopGroup(list);
    prDrawListPopTransform(list);
    prDrawFilterRelease(filter);
    CHECK(render(t, list) == PrStatus_Ok);
    CHECK(t.bytes[(8 * 20 + 10) * 4 + 3] == 255);
    CHECK(t.bytes[(5 * 20 + 10) * 4 + 3] == 0);
    CHECK(t.bytes[(2 * 20 + 10) * 4 + 3] == 255);
    prDrawListRelease(list);
}

TEST_CASE("hard mix sets each channel whole where the two sum to one or more") {
    Target t = target(2, 1);
    PrDrawList* list = prDrawListCreate();
    prDrawListRect(list, PrRect{0, 0, 2, 1}, {.color = PrColor{0.6f, 0.6f, 0.2f, 1}});
    prDrawListRect(list, PrRect{0, 0, 1, 1},
        {.color = PrColor{0.5f, 0.3f, 0.9f, 1}, .blendMode = PrDrawBlendMode_HardMix});
    prDrawListRect(list, PrRect{1, 0, 2, 1},
        {.color = PrColor{0.39f, 0.41f, 0.7f, 1}, .blendMode = PrDrawBlendMode_HardMix});
    CHECK(render(t, list) == PrStatus_Ok);
    CHECK(pixel(t, 0, 0) == "255 0 255 255");
    CHECK(pixel(t, 1, 0) == "0 255 0 255");
    prDrawListRelease(list);
}

TEST_CASE("an image brush and a nine-slice draw an area of a list as they draw an image") {
    PrDrawList* drawn = halves();
    Target t = target(100, 40);
    PrDrawList* list = prDrawListCreate();
    PrDrawSource source = prDrawSourceList(drawn, PrRect{0, 0, 2, 1});
    drawImageRect(list, source, PrRect{0, 0, 100, 20}, PrDrawSampling_Linear);
    // A frame: the left slice is red, the right slice is blue, and the middle is stretched between them.
    PrDrawNineSlice slices{};
    for (uint32_t i = 0; i < 4; ++i)
        slices.slices[i] = slices.widths[i] = 0;
    slices.slices[1] = slices.slices[3] = 0.5f;
    slices.widths[1] = slices.widths[3] = 10;
    slices.center = true;
    prDrawListNineSlice(list, source, &slices, PrRect{0, 20, 100, 40}, PrDrawSampling_Linear, {.color = kWhite});
    CHECK(render(t, list) == PrStatus_Ok);
    CHECK(pixel(t, 25, 10) == "255 0 0 255");
    CHECK(pixel(t, 75, 10) == "0 0 255 255");
    CHECK(pixel(t, 3, 30) == "255 0 0 255");
    CHECK(pixel(t, 97, 30) == "0 0 255 255");
    prDrawListRelease(list);
    prDrawListRelease(drawn);
}

TEST_CASE("a tile filter repeats a part of its input across its region") {
    Target t = target(60, 20);
    PrDrawList* list = prDrawListCreate();
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode tile{};
    tile.kind = PrDrawFilterKind_Tile;
    tile.inputs[0] = PrDrawFilterInput_Source;
    tile.tile = PrRect{0, 0, 20, 20};
    prDrawFilterBuilderAdd(builder, &tile);
    const PrDrawFilter* filter = nullptr;
    filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    PrDrawGroup group = prDrawGroupDefault();
    group.bounds = PrRect{0, 0, 60, 20};
    group.filter = filter;
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, PrRect{0, 0, 10, 10}, {.color = kBlack});
    prDrawListPopGroup(list);
    prDrawFilterRelease(filter);
    CHECK(render(t, list) == PrStatus_Ok);
    CHECK(t.bytes[(5 * 60 + 45) * 4 + 3] == 255);
    CHECK(t.bytes[(5 * 60 + 55) * 4 + 3] == 0);
    CHECK(t.bytes[(15 * 60 + 45) * 4 + 3] == 0);
    prDrawListRelease(list);
}

TEST_CASE("a blur reads past the region of its input by its edge mode") {
    // The left half of the row, copied by a node whose region is that half, then blurred across the whole row.
    PrDrawFilterNode half{};
    half.kind = PrDrawFilterKind_Offset;
    half.inputs[0] = PrDrawFilterInput_Source;
    half.region = PrRect{0, 0, 8, 1};
    PrDrawFilterNode blur{};
    blur.kind = PrDrawFilterKind_Blur;
    blur.inputs[0] = 0;
    blur.blur.sigma = PrVec2{1, 0};
    auto alphaAt = [&](PrImageEdgeMode edge, uint32_t x) {
        blur.blur.edge = edge;
        Target t = target(16, 1);
        PrDrawList* list = prDrawListCreate();
        const PrDrawFilterNode nodes[] = {half, blur};
        drawFiltered(list, graphOf(nodes, PrRect{0, 0, 16, 1}), PrRect{0, 0, 16, 1}, kBlack);
        render(t, list);
        prDrawListRelease(list);
        return int(t.bytes[x * 4 + 3]);
    };
    // Without an edge mode, the half's edge fades, and nothing reaches past it from the source beyond.
    CHECK(alphaAt(PrImageEdgeMode_None, 7) < 255);
    CHECK(alphaAt(PrImageEdgeMode_None, 12) == 0);
    // Duplicate, wrap and mirror read the half's opaque pixels past its edge, across the whole row.
    const PrImageEdgeMode edges[] = {PrImageEdgeMode_Duplicate, PrImageEdgeMode_Wrap, PrImageEdgeMode_Mirror};
    for (PrImageEdgeMode edge : edges) {
        CHECK(alphaAt(edge, 7) == 255);
        CHECK(alphaAt(edge, 12) == 255);
    }
}

TEST_CASE("lighting takes the surface's slope per unit of the group's space, so it falls the same at any scale") {
    // A square blurred into a smooth hill, lit from the left. The hill's slope is the same in the group's space at any
    // scale, and so is the light on it.
    PrDrawFilterNode blur{};
    blur.kind = PrDrawFilterKind_Blur;
    blur.inputs[0] = PrDrawFilterInput_Source;
    blur.blur.sigma = PrVec2{3, 3};
    PrDrawFilterNode light{};
    light.kind = PrDrawFilterKind_Lighting;
    light.inputs[0] = 0;
    light.lighting = PrDrawFilterLighting{
        .kind = PrDrawLightingKind_Diffuse,
        .surfaceScale = 3,
        .constant = 1,
        .color = prColor16FromColor(PrColor{1, 1, 1, 1}),
        .light = PrDrawLight{.kind = PrDrawLightKind_Distant, .azimuth = kPrF32Pi, .elevation = kPrF32Pi / 4},
    };
    auto redAt = [&](float scale, float x, float y) {
        uint32_t size = uint32_t(32 * scale);
        Target t = target(size, size);
        PrDrawList* list = prDrawListCreate();
        prDrawListPushTransformAffine2(list, prAffine2Scale(PrVec2{scale, scale}));
        const PrDrawFilterNode nodes[] = {blur, light};
        drawFiltered(list, graphOf(nodes, PrRect{0, 0, 32, 32}), PrRect{8, 8, 24, 24}, kBlack);
        prDrawListPopTransform(list);
        render(t, list);
        prDrawListRelease(list);
        return int(t.bytes[uint32_t((size_t(y * scale) * size + size_t(x * scale)) * 4)]);
    };
    // The hill's left side faces the light, gently enough that a steeper slope would be brighter, and it is lit alike
    // at both scales, brighter than the flat top. A slope per pixel would be a quarter as steep at four times the
    // scale.
    int once = redAt(1, 7.5f, 16.5f);
    int fourTimes = redAt(4, 7.5f, 16.5f);
    CHECK(once > redAt(1, 16.5f, 16.5f) + 30);
    CHECK(fourTimes >= once - 8);
    CHECK(fourTimes <= once + 8);
}

TEST_CASE("a displacement map reads its map in the node's space and moves its input unconverted") {
    // A map of half gray at half opacity displaces nothing in sRGB. In linear light its red is about 0.21, which moves
    // the input by 10 * (0.21 - 0.5), about 3 pixels to the right. Its alpha, which displaces nothing vertically, is
    // the same in both spaces.
    PrDrawFilterNode map{};
    map.kind = PrDrawFilterKind_Flood;
    map.flood = prColor16FromColor(PrColor{0.5f, 0.5f, 0.5f, 0.5f});
    PrDrawFilterNode displace{};
    displace.kind = PrDrawFilterKind_DisplacementMap;
    displace.inputs[0] = PrDrawFilterInput_Source;
    displace.inputs[1] = 0;
    displace.displacement = PrDrawFilterDisplacement{.scale = 10, .x = PrDrawChannel_R, .y = PrDrawChannel_A};
    const PrColorSpace spaces[] = {PrColorSpace_Srgb, PrColorSpace_SrgbLinear};
    for (PrColorSpace space : spaces) {
        displace.space = space;
        map.space = space;
        Target t = target(12, 1);
        PrDrawList* list = prDrawListCreate();
        const PrDrawFilterNode nodes[] = {map, displace};
        drawFiltered(list, graphOf(nodes, PrRect{0, 0, 12, 1}), PrRect{0, 0, 4, 1}, PrColor{0.5f, 0.5f, 0.5f, 1});
        render(t, list);
        prDrawListRelease(list);
        bool linear = space == PrColorSpace_SrgbLinear;
        CHECK(alphaRow(t, 0) == (linear ? "0 0 0 255 255 255 255 0 0 0 0 0" : "255 255 255 255 0 0 0 0 0 0 0 0"));
        CHECK(pixel(t, linear ? 4 : 1, 0) == "128 128 128 255");
    }
}

TEST_CASE("stitched turbulence tiles the node's region, whatever the graph's region") {
    PrDrawFilterNode noise{};
    noise.kind = PrDrawFilterKind_Turbulence;
    noise.region = PrRect{0, 0, 16, 16};
    noise.turbulence = PrDrawFilterTurbulence{
        .baseFrequency = PrVec2{0.1f, 0.1f},
        .octaves = 2,
        .seed = 3,
        .kind = PrDrawTurbulenceKind_FractalNoise,
        .stitch = true,
    };
    auto noiseIn = [&](PrRect graph) {
        Target t = target(16, 16);
        PrDrawList* list = prDrawListCreate();
        drawFiltered(list, graphOf(Span<const PrDrawFilterNode>(&noise, 1), graph), PrRect{0, 0, 1, 1}, kBlack);
        render(t, list);
        prDrawListRelease(list);
        return t;
    };
    Target whole = noiseIn(PrRect{0, 0, 16, 16});
    Target part = noiseIn(PrRect{0, 0, 8, 8});
    for (uint32_t y = 0; y < 8; ++y) {
        for (uint32_t x = 0; x < 8; ++x)
            CHECK(pixel(part, x, y) == pixel(whole, x, y));
    }
}

TEST_CASE("stitched turbulence joins its tile's last column to its first, and its last row to its first") {
    PrDrawFilterNode noise{};
    noise.kind = PrDrawFilterKind_Turbulence;
    noise.region = PrRect{0, 0, 32, 32};
    noise.turbulence = PrDrawFilterTurbulence{
        .baseFrequency = PrVec2{0.1f, 0.1f},
        .octaves = 2,
        .seed = 3,
        .kind = PrDrawTurbulenceKind_FractalNoise,
    };
    struct Steps {
        double seam;
        double within;
    };
    // Returns the mean difference in alpha across the seam where a copy of the tile would follow it, and the mean
    // difference between neighbors within the tile, along x.
    auto steps = [&](bool stitch, bool across) {
        noise.turbulence.stitch = stitch;
        Target t = target(32, 32);
        PrDrawList* list = prDrawListCreate();
        const PrDrawFilter* filter = graphOf(Span<const PrDrawFilterNode>(&noise, 1), PrRect{0, 0, 32, 32});
        drawFiltered(list, filter, PrRect{0, 0, 1, 1}, kBlack);
        render(t, list);
        prDrawListRelease(list);
        auto alpha = [&](uint32_t x, uint32_t y) {
            return int32_t(across ? t.bytes[(y * 32 + x) * 4 + 3] : t.bytes[(x * 32 + y) * 4 + 3]);
        };
        double seam = 0;
        double within = 0;
        for (uint32_t y = 0; y < 32; ++y) {
            int32_t jump = alpha(31, y) - alpha(0, y);
            seam += abs(jump);
            for (uint32_t x = 0; x + 1 < 32; ++x) {
                int32_t step = alpha(x + 1, y) - alpha(x, y);
                within += abs(step);
            }
        }
        return Steps{seam / 32, within / (32 * 31)};
    };
    const bool acrosses[] = {true, false};
    for (bool across : acrosses) {
        Steps stitched = steps(true, across);
        CHECK(stitched.seam <= 2 * stitched.within + 1);
        // Without stitching, the seam is a jump, which shows that the measure tells them apart.
        Steps unstitched = steps(false, across);
        CHECK(unstitched.seam > 2 * unstitched.within + 1);
    }
}

TEST_CASE("a drop shadow computed in linear light keeps its color") {
    PrDrawFilterNode shadow{};
    shadow.kind = PrDrawFilterKind_DropShadow;
    shadow.space = PrColorSpace_SrgbLinear;
    shadow.inputs[0] = PrDrawFilterInput_Source;
    shadow.shadow = PrDrawFilterShadow{.offset = PrVec2{3, 0}, .color = prColor16FromColor(PrColor{0.5f, 0, 1, 1})};
    Target t = target(8, 1);
    PrDrawList* list = prDrawListCreate();
    const PrDrawFilter* filter = graphOf(Span<const PrDrawFilterNode>(&shadow, 1), PrRect{0, 0, 8, 1});
    drawFiltered(list, filter, PrRect{0, 0, 2, 1}, kBlack);
    render(t, list);
    prDrawListRelease(list);
    CHECK(pixel(t, 4, 0) == "128 0 255 255");
}

TEST_CASE("a filter's image node draws an area of a list") {
    PrDrawList* drawn = halves();
    Target t = target(40, 20);
    PrDrawList* list = prDrawListCreate();
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode image{};
    image.kind = PrDrawFilterKind_Image;
    image.image.source = prDrawSourceList(drawn, PrRect{1, 0, 2, 1});
    image.image.rect = PrRect{10, 0, 30, 20};
    image.image.sampling = PrDrawSampling_Linear;
    prDrawFilterBuilderAdd(builder, &image);
    const PrDrawFilter* filter = nullptr;
    filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    prDrawListRelease(drawn);
    PrDrawGroup group = prDrawGroupDefault();
    group.bounds = PrRect{0, 0, 40, 20};
    group.filter = filter;
    prDrawListPushGroup(list, &group);
    prDrawListPopGroup(list);
    prDrawFilterRelease(filter);
    CHECK(render(t, list) == PrStatus_Ok);
    CHECK(pixel(t, 20, 10) == "0 0 255 255");
    CHECK(pixel(t, 5, 10) == "0 0 0 0");
    prDrawListRelease(list);
}

TEST_CASE("a backdrop reads what the pixels held beneath the list") {
    // The left half of the pixels is red before the render. A backdrop over the whole target that inverts what lies
    // beneath turns it cyan, and the transparent right half stays transparent.
    Target t = target(4, 1);
    for (uint32_t x = 0; x < 2; ++x) {
        t.bytes[x * 4] = 255;
        t.bytes[x * 4 + 3] = 255;
    }
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode invert{};
    invert.kind = PrDrawFilterKind_ColorMatrix;
    invert.inputs[0] = PrDrawFilterInput_Backdrop;
    const float matrix[20] = {-1, 0, 0, 0, 1, 0, -1, 0, 0, 1, 0, 0, -1, 0, 1, 0, 0, 0, 1, 0};
    for (uint32_t i = 0; i < 20; ++i)
        invert.matrix.m[i / 5][i % 5] = matrix[i];
    prDrawFilterBuilderAdd(builder, &invert);
    const PrDrawFilter* filter = nullptr;
    filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    PrDrawList* list = prDrawListCreate();
    PrDrawGroup group = prDrawGroupDefault();
    group.bounds = PrRect{0, 0, 4, 1};
    group.backdrop = filter;
    prDrawListPushGroup(list, &group);
    prDrawListPopGroup(list);
    prDrawFilterRelease(filter);
    CHECK(render(t, list) == PrStatus_Ok);
    CHECK(pixel(t, 0, 0) == "0 255 255 255");
    CHECK(pixel(t, 3, 0) == "0 0 0 0");
    prDrawListRelease(list);
}

TEST_CASE("transforms compose in doubles, so a shape far down and moved back keeps a quarter pixel") {
    PrDrawList* far = prDrawListCreate();
    prDrawListPushTransformDAffine2(far, prDAffine2Translate(0, 8000000.25));
    prDrawListPushTransformDAffine2(far, prDAffine2Translate(0, -8000000));
    prDrawListRect(far, PrRect{0, 0, 8, 4}, {.color = PrColor{0, 0, 0, 1}});
    prDrawListPopTransform(far);
    prDrawListPopTransform(far);
    PrDrawList* near = prDrawListCreate();
    prDrawListRect(near, PrRect{0, 0.25f, 8, 4.25f}, {.color = PrColor{0, 0, 0, 1}});
    Target a = target(8, 6);
    Target b = target(8, 6);
    REQUIRE(render(a, far) == PrStatus_Ok);
    REQUIRE(render(b, near) == PrStatus_Ok);
    CHECK(alphaRow(a, 0) == alphaRow(b, 0));
    CHECK(a.bytes == b.bytes);
    prDrawListRelease(far);
    prDrawListRelease(near);
}

TEST_CASE("a projected group whose matrix is affine draws as its contents under that transform") {
    PrAffine2 t = prAffine2Concat(prAffine2Rotate(0.3f), prAffine2Translate(PrVec2{16, 16}));
    Target flat = target(32, 32);
    PrDrawList* list = prDrawListCreate();
    prDrawListPushTransformAffine2(list, t);
    prDrawListEllipse(list, PrVec2{0, 0}, PrVec2{10, 6}, 0, {.color = kBlack});
    prDrawListPopTransform(list);
    render(flat, list);

    Target projected = target(32, 32);
    prDrawListClear(list);
    PrMatrix4 m = prMatrix4FromAffine2(t);
    pushProjected(list, &m, PrRect{-12, -12, 12, 12});
    prDrawListEllipse(list, PrVec2{0, 0}, PrVec2{10, 6}, 0, {.color = kBlack});
    prDrawListPopGroup(list);
    CHECK(render(projected, list) == PrStatus_Ok);
    // The content is resampled once, bilinearly, so it agrees within that resampling's error along its edge.
    CHECK(differences(flat, projected, 64) == 0);
    CHECK(alphaAt(projected, 16, 16) == 255);
    prDrawListRelease(list);
}

TEST_CASE("a projected group tilted back is narrower at its far edge") {
    Target t = target(40, 40);
    PrDrawList* list = prDrawListCreate();
    PrMatrix4 seen = tiltedPlane(0.8f, 60, PrVec2{20, 20});
    pushProjected(list, &seen, PrRect{-16, -16, 16, 16});
    prDrawListRect(list, PrRect{-16, -16, 16, 16}, {.color = kBlack});
    prDrawListPopGroup(list);
    CHECK(render(t, list) == PrStatus_Ok);
    auto widthOf = [&](uint32_t y) {
        uint32_t count = 0;
        for (uint32_t x = 0; x < 40; ++x)
            count += alphaAt(t, x, y) > 128;
        return count;
    };
    uint32_t top = 0;
    uint32_t bottom = 0;
    uint32_t rows = 0;
    for (uint32_t y = 0; y < 40; ++y) {
        if (widthOf(y) != 0) {
            if (top == 0)
                top = widthOf(y);
            bottom = widthOf(y);
            ++rows;
        }
    }
    CHECK(top + 4 < bottom);
    // The plane is foreshortened: it covers fewer rows than its height.
    CHECK(rows < 32);
    // Each covered pixel lands where the projection puts it.
    PrVec2 center{};
    REQUIRE(prMatrix4MapPoint(&seen, PrVec2{0, 0}, &center));
    CHECK(alphaAt(t, uint32_t(center.x), uint32_t(center.y)) == 255);
    prDrawListRelease(list);
}

TEST_CASE("a projected group is cut where its plane passes behind the eye") {
    // A plane tilted steeply under a near eye. Its red band lies behind the eye, and its green band in front.
    PrMatrix4 seen = tiltedPlane(1.0f, 20, PrVec2{16, 16});
    float behind = 50;
    PrVec2 unused{};
    if (prMatrix4MapPoint(&seen, PrVec2{0, behind}, &unused))
        behind = -behind;
    REQUIRE(!prMatrix4MapPoint(&seen, PrVec2{0, behind}, &unused));
    Target t = target(32, 32);
    PrDrawList* list = prDrawListCreate();
    pushProjected(list, &seen, PrRect{-10, -60, 10, 60});
    prDrawListRect(list, PrRect{-10, behind - 10, 10, behind + 10}, {.color = kRed});
    prDrawListRect(list, PrRect{-10, -10, 10, 10}, {.color = kGreen});
    prDrawListPopGroup(list);
    CHECK(render(t, list) == PrStatus_Ok);
    uint32_t red = 0;
    uint32_t green = 0;
    for (uint32_t y = 0; y < 32; ++y) {
        for (uint32_t x = 0; x < 32; ++x) {
            const uint8_t* p = t.bytes.data() + y * t.pixels.stride + x * 4;
            red += p[0] > 16;
            green += p[1] > 128;
        }
    }
    CHECK(red == 0);
    CHECK(green > 0);
    prDrawListRelease(list);
}

TEST_CASE("a projected group inside another draws through both projections, flattened into the outer plane") {
    PrMatrix4 outer = tiltedPlane(0.6f, 80, PrVec2{24, 24});
    PrMatrix4 inner = tiltedPlane(-0.4f, 120, PrVec2{2, -2});
    Target nested = target(48, 48);
    PrDrawList* list = prDrawListCreate();
    pushProjected(list, &outer, PrRect{-20, -20, 20, 20});
    pushProjected(list, &inner, PrRect{-12, -12, 12, 12});
    prDrawListRect(list, PrRect{-12, -12, 12, 12}, {.color = kBlack});
    prDrawListPopGroup(list);
    prDrawListPopGroup(list);
    CHECK(render(nested, list) == PrStatus_Ok);

    // The same plane through the composition of the two plane maps, resampled once.
    PrMatrix3 outerPlane = prMatrix3FromMatrix4(&outer);
    PrMatrix3 innerPlane = prMatrix3FromMatrix4(&inner);
    PrMatrix3 both = prMatrix3Concat(&innerPlane, &outerPlane);
    PrMatrix4 single = liftPlane(both);
    Target once = target(48, 48);
    prDrawListClear(list);
    pushProjected(list, &single, PrRect{-12, -12, 12, 12});
    prDrawListRect(list, PrRect{-12, -12, 12, 12}, {.color = kBlack});
    prDrawListPopGroup(list);
    CHECK(render(once, list) == PrStatus_Ok);
    CHECK(differences(nested, once, 64) <= 8);
    PrVec2 center{};
    REQUIRE(prMatrix3MapPoint(&both, PrVec2{0, 0}, &center));
    CHECK(alphaAt(nested, uint32_t(center.x), uint32_t(center.y)) == 255);
    prDrawListRelease(list);
}

TEST_CASE("a projected group's opacity, blend mode and enclosing clip apply where it lands") {
    PrMatrix4 seen = tiltedPlane(0.5f, 80, PrVec2{16, 16});
    Target faded = target(32, 32);
    PrDrawList* list = prDrawListCreate();
    PrDrawGroup group = prDrawGroupDefault();
    group.bounds = PrRect{-12, -12, 12, 12};
    group.projection = &seen;
    group.opacity = 0.5f;
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, PrRect{-12, -12, 12, 12}, {.color = kBlack});
    // Overlapping contents compose in the layer before the opacity applies.
    prDrawListRect(list, PrRect{-6, -6, 6, 6}, {.color = kBlack});
    prDrawListPopGroup(list);
    CHECK(render(faded, list) == PrStatus_Ok);
    CHECK(alphaAt(faded, 16, 16) == 128);

    Target multiplied = target(32, 32);
    prDrawListClear(list);
    prDrawListClearRect(list, PrRect{0, 0, 32, 32}, kBlue);
    prDrawListPushClipRect(list, PrRect{0, 0, 16, 32}, PrDrawEdges_Antialiased);
    group.opacity = 1;
    group.blendMode = PrDrawBlendMode_Multiply;
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, PrRect{-12, -12, 12, 12}, {.color = kRed});
    prDrawListPopGroup(list);
    prDrawListPopClip(list);
    CHECK(render(multiplied, list) == PrStatus_Ok);
    CHECK(pixel(multiplied, 14, 16) == "0 0 0 255");
    CHECK(pixel(multiplied, 18, 16) == "0 0 255 255");
    prDrawListRelease(list);
}

TEST_CASE("a backdrop on or inside a projected group reads what lies beneath through the projection") {
    // Red lies beneath the left half. Backdrops that move what they read to the right find it through the plane.
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode offset{};
    offset.kind = PrDrawFilterKind_Offset;
    offset.inputs[0] = PrDrawFilterInput_Backdrop;
    offset.offset = PrVec2{16, 0};
    prDrawFilterBuilderAdd(builder, &offset);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);

    PrMatrix4 identity = prMatrix4Identity();
    Target t = target(32, 32);
    PrDrawList* list = prDrawListCreate();
    prDrawListRect(list, PrRect{0, 0, 16, 32}, {.color = kRed});
    PrDrawGroup projected = prDrawGroupDefault();
    projected.bounds = PrRect{0, 0, 32, 32};
    projected.projection = &identity;
    projected.backdrop = filter;
    prDrawListPushGroup(list, &projected);
    prDrawListRect(list, PrRect{0, 16, 16, 32}, {.color = kGreen});
    PrDrawGroup inner = prDrawGroupDefault();
    inner.bounds = PrRect{0, 0, 32, 32};
    inner.backdrop = filter;
    prDrawListPushGroup(list, &inner);
    prDrawListPopGroup(list);
    prDrawListPopGroup(list);
    CHECK(render(t, list) == PrStatus_Ok);
    // The group's own backdrop and the inner one both read the red beneath. The inner one reads the green that the
    // plane drew over it.
    CHECK(pixel(t, 24, 8) == "255 0 0 255");
    CHECK(pixel(t, 24, 24) == "0 255 0 255");
    CHECK(pixel(t, 8, 8) == "255 0 0 255");
    CHECK(pixel(t, 8, 24) == "0 255 0 255");
    prDrawListRelease(list);

    // A plane drawn at twice its size: the inner backdrop moves what it reads by 16 units of the plane, which are 32
    // target pixels, so the red beneath on the left shows on the right.
    PrMatrix4 doubled = prMatrix4Scale(PrVec3{2, 2, 1});
    Target wide = target(64, 32);
    list = prDrawListCreate();
    prDrawListRect(list, PrRect{0, 0, 16, 32}, {.color = kRed});
    PrDrawGroup plane = prDrawGroupDefault();
    plane.bounds = PrRect{0, 0, 32, 16};
    plane.projection = &doubled;
    prDrawListPushGroup(list, &plane);
    prDrawListPushGroup(list, &inner);
    prDrawListPopGroup(list);
    prDrawListPopGroup(list);
    CHECK(render(wide, list) == PrStatus_Ok);
    CHECK(pixel(wide, 40, 8) == "255 0 0 255");
    CHECK(pixel(wide, 56, 8) == "0 0 0 0");
    CHECK(pixel(wide, 8, 8) == "255 0 0 255");
    prDrawListRelease(list);
    prDrawFilterRelease(filter);
}

TEST_CASE("a backdrop inside an isolated group reads what lies beneath it, unless the group is a backdrop root") {
    // Red lies beneath the left half. A backdrop that moves what it reads to the right finds it through the group.
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode offset{};
    offset.kind = PrDrawFilterKind_Offset;
    offset.inputs[0] = PrDrawFilterInput_Backdrop;
    offset.offset = PrVec2{16, 0};
    prDrawFilterBuilderAdd(builder, &offset);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);

    PrDrawGroup inner = prDrawGroupDefault();
    inner.bounds = PrRect{0, 0, 32, 32};
    inner.backdrop = filter;
    // The group draws into a layer if what it holds blends, and straight onto the target if not. The backdrop reads the
    // same either way: the red beneath, and the green that the group drew before it.
    const PrDrawBlendMode blends[] = {PrDrawBlendMode_Multiply, PrDrawBlendMode_Normal};
    const bool roots[] = {false, true};
    for (PrDrawBlendMode blend : blends) {
        CAPTURE(int(blend));
        for (bool root : roots) {
            CAPTURE(root);
            Target t = target(32, 32);
            PrDrawList* list = prDrawListCreate();
            prDrawListRect(list, PrRect{0, 0, 16, 32}, {.color = kRed});
            PrDrawGroup isolated = prDrawGroupDefault();
            isolated.isolated = true;
            isolated.backdropRoot = root;
            prDrawListPushGroup(list, &isolated);
            prDrawListRect(list, PrRect{0, 16, 16, 32}, {.color = kGreen, .blendMode = blend});
            prDrawListPushGroup(list, &inner);
            prDrawListPopGroup(list);
            prDrawListPopGroup(list);
            CHECK(render(t, list) == PrStatus_Ok);
            // A backdrop root's backdrop reads only what the group drew.
            CHECK(pixel(t, 24, 8) == (root ? "0 0 0 0" : "255 0 0 255"));
            CHECK(pixel(t, 24, 24) == "0 255 0 255");
            CHECK(pixel(t, 8, 8) == "255 0 0 255");
            CHECK(pixel(t, 8, 24) == "0 255 0 255");
            prDrawListRelease(list);
        }
    }
    prDrawFilterRelease(filter);
}

TEST_CASE("a projected group whose plane is edge-on draws nothing") {
    PrMatrix4 edge = prMatrix4Rotate(PrVec3{0, 1, 0}, 3.14159265f / 2);
    PrMatrix4 eye = prMatrix4Perspective(10);
    PrMatrix4 place = prMatrix4Translate(PrVec3{2, 0.5f, 0});
    PrMatrix4 seen = prMatrix4Concat(&edge, &eye);
    seen = prMatrix4Concat(&seen, &place);
    Target t = target(4, 1);
    PrDrawList* list = prDrawListCreate();
    pushProjected(list, &seen, PrRect{-5, -5, 5, 5});
    prDrawListRect(list, PrRect{-5, -5, 5, 5}, {.color = kBlack});
    prDrawListPopGroup(list);
    prDrawListRect(list, PrRect{3, 0, 4, 1}, {.color = kBlack});
    CHECK(render(t, list) == PrStatus_Ok);
    CHECK(alphaRow(t, 0) == "0 0 0 255");
    prDrawListRelease(list);
}

TEST_CASE("a blur on a projected group spreads along its plane's axis, wherever the plane lands") {
    // The plane is turned a quarter turn in itself before it tilts, so its x axis runs down the target. A blur along
    // the plane's x spreads the square up and down the target, and not across it.
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode blur{};
    blur.kind = PrDrawFilterKind_Blur;
    blur.inputs[0] = PrDrawFilterInput_Source;
    blur.blur.sigma = PrVec2{3, 0};
    prDrawFilterBuilderAdd(builder, &blur);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    PrMatrix4 quarter = prMatrix4Rotate(PrVec3{0, 0, 1}, 3.14159265f / 2);
    PrMatrix4 tilted = tiltedPlane(0.4f, 120, PrVec2{16, 16});
    PrMatrix4 seen = prMatrix4Concat(&quarter, &tilted);
    Target t = target(32, 32);
    PrDrawList* list = prDrawListCreate();
    PrDrawGroup group = prDrawGroupDefault();
    group.bounds = PrRect{-14, -14, 14, 14};
    group.projection = &seen;
    group.filter = filter;
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, PrRect{-2, -2, 2, 2}, {.color = kBlack});
    prDrawListPopGroup(list);
    prDrawFilterRelease(filter);
    CHECK(render(t, list) == PrStatus_Ok);
    PrVec2 center{};
    REQUIRE(prMatrix4MapPoint(&seen, PrVec2{0, 0}, &center));
    uint32_t cx = uint32_t(center.x);
    uint32_t cy = uint32_t(center.y);
    CHECK(alphaAt(t, cx, cy) > 0);
    CHECK(alphaAt(t, cx, cy - 5) > 8);
    CHECK(alphaAt(t, cx, cy + 5) > 8);
    CHECK(alphaAt(t, cx - 5, cy) == 0);
    CHECK(alphaAt(t, cx + 5, cy) == 0);
    prDrawListRelease(list);
}

TEST_CASE("a half-float render keeps colors past white through paint, groups and filters") {
    // Columns of eight pixels: a bright solid, a gradient at three times white, a half-float image at twice white, a
    // group at half opacity over four times white, and a blurred group over three times white.
    PrDrawList* list = prDrawListCreate();
    const PrColor bright{4, 2, 0.5f, 1};
    prDrawListRect(list, PrRect{0, 0, 8, 8}, {.color = bright});
    PrDrawColorStop stops[2] = {
        {.offset = 0, .color = PrColor{3, 3, 3, 1}},
        {.offset = 1, .color = PrColor{3, 3, 3, 1}},
    };
    PrDrawBrush gradient = prDrawBrushLinear(PrVec2{8, 0}, PrVec2{16, 0}, stops, 2);
    prDrawListRect(list, PrRect{8, 0, 16, 8}, {.brush = &gradient});
    PrFloat16 texels[4 * 4];
    for (uint32_t i = 0; i < 16; ++i)
        texels[i] = prFloat16FromFloat(i % 4 < 3 ? prColorTransferDecode(PrColorTransfer_Srgb, 2) : 1.0f);
    const PrTextureSource* image = prTextureSourceCreateCopy(PrPixelView{reinterpret_cast<const uint8_t*>(texels), 16, {2, 2}},
        PrPixelFormat_RgbaF16, PrTextureAlpha_Premultiplied);
    drawImageRect(list, harnessMemoryImage(image, PrRect{0, 0, 2, 2}), PrRect{16, 0, 24, 8}, PrDrawSampling_Nearest);
    PrDrawGroup half = prDrawGroupDefault();
    half.opacity = 0.5f;
    prDrawListPushGroup(list, &half);
    prDrawListRect(list, PrRect{24, 0, 32, 8}, {.color = PrColor{4, 4, 4, 1}});
    prDrawListPopGroup(list);
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode blur{};
    blur.kind = PrDrawFilterKind_Blur;
    blur.inputs[0] = PrDrawFilterInput_Source;
    blur.blur.sigma = PrVec2{1, 1};
    prDrawFilterBuilderAdd(builder, &blur);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    PrDrawGroup blurred = prDrawGroupDefault();
    blurred.filter = filter;
    prDrawListPushGroup(list, &blurred);
    prDrawListRect(list, PrRect{32, -8, 64, 16}, {.color = PrColor{3, 3, 3, 1}});
    prDrawListPopGroup(list);

    constexpr uint32_t kWidth = 48;
    Array<PrFloat16> wide(size_t(kWidth) * 8 * 4);
    PrPixels pixels{reinterpret_cast<uint8_t*>(wide.data()), size_t(kWidth) * 8, {kWidth, 8}};
    PrDrawRenderer* renderer = memoryRenderer();
    auto at = [&](uint32_t column) {
        const PrFloat16* p = wide.data() + (size_t(4) * kWidth + column * 8 + 4) * 4;
        return PrColor(PrColor16{p[0], p[1], p[2], p[3]});
    };
    auto near = [](PrColor a, PrColor b) {
        return prF32Abs(a.r - b.r) < 0.02f && prF32Abs(a.g - b.g) < 0.02f && prF32Abs(a.b - b.b) < 0.02f &&
            prF32Abs(a.a - b.a) < 0.02f;
    };
    REQUIRE(prDrawRendererRenderPixels(renderer, list, pixels, PrPixelFormat_RgbaF16) == PrStatus_Ok);
    CHECK(near(at(0), bright));
    CHECK(near(at(1), PrColor{3, 3, 3, 1}));
    CHECK(near(at(2), PrColor{2, 2, 2, 1}));
    CHECK(near(at(3), PrColor{2, 2, 2, 0.5f}));
    CHECK(near(at(4), PrColor{3, 3, 3, 1}));

    // A frame renders the same colors, encoded, whatever the display it is shown on, and refuses a target of 10-bit
    // channels.
    for (PrFloat16& channel : wide)
        channel = PrFloat16{};
    REQUIRE(prDrawRendererRenderPixels(renderer, list, pixels, PrPixelFormat_RgbaF16) == PrStatus_Ok);
    CHECK(near(at(0), bright));
    CHECK(near(at(1), PrColor{3, 3, 3, 1}));
    PrDrawFrame* frame = prDrawFrameCreate(renderer);
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(prDrawRendererDevice(renderer), nullptr, &commands));
    PrDrawTarget packed{.extent = {kWidth, 8}, .format = PrPixelFormat_Rgb10A2, .commands = commands};
    CHECK(prDrawFramePrepare(frame, list, &packed) == PrStatus_NotSupported);
    prGpuCommandsSubmit(commands);
    prDrawFrameDestroy(frame);

    // An image brush with a limit scales its texels down to it in linear light.
    PrDrawList* limited = prDrawListCreate();
    PrDrawBrush capped = prDrawBrushImage(harnessMemoryImage(image, PrRect{0, 0, 2, 2}), PrRect{0, 0, 48, 8},
        PrDrawSampling_Nearest);
    capped.image.limit = 1.5f;
    prDrawListRect(limited, PrRect{0, 0, 48, 8}, {.brush = &capped});
    for (PrFloat16& channel : wide)
        channel = PrFloat16{};
    REQUIRE(prDrawRendererRenderPixels(renderer, limited, pixels, PrPixelFormat_RgbaF16) == PrStatus_Ok);
    float limit = 1.055f * prF32Pow(1.5f, 1 / 2.4f) - 0.055f;
    CHECK(near(at(0), PrColor{limit, limit, limit, 1}));
    prDrawListRelease(limited);

    // An 8-bit render of the same list clamps.
    Target t = target(kWidth, 8);
    REQUIRE(render(t, list) == PrStatus_Ok);
    CHECK(pixel(t, 4, 4) == "255 255 128 255");
    prDrawRendererDestroy(renderer);
    prDrawFilterRelease(filter);
    prTextureSourceRelease(image);
    prDrawListRelease(list);
}

TEST_CASE("a group draws into the host's pixels, which keep each revision's contents once") {
    // The pixels are a texture on the device that the renderer renders on.
    PrGpuDevice* device = nullptr;
    REQUIRE(gpuDeviceCreate(PrGpuBackend_Memory, nullptr, &device) == PrStatus_Ok);
    PrDrawCpuOptions options = prDrawCpuOptionsDefault();
    PrDrawRenderer* renderer = prDrawCpuCreate(device, &options);
    REQUIRE(renderer != nullptr);
    Target held = target(4, 4);
    PrGpuTexture texture{};
    PrGpuNativeTexture native{.kind = PrGpuNativeTextureKind_Pixels, .pixels = {held.pixels, PrGpuFormat_Rgba8}};
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, held.pixels.extent,
        PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
    REQUIRE(prGpuTextureAdopt(device, &native, &desc, nullptr, nullptr, &texture) == PrStatus_Ok);
    uint64_t drawn = 0;
    PrDrawGroupLayer layer{.texture = texture, .extent = {4, 4}, .drawn = &drawn, .sampling = PrDrawSampling_Nearest};
    // A list of revisions `first` to `last` of a group whose bounds cover the target. Revision 1 replaces the pixels
    // with red, and each later one draws half-opaque blue over the left half, which would darken if it drew twice.
    auto list = [&](uint64_t first, uint64_t last) {
        PrDrawList* l = prDrawListCreate();
        layer.revision = last;
        PrDrawGroup group = prDrawGroupDefault();
        group.bounds = PrRect{0, 0, 8, 8};
        group.layer = &layer;
        prDrawListPushGroup(l, &group);
        for (uint64_t revision = first; revision <= last; ++revision) {
            PrDrawGroup segment = prDrawGroupDefault();
            segment.revision = revision;
            prDrawListPushGroup(l, &segment);
            if (revision == 1)
                prDrawListRect(l, PrRect{0, 0, 8, 8},
                    {.color = PrColor{1, 0, 0, 1}, .composite = PrDrawComposite_Copy});
            else
                prDrawListRect(l, PrRect{0, 0, 4, 8}, {.color = PrColor{0, 0, 1, 0.5f}});
            prDrawListPopGroup(l);
        }
        prDrawListPopGroup(l);
        return l;
    };
    auto drawnOnce = [&](const PrDrawList* l) {
        Target t = target(8, 8);
        REQUIRE(prDrawRendererRenderPixels(renderer, l, t.pixels, t.format) == PrStatus_Ok);
        return t;
    };
    PrDrawList* first = list(1, 1);
    Target once = drawnOnce(first);
    CHECK(drawn == 1);
    CHECK(pixel(once, 6, 6) == "255 0 0 255");
    CHECK(pixel(held, 3, 3) == "255 0 0 255");
    // The same list again draws nothing new into the pixels, which still show what they hold.
    CHECK(pixel(drawnOnce(first), 6, 6) == "255 0 0 255");
    // A list of revisions 1 and 2 draws only 2 over what the pixels hold, and drawn again draws nothing new.
    PrDrawList* second = list(1, 2);
    Target blended = drawnOnce(second);
    CHECK(drawn == 2);
    CHECK(pixel(blended, 6, 6) == "255 0 0 255");
    CHECK(pixel(blended, 1, 1) != "255 0 0 255");
    CHECK(pixel(drawnOnce(second), 1, 1) == pixel(blended, 1, 1));
    prDrawListRelease(first);
    prDrawListRelease(second);
    prGpuTextureRelease(device, texture);
    prDrawRendererDestroy(renderer);
    prGpuDeviceDestroy(device);
}

TEST_CASE("a texture of the device draws as a source, read in place, and again as it changes") {
    PrGpuDevice* device = nullptr;
    REQUIRE(gpuDeviceCreate(PrGpuBackend_Memory, nullptr, &device) == PrStatus_Ok);
    PrDrawCpuOptions options = prDrawCpuOptionsDefault();
    PrDrawRenderer* renderer = prDrawCpuCreate(device, &options);
    REQUIRE(renderer != nullptr);
    // A texture of 2 by 1 BGRA texels, red then blue.
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Bgra8, PrUVec2{2, 1}, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureCreate(device, &desc, &texture) == PrStatus_Ok);
    const uint8_t bgra[8] = {0, 0, 255, 255, 255, 0, 0, 255};
    prGpuTextureWrite(device, texture, PrIVec2{0, 0}, PrPixelView{bgra, 8, PrUVec2{2, 1}});

    PrDrawList* list = prDrawListCreate();
    PrTexture* drawn = harnessTexture(device, texture, PrTextureAlpha_None);
    PrDrawSource source = prDrawSourceTexture(drawn, PrRect{0, 0, 2, 1}, 0);
    PrDrawBrush brush = prDrawBrushImage(source, PrRect{0, 0, 4, 2}, PrDrawSampling_Nearest);
    prDrawListRect(list, PrRect{0, 0, 4, 2}, {.brush = &brush});
    Target t = target(4, 2);
    REQUIRE(prDrawRendererRenderPixels(renderer, list, t.pixels, t.format) == PrStatus_Ok);
    CHECK(pixel(t, 0, 0) == "255 0 0 255");
    CHECK(pixel(t, 3, 1) == "0 0 255 255");

    // What the texture holds now draws in the next render.
    const uint8_t green[8] = {0, 255, 0, 255, 0, 255, 0, 255};
    prGpuTextureWrite(device, texture, PrIVec2{0, 0}, PrPixelView{green, 8, PrUVec2{2, 1}});
    prTextureChanged(drawn);
    REQUIRE(prDrawRendererRenderPixels(renderer, list, t.pixels, t.format) == PrStatus_Ok);
    CHECK(pixel(t, 0, 0) == "0 255 0 255");

    prDrawListRelease(list);
    prTextureRelease(drawn);
    prGpuTextureRelease(device, texture);
    prDrawRendererDestroy(renderer);
    prGpuDeviceDestroy(device);
}

// A solid color that a test can change. Its source makes the texels again for each read, and counts the reads.
struct Painted {
    uint8_t color[4];
    uint32_t reads;

    // Returns a source of the color over `extent`. Each read of the source takes the color as it is at the time of the
    // read.
    const PrTextureSource* source(PrUVec2 extent) {
        PrTextureSourceDesc desc{
            .texture = prTextureDesc2d(PrGpuFormat_Rgba8, extent, PrTextureAlpha_Premultiplied),
            .read = [](void* PR_NULLABLE context, PrTextureRead* read) {
                Painted* held = static_cast<Painted*>(context);
                ++held->reads;
                const PrTextureDesc* texture = prTextureSourceDesc(prTextureReadSource(read));
                size_t size = prTextureReadSize(texture, prTextureReadInfo(read));
                uint8_t* texels = prTextureReadStorage(read);
                for (size_t i = 0; i < size; i += 4)
                    prMemCopy(texels + i, held->color, 4);
                prTextureReadComplete(read, PrStatus_Ok);
            },
            .context = this,
        };
        return prTextureSourceCreate(&desc);
    }
};

TEST_CASE("an owner that changes the texels of a callback source provides a new source, which the renderer draws") {
    Painted painted{{255, 0, 0, 255}, 0};
    PrDrawRenderer* renderer = memoryRenderer();
    Target t = target(8, 8);
    auto draw = [&](const PrTextureSource* image) {
        PrDrawList* list = prDrawListCreate();
        drawImageRect(list, harnessMemoryImage(image, PrRect{0, 0, 2, 2}), PrRect{0, 0, 8, 8}, PrDrawSampling_Nearest);
        REQUIRE(prDrawRendererRenderPixels(renderer, list, t.pixels, t.format) == PrStatus_Ok);
        prDrawListRelease(list);
    };
    const PrTextureSource* first = painted.source(PrUVec2{2, 2});
    draw(first);
    CHECK(pixel(t, 3, 3) == "255 0 0 255");
    // A source is immutable, so the owner provides its changed texels as another source, and the renderer reads that
    // source. The old source is freed with its last reference.
    painted.color[0] = 0;
    painted.color[2] = 255;
    const PrTextureSource* changed = painted.source(PrUVec2{2, 2});
    prTextureSourceRelease(first);
    draw(changed);
    CHECK(pixel(t, 3, 3) == "0 0 255 255");
    CHECK(painted.reads == 2);
    draw(changed);
    CHECK(painted.reads == 2);
    prTextureSourceRelease(changed);
    prDrawRendererDestroy(renderer);
}
