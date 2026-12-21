// The perspective example: Studio Kit panels of laid-out content standing in 3D, drawn and hit-tested through one
// projection, over a background that the application renders with its own pipeline, as a 3D engine would.
//
// Four panels are planes (prKitPlane) in a row that is itself a plane with a perspective, so they share one eye. The
// panels turn to face the pointer, and a click on a panel tweens it to the front and raises its level. The button and
// the slider on each panel answer where they are drawn, under the turn. Each panel's background blurs the application's
// background beneath it, as read through the panel's projection.
//
// A frame of the window is one command buffer. The application draws its background with its own pipeline, and lib/draw
// renders the UI's play over it in the same pass. The UI is prepared before that pass begins, so its backdrops cannot
// read the pass's target. A toggle chooses what the application provides instead: the background rendered first into a
// texture of its own, which it then copies into the pass, or a function that draws the background again into a texture
// that the renderer owns (PrDrawBeneath).

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_select.h"
#include "pr/array.h"
#include "pr/assert.h"
#include "pr/command.h"
#include "pr/compress.h"
#include "pr/compress_select.h"
#include "pr/draw_display.h"
#include "pr/draw_filter.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/file.h"
#include "pr/file_select.h"
#include "pr/float.h"
#include "pr/font_bundle.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/hash.h"
#include "pr/image.h"
#include "pr/image_select.h"
#include "pr/image_texture_source.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_choice.h"
#include "pr/kit_input.h"
#include "pr/kit_panel.h"
#include "pr/kit_text.h"
#include "pr/kit_theme.h"
#include "pr/layout_frame.h"
#include "pr/layout_scene.h"
#include "pr/layout_unit.h"
#include "pr/net_select.h"
#include "pr/print.h"
#include "pr/resource_select.h"
#include "pr/status.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/texture_cache.h"

#include "examples/perspective/perspective_gpu.h"

namespace {

using namespace perspective;
using namespace pr;

constexpr uint32_t kPanels = 4;

// The distance from the eye to the row of panels, in px.
constexpr float kEye = 900;

// The height of a panel, in px.
constexpr float kPanelHeight = 400;

// How long a panel takes to come to the front or go back, in milliseconds.
constexpr double kTurnMilliseconds = 400;

// The tweens of a panel, kept on the row under the example's owner, at the key of the panel times Channel_Count plus
// the channel. The row exists before the panels' records are made, which need the tweened values.
enum {
    Channel_Depth,
    Channel_Turn,
    Channel_Scale,
    Channel_Count,
};
typedef uint32_t Channel;

// The address that owns the example's tweens.
constexpr char kTweenOwner = 0;

// What a panel shows.
struct PanelText {
    const char* caption;
    const char* heading;
    const char* body;
    const char* action;
};

constexpr PanelText kPanelText[kPanels] = {
    {
        "LAYOUT", "Boxes the engine placed",
        "Every panel is laid out flat by the layout engine: a heading, a picture, a paragraph that wraps to the width it "
            "was given, and controls. Nothing in its layout knows that it will be turned.",
        "Measure",
    },
    {
        "DRAW", "One projection to the target",
        "A panel is a projected group. Its content is drawn flat into a layer, and the layer is composited through the "
            "projection, sampled from mip levels so that the far edge stays smooth.",
        "Record",
    },
    {
        "INPUT", "The pointer takes the same map",
        "Hit testing maps the pointer back through the projection into the panel's plane, so a click lands where the "
            "panel is drawn. The button and the slider below answer under the turn.",
        "Route",
    },
    {
        "MOTION", "Tweened to the front",
        "Clicking a panel tweens its depth, its turn and its scale toward new targets, and raises its level so that it "
            "paints over its neighbors, while the pointer keeps turning the row.",
        "Replay",
    },
};

// ---------------------------------------------------------------------------------------------------------------------
// The host's background

// The background, in logical pixels: a vertical gradient under a grid of cells that drifts with time. Some cells are
// lit in a color of the palette, whose strength pulses (perspective_gpu.slang).
constexpr float kCell = 64;
constexpr float kGap = 8;
constexpr float kDrift[2] = {18, 10};       // px per second
constexpr float kPalette[4][3] = {
    {0.20f, 0.45f, 0.95f}, {0.85f, 0.25f, 0.55f}, {0.95f, 0.62f, 0.18f}, {0.15f, 0.75f, 0.65f},
};
constexpr float kTop[3] = {0.06f, 0.07f, 0.15f};
constexpr float kBottom[3] = {0.20f, 0.09f, 0.24f};

// ---------------------------------------------------------------------------------------------------------------------
// The panels

// The example's state: the panels' values, which panel is in front, and what the panels' painters draw with.
struct Panels {
    // The picture, and the codecs that its source decodes with whenever the cache reads it. The codecs outlive the
    // picture.
    PrCompressCodecSet* PR_NULLABLE compress = nullptr;
    PrImageCodecSet* PR_NULLABLE images = nullptr;
    const PrTextureSource* picture = nullptr;
    PrTextureCache* PR_NULLABLE textures = nullptr; // the cache on the window's device that realizes the picture

    // The tree keeps the picture's drawing, which draws a texture of the cache. `pictureEpoch` advances whenever the
    // drawing must be made again for a reason that the cache's generation does not show: the window set another cache.
    uint64_t pictureEpoch = 0;

    const PrDrawFilter* frosted = nullptr; // the blur that a panel's background applies to what lies beneath it
    PrColor glass{};
    PrColor rim{};
    float sliders[kPanels] = {0.35f, 0.5f, 0.65f, 0.8f};
    uint32_t presses[kPanels] = {};
    uint32_t chosen = kPanels;                  // the panel in front, or kPanels for none
    bool redraw = false;                        // the host provides what lies beneath as a function, not a texture
};

// Draws a panel's background: a rounded pane that blurs what lies beneath it under a translucent tint, and its rim.
void paintGlass(void* context, PrVec2 size, PrDrawRecorder* recorder) {
    const Panels& p = *static_cast<const Panels*>(context);
    PrRect pane{0, 0, size.x, size.y};
    PrCornerRect shape = prCornerRectRound(pane, 12);
    PrDrawLayer group = prDrawLayerDefault();
    group.bounds = pane;
    group.backdrop = p.frosted;
    prDrawPushClip(recorder, PrDrawClip{.geometry = prDrawGeometryCornerRect(shape)});
    prDrawPushLayer(recorder, &group);
    prDrawShape(recorder, prDrawGeometryRect(pane), {.color = p.glass});
    prDrawPop(recorder);
    prDrawPop(recorder);
    PrDrawStroke rim = prDrawStrokeDefault();
    rim.shape.width = 1;
    rim.align = PrDrawStrokeAlign_Inside;
    prDrawShape(recorder, prDrawGeometryCornerRect(shape), {.color = p.rim, .stroke = &rim});
}

// Sets the cache that the picture realizes in, or none. The picture's drawing is made again in the next round.
void setTextures(Panels& p, PrTextureCache* PR_NULLABLE textures) {
    p.textures = textures;
    ++p.pictureEpoch;
}

// Returns the revision of the picture's drawing (PrLayoutContent::revision). It changes when the textures of the cache
// become invalid, so that the tree paints the picture again.
uint64_t pictureRevision(Panels& p) {
    uint64_t generation = p.textures != nullptr ? prTextureCacheGeneration(p.textures) : 0;
    return prHashMixKeys(generation, p.pictureEpoch);
}

// Draws the picture so that it covers the box, centered, with rounded corners.
void paintPicture(void* context, PrVec2 size, PrDrawRecorder* recorder) {
    Panels& p = *static_cast<Panels*>(context);
    if (p.picture == nullptr)
        return;
    // The painter's drawing is kept, and draws the picture's texture as it arrives. The drawing awaits it, so that the
    // tree asks for it until it does.
    if (p.textures == nullptr)
        return;
    const PrTexture* texture = nullptr;
    PrTextureCacheState state = prDrawRealize(recorder, p.textures, p.picture,
        prTextureCacheAskEncoded(PrTextureCacheFlag_Levels), &texture);
    // The cache holds the texture until the picture does.
    prTextureRelease(texture);
    if (state == PrTextureCacheState_Failed || texture == nullptr)
        return;
    PrUVec2 natural = prTextureSourceDesc(p.picture)->extent;
    float fit = prF32Max(size.x / float(natural.x), size.y / float(natural.y));
    PrVec2 drawn{float(natural.x) * fit, float(natural.y) * fit};
    PrRect at{(size.x - drawn.x) / 2, (size.y - drawn.y) / 2, (size.x + drawn.x) / 2, (size.y + drawn.y) / 2};
    PrDrawSource source = prDrawSourceTexture(texture, PrRect{0, 0, float(natural.x), float(natural.y)}, 0);
    PrDrawBrush brush = prDrawBrushImage(source, at, PrDrawSampling_Mipmap);
    prDrawShape(recorder, prDrawGeometryCornerRect(prCornerRectRound(PrRect{0, 0, size.x, size.y}, 6)), {.brush = &brush});
}

// Returns a panel's transform about its center: scaled, turned about x and then y, and moved along z.
PrMatrix4 panelTransform(float tilt, float turn, float depth, float scale) {
    PrMatrix4 m = prMatrix4Scale(PrVec3{scale, scale, 1});
    PrMatrix4 x = prMatrix4Rotate(PrVec3{1, 0, 0}, tilt);
    m = prMatrix4Concat(&m, &x);
    PrMatrix4 y = prMatrix4Rotate(PrVec3{0, 1, 0}, turn);
    m = prMatrix4Concat(&m, &y);
    PrMatrix4 z = prMatrix4Translate(PrVec3{0, 0, depth});
    return prMatrix4Concat(&m, &z);
}

void buildPanel(PrKit* kit, PrLayoutNode row, uint32_t index, Panels& p, const PrMatrix4& transform) {
    PrUi* ui = kit->ui;
    PrLayoutTree* tree = kit->tree;
    const PanelText& text = kPanelText[index];
    // The panel's content is a layer, which takes no room, so the panel's height is given.
    PrKitPlaneStyle plane{
        .box = {.place = {.height = prKitPx(kPanelHeight), .minWidth = prKitPx(210), .flex = PrKitFlex_Fill}},
        .zIndex = p.chosen == index ? 1 : 0,
        .backfaceHidden = true,
    };
    PrLayoutNode panel = prKitPlane(kit, row, {.transform = &transform}, plane);
    prUiSetFlags(ui, panel, PrUiFlag_Pressable);
    prUiSetCursor(ui, panel, PrAppCursor_Hand);
    if (prUiClicked(ui, panel, 0))
        p.chosen = p.chosen == index ? kPanels : index;

    // The background and the content are layers of the panel, so that the content paints over the background.
    PrKitBoxStyle cover{};
    PrLayoutNode under = prKitLayer(kit, panel, {}, cover);
    PrLayoutNode glass = prLayoutTreeFrameReplaced(tree, under, 0, 0);
    prKitPlace(kit, glass, {.flex = PrKitFlex_Fill});
    PrLayoutContent background{.kind = PrLayoutContentKind_Painter};
    background.painter.paint = paintGlass;
    background.painter.context = &p;
    prLayoutTreeFrameSetContent(tree, glass, &background);

    PrKitBoxStyle column{.gap = 10, .padding = prKitEdgesAll(16)};
    PrLayoutNode content = prKitLayer(kit, panel, {}, column);
    PrKitTextStyle caption{.role = PrKitTextRole_Caption, .tone = PrKitTone_Accent};
    prKitLabel(kit, content, {.text = text.caption}, caption);
    PrKitTextStyle heading{.role = PrKitTextRole_Heading};
    prKitLabel(kit, content, {.text = text.heading}, heading);
    PrLayoutNode picture = prLayoutTreeFrameReplaced(tree, content, 0, 0);
    prKitPlace(kit, picture, {.height = prKitPx(96), .flex = PrKitFlex_Fixed});
    PrLayoutContent painted{.kind = PrLayoutContentKind_Painter};
    painted.painter.paint = paintPicture;
    painted.painter.context = &p;
    painted.revision = pictureRevision(p);
    prLayoutTreeFrameSetContent(tree, picture, &painted);
    PrKitTextStyle body{.tone = PrKitTone_Secondary};
    prKitLabel(kit, content, {.text = text.body}, body);

    PrKitBoxStyle controls{.direction = PrKitDirection_Row, .align = PrKitAlign_Center, .gap = 10};
    PrLayoutNode line = prKitBox(kit, content, {}, controls);
    PrKitButton action{.text = text.action};
    PrKitButtonStyle small{.size = PrKitControlSize_Sm};
    if (prKitActivated(kit, prKitButton(kit, line, action, small)))
        ++p.presses[index];
    prKitSlider(kit, line, {.value = prKitScalarF32(&p.sliders[index]), .min = 0, .max = 1}, {});
    char counted[64];
    PrStringView written = formatToBuffer(Span(counted), "{} x{}, slider {:.2f}", text.action, p.presses[index],
        p.sliders[index]);
    PrKitTextStyle meta{.role = PrKitTextRole_Meta, .tone = PrKitTone_Muted};
    prKitLabel(kit, content, {.text = written}, meta);
}

// Declares the round: a header with the backdrop's toggle, and the row of panels in perspective.
void buildApp(void* context, PrKit* kit, PrLayoutNode root) {
    Panels& p = *static_cast<Panels*>(context);
    const PrKitPalette& palette = kit->theme.palette;
    p.glass = PrColor{palette.bg1.r, palette.bg1.g, palette.bg1.b, 0.5f};
    p.rim = palette.line2;
    PrUi* ui = kit->ui;

    PrKitPanelStyle header{
        .box = {
            .direction = PrKitDirection_Row,
            .align = PrKitAlign_Center,
            .gap = 16,
            .padding = prKitEdgesXY(10, 14),
        },
        .background = PrKitBackground_Hud,
        .rules = PrKitRuleFlag_All,
    };
    // The header stands at a level above the row, so that a panel tweened to the front passes under it.
    PrLayoutNode bar = prKitPanel(kit, prKitPlane(kit, root, {}, {.zIndex = 1}), {}, header);
    PrLayoutNode titles = prKitBox(kit, bar, {}, {.gap = 4});
    prKitPlace(kit, titles, {.flex = PrKitFlex_Grow});
    PrKitTextStyle caption{.role = PrKitTextRole_Caption, .tone = PrKitTone_Accent};
    prKitLabel(kit, titles, {.text = "PRAX / PANELS IN PERSPECTIVE"}, caption);
    PrKitTextStyle title{.role = PrKitTextRole_Title};
    prKitLabel(kit, titles, {.text = "A user interface that the layout engine placed, standing in 3D"}, title);
    PrKitTextStyle secondary{.tone = PrKitTone_Secondary};
    prKitLabel(kit, titles, {
        .text = "Move the pointer to turn the row. Click a panel to bring it forward. The panels blur the "
            "host's background through their projection.",
    }, secondary);
    prKitToggle(kit, bar, {.value = &p.redraw, .label = "Backdrop redrawn by the host"}, {});

    PrKitPlaneStyle stage{
        .box = {
            .direction = PrKitDirection_Row,
            .align = PrKitAlign_Center,
            .gap = 24,
            .padding = prKitEdgesXY(24, 8),
            .place = {.flex = PrKitFlex_Fill},
        },
        .perspective = kEye,
    };
    PrLayoutNode row = prKitPlane(kit, root, {}, stage);

    PrVec2 extent{};
    PrVec2 pointer{};
    float reach = 0;
    float lift = 0;
    PrRect viewport = prLayoutRectToPx(prLayoutNodeBounds(kit->tree, root, PrLayoutCoordinates_Viewport));
    extent = PrVec2{viewport.right - viewport.left, viewport.bottom - viewport.top};
    if (prUiPointer(ui, nullptr, &pointer) && extent.x > 1 && extent.y > 1) {
        reach = pointer.x / extent.x - 0.5f;
        lift = pointer.y / extent.y - 0.5f;
    }
    PrLayoutEasing easeOut{.x1 = 0, .y1 = 0, .x2 = 0.58, .y2 = 1, .kind = PrLayoutEasingKind_CubicBezier};
    for (uint32_t i = 0; i < kPanels; ++i) {
        bool front = p.chosen == i;
        auto tween = [&](Channel channel, float target) {
            return prUiTween(ui, row, &kTweenOwner, i * Channel_Count + channel, target, kTurnMilliseconds, 0, &easeOut);
        };
        float depth = tween(Channel_Depth, front ? 100.0f : -60.0f * float(i) - 90.0f);
        float rest = tween(Channel_Turn, front ? 0.0f : 0.18f * float(i) - 0.27f);
        float scale = tween(Channel_Scale, front ? 1.08f : 1.0f);
        // Each panel turns its front toward the pointer: the edge nearer the pointer comes toward the eye.
        PrMatrix4 transform = panelTransform(lift * 0.55f, rest - reach * 0.9f, depth, scale);
        buildPanel(kit, row, i, p, transform);
    }
}

// Opens the picture, picture.png of `resources`, and the blur that the panels' painters draw with. Returns false if the
// picture could not be read.
bool openPanels(Panels& p, PrResources* resources) {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode blur{};
    blur.kind = PrDrawFilterKind_Blur;
    blur.inputs[0] = PrDrawFilterInput_Backdrop;
    blur.blur.sigma = PrVec2{12, 12};
    blur.blur.edge = PrImageEdgeMode_Duplicate;
    prDrawFilterBuilderAdd(builder, &blur);
    p.frosted = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);

    const PrBlob* picture = prResourcesOpen(resources, "picture.png");
    if (picture == nullptr)
        return false;
    p.compress = prCompressCodecSetCreateDefault();
    p.images = prImageCodecSetCreateDefault(p.compress);
    bool read =
        prImageTextureSourceOpenBytes(prBlobBytes(picture), p.images, nullptr, PrImageTextureColor_Srgb, &p.picture) ==
        PrStatus_Ok;
    prBlobRelease(picture);
    return read;
}

void closePanels(Panels& p) {
    prTextureSourceRelease(p.picture);
    prImageCodecSetDestroy(p.images);
    prCompressCodecSetDestroy(p.compress);
    prDrawFilterRelease(p.frosted);
    p.picture = nullptr;
    p.images = nullptr;
    p.compress = nullptr;
    p.frosted = nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------
// The window

// The example in a window: its panels, its UI, the device that it renders on, and its own pipelines.
struct Window {
    PrFileSystem* PR_NULLABLE files = nullptr;
    PrClock* PR_NULLABLE clock = nullptr;
    PrResources* PR_NULLABLE resources = nullptr;
    Panels panels;

    PrFontSet* fonts = nullptr;
    PrTextShaper* shaper = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;   // presents the tree, whose frames `player` plays into `play`
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    PrLayoutPlayer* player = nullptr;
    PrDrawPlay play{};

    PrApp* app = nullptr;
    PrCommandRegistry* commands = nullptr;
    PrNet* PR_NULLABLE net = nullptr;           // only while automation is asked for
    PrCompressCodecSet* compress = nullptr;
    PrAppHost* host = nullptr;
    PrAppWindow* window = nullptr;
    PrTaskPool* pool = nullptr;
    PrTextureCache* PR_NULLABLE textures = nullptr;  // on `device`
    PrGpuDevice* device = nullptr;
    PrGpuSwapChain* swapChain = nullptr;
    PrDrawRenderer* renderer = nullptr;
    PrDrawFrame* frame = nullptr;
    Pipelines* pipelines = nullptr;
    PrAppCapturedFn PR_NULLABLE captured = nullptr;     // what the swap chain's capture hands its frame to
    void* PR_NULLABLE capturedContext = nullptr;
    PrGpuTexture background{};      // the background, rendered first when the example provides it as a texture

    float time = 0;                 // the background's time in this frame, in seconds
    PrClockTime origin{};           // the app's time at the first frame, or absent before it
    float pixelRatio = 1;           // this frame's display's
    float height = 0;               // this frame's viewport's, in logical pixels
};

// Declares a round: a panel with no background, so that the application's background shows beneath the UI, and the
// panels on it.
void build(void* context, PrUi*, const PrUiRound*) {
    Window& w = *static_cast<Window*>(context);
    PrKitPanelStyle style{
        .box = {.overflow = PrKitOverflow_Clip, .place = {.width = prKitPercent(100), .height = prKitPercent(100)}},
        .background = PrKitBackground_None,
    };
    buildApp(&w.panels, w.kit, prKitPanel(w.kit, kPrLayoutNodeNone, {}, style));
}

// Draws the background into the pass. The pass's pixel (0, 0) is the background's target pixel `origin`.
void drawBackground(const Window& w, PrGpuPass* pass, PrIVec2 origin) {
    BackgroundArguments arguments{};
    for (uint32_t i = 0; i < 4; ++i) {
        for (uint32_t k = 0; k < 3; ++k)
            arguments.palette[i][k] = kPalette[i][k];
    }
    for (uint32_t k = 0; k < 3; ++k) {
        arguments.top[k] = kTop[k];
        arguments.bottom[k] = kBottom[k];
    }
    arguments.origin[0] = float(origin.x);
    arguments.origin[1] = float(origin.y);
    arguments.drift[0] = kDrift[0];
    arguments.drift[1] = kDrift[1];
    arguments.pixelRatio = w.pixelRatio;
    arguments.time = w.time;
    arguments.height = w.height;
    arguments.cell = kCell;
    arguments.gap = kGap;
    pipelinesDrawBackground(w.pipelines, pass, arguments);
}

// Draws what lies beneath a region of the UI again, for a backdrop. The UI renders at the target's pixel (0, 0).
void redrawBeneath(void* PR_NULLABLE context, PrGpuPass* pass, PrIRect area) {
    drawBackground(*static_cast<const Window*>(context), pass, PrIVec2{area.left, area.top});
}

// Frees what the window made on its device, and the device.
void closeDevice(Window& w) {
    if (w.device != nullptr)
        prGpuTextureRelease(w.device, w.background);
    pipelinesDestroy(w.pipelines);
    prDrawFrameDestroy(w.frame);
    prDrawRendererDestroy(w.renderer);
    // The panels draw from the cache, which is destroyed with the device.
    setTextures(w.panels, nullptr);
    prTextureCacheDestroy(w.textures);
    w.textures = nullptr;
    prGpuSwapChainDestroy(w.swapChain);
    prGpuDeviceDestroy(w.device);
    w.background = PrGpuTexture{};
    w.pipelines = nullptr;
    w.frame = nullptr;
    w.renderer = nullptr;
    w.swapChain = nullptr;
    w.device = nullptr;
}

// Creates the platform's device on the pool, if the window has none.
void requestDevice(Window& w) {
    if (w.device != nullptr)
        return;
    PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
    options.pool = w.pool;
    w.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
}

// Returns true while the device is being created.
bool creatingDevice(const Window& w) {
    return w.device != nullptr && !prGpuDeviceIsReady(w.device);
}

// Returns true if the window can render. Frees a lost device with everything created on it, and creates another. Once
// the device is ready, creates the swap chain for SDR, the renderer and the example's pipelines. A device whose
// creation failed, or that cannot render to the window, stops the application.
bool openDevice(Window& w) {
    if (w.device != nullptr && prGpuDeviceIsLost(w.device)) {
        if (w.swapChain == nullptr) {
            printError("perspective: no GPU device to render with ({})\n",
                prStatusName(prGpuDeviceLostStatus(w.device)));
            prAppExit(w.app, 1);
            return false;
        }
        closeDevice(w);
    }
    requestDevice(w);
    if (w.device == nullptr || !prGpuDeviceIsReady(w.device) || prGpuDeviceIsLost(w.device))
        return false;
    if (w.swapChain != nullptr)
        return true;
    PrSurface surface = prAppWindowSurface(w.window);
    PrGpuSwapChainDesc desc{.intent = PrGpuSwapChainIntent_Sdr};
    // The window's images realize on its pool, in a cache on its device.
    PrTextureCacheDesc textures = prTextureCacheDescDefault(w.device);
    textures.tasks = w.pool;
    w.textures = prTextureCacheCreate(&textures);
    setTextures(w.panels, w.textures);
    if (prGpuSwapChainCreate(w.device, surface, &desc, &w.swapChain) != PrStatus_Ok ||
            prDrawRendererCreateForDevice(w.device, nullptr, &w.renderer) != PrStatus_Ok ||
            (w.pipelines = pipelinesCreate(w.device)) == nullptr) {
        printError("perspective: the device cannot render to the window\n");
        closeDevice(w);
        prAppExit(w.app, 1);
        return false;
    }
    // The window goes on with its events while pipelines compile, and shows the frame before meanwhile.
    w.frame = prDrawFrameCreate(w.renderer);
    prDrawFrameSetWaits(w.frame, false);
    return true;
}

// Returns `*texture` made again in `format` at `extent` if it is not already that.
PrGpuTexture textureFor(PrGpuDevice* device, PrGpuTexture* texture, PrGpuFormat format, PrUVec2 extent) {
    PrUVec2 held = texture->id != 0 ? prGpuTextureExtent(device, *texture) : PrUVec2{};
    if (texture->id == 0 || held.x != extent.x || held.y != extent.y) {
        prGpuTextureRelease(device, *texture);
        PrGpuTextureDesc desc = prGpuTextureDesc2d(format, extent,
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        *texture = PrGpuTexture{};
        prGpuTextureCreate(device, &desc, texture);
    }
    return *texture;
}

// Renders the background and the play over it into the swap chain's texture at `extent` target pixels, and presents.
// Returns Pending, and presents nothing, while the device compiles what the play draws with: the swap chain shows the
// frame before.
PrStatus render(Window& w, PrUVec2 extent) {
    PrGpuCommands* commands = nullptr;
    if (!prGpuCommandsBegin(w.device, nullptr, &commands))
        return PrStatus_InvalidState;
    PrGpuFormat format = prGpuSwapChainInfo(w.swapChain).format;
    PrGpuSubresources all{};
    PrDrawBeneath beneath{};
    if (!w.panels.redraw) {
        // The background, rendered into a texture of the example's own before the UI is prepared over it.
        PrGpuTexture background = textureFor(w.device, &w.background, format, extent);
        prGpuCommandsTextureBarrier(commands, background, all, PrGpuAccessFlag_ShaderRead,
            PrGpuAccessFlag_ColorAttachment);
        PrGpuPassDesc first = prGpuPassDescColor(background, PrGpuLoad_Clear, PrColor{0, 0, 0, 1});
        PrGpuPass* pass = prGpuPassBegin(commands, &first);
        drawBackground(w, pass, PrIVec2{0, 0});
        prGpuPassEnd(pass);
        prGpuCommandsTextureBarrier(commands, background, all, PrGpuAccessFlag_ColorAttachment,
            PrGpuAccessFlag_ShaderRead);
        beneath.kind = PrDrawBeneathKind_Texture;
        beneath.texture = background;
        beneath.extent = extent;
    } else {
        beneath.kind = PrDrawBeneathKind_Draw;
        beneath.draw = redrawBeneath;
        beneath.context = &w;
    }
    PrPixelFormat pixels = PrPixelFormat_Bgra8;
    prGpuFormatToPixelFormat(format, &pixels);
    PrDrawTarget into{.extent = extent, .format = pixels, .commands = commands, .beneath = &beneath};
    PrStatus status = prDrawFramePrepare(w.frame, &w.play, &into);
    prTextureCacheTrim(w.textures);
    PrGpuSwapChainFrame frame{};
    if (status == PrStatus_Pending || prGpuSwapChainAcquire(w.swapChain, extent, &frame) != PrStatus_Ok) {
        prGpuCommandsSubmit(commands);
        return status;
    }
    bool prepared = status == PrStatus_Ok;
    prGpuCommandsTextureBarrier(commands, frame.color, all, PrGpuAccessFlag_Discard, PrGpuAccessFlag_ColorAttachment);
    PrGpuPassDesc main = prGpuPassDescColor(frame.color, PrGpuLoad_Clear, PrColor{0, 0, 0, 1});
    PrGpuPass* pass = prGpuPassBegin(commands, &main);
    if (!w.panels.redraw)
        pipelinesCopy(w.pipelines, pass, w.background);
    else
        drawBackground(w, pass, PrIVec2{0, 0});
    if (prepared)
        prDrawFrameRender(w.frame, pass, PrIVec2{0, 0});
    prGpuPassEnd(pass);
    prGpuCommandsTextureBarrier(commands, frame.color, all, PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_Present);
    prGpuSwapChainPresent(w.swapChain, commands);
    prGpuCommandsSubmit(commands);
    return status;
}

bool open(void*, PrAppWindow*, const PrAppFrame*) {
    return true;
}

PrAppOutput frame(void* context, PrAppWindow*, const PrAppFrame* f) {
    Window& w = *static_cast<Window*>(context);
    // Frames continue while the device is being created.
    if (!openDevice(w))
        return PrAppOutput{.wantsFrame = creatingDevice(w)};
    prGpuSwapChainWait(w.swapChain);
    if (prClockTimeIsNone(w.origin))
        w.origin = f->time;
    w.time = float((f->time - w.origin) / 1000);
    w.pixelRatio = f->display.pixelRatio;
    w.height = f->extent.y;

    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(f);
    prUiFrame(w.ui, &desc, build, &w);

    // The frame committed the tree's scene to the compositor, whose frame plays it at the pixel ratio. The background
    // lies beneath the play in its pass, so the play fills its own canvas.
    prLayoutCompositorPlay(w.compositor, 0, prAffine2Scale(PrVec2{w.pixelRatio, w.pixelRatio}), w.player, &w.play);

    PrUVec2 extent{uint32_t(prF32Round(f->extent.x * w.pixelRatio)), uint32_t(prF32Round(f->extent.y * w.pixelRatio))};
    PrStatus rendered = extent.x != 0 && extent.y != 0 ? render(w, extent) : PrStatus_Ok;
    // The background moves in every frame. A frame whose pipelines compile shows the frame before.
    PrAppOutput output = prUiOutput(w.ui);
    output.wantsFrame = true;
    output.settling = output.settling || rendered == PrStatus_Pending;
    return output;
}

void event(void* context, PrAppWindow*, const PrAppEvent* e) {
    Window& w = *static_cast<Window*>(context);
    if (e->kind == PrAppEventKind_CloseRequested) {
        prAppStop(w.app);
        return;
    }
    if (e->kind == PrAppEventKind_KeyDown && e->keyboard.key == PrAppKey_Escape) {
        prAppStop(w.app);
        return;
    }
    prUiPushEvent(w.ui, kPrUiViewportMain, e);
    prAppWindowRequestFrame(w.window);
}

// Captures the window's next frame through its swap chain, or answers with no pixels before it has one. A second
// request before that frame replaces the first.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    Window& w = *static_cast<Window*>(context);
    if (w.swapChain == nullptr) {
        captured(capturedContext, PrPixelView{});
        return;
    }
    w.captured = captured;
    w.capturedContext = capturedContext;
    prGpuSwapChainRequestCapture(w.swapChain, [](void* PR_NULLABLE context, PrPixelView texels, PrGpuSwapChainInfo info) {
        Window& w = *static_cast<Window*>(context);
        prDrawDisplayCaptureConvert(texels, info, w.captured, w.capturedContext);
    }, &w);
}

// Composes the example: the file system and the resources, the host, the pool, the panels, the fonts, the UI and the
// window. The device is created on the pool while the panels, the fonts and the window open. The window renders once
// the device is ready, and its close stops the application.
bool start(void* context, PrApp* app) {
    Window& w = *static_cast<Window*>(context);
    w.app = app;
    // The picture and the fonts are among the program's resources, and the host records automation in the files.
    w.files = prFileSystemCreate(PrFileBackend_Default);
    w.clock = prAppClock(app);
    w.resources = prResourcesCreate(PrResourceBackend_Default);
    if (w.files == nullptr || w.resources == nullptr) {
        printError("perspective: the build has no file system, or the program has no resources\n");
        prAppExit(app, 1);
        return false;
    }
    w.commands = prCommandRegistryCreate();
    w.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default, w.clock) : nullptr;
    w.compress = prCompressCodecSetCreateDefault();
    PrAppHostDesc host{
        .app = app,
        .clock = w.clock,
        .name = "perspective",
        .commands = w.commands,
        .net = w.net,
        .files = w.files,
        .compress = w.compress,
    };
    w.host = prAppHostCreate(&host);
    w.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    requestDevice(w);
    if (!openPanels(w.panels, w.resources))
        printError("perspective: its resource picture.png could not be read\n");
    w.fonts = prFontSetCreate(nullptr);
    PrFontBundle bundle = PrFontBundle_Complete;
    if (prFontBundleInstall(w.fonts, w.resources, &bundle, 1) == 0) {
        printError("perspective: the font bundles among its resources could not be installed\n");
        prAppExit(app, 1);
        return false;
    }
    w.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc treeDesc{.shaper = w.shaper};
    w.tree = prLayoutTreeCreate(&treeDesc);
    PrLayoutCompositorDesc compositorDesc{.clock = w.clock, };
    w.compositor = prLayoutCompositorCreate(&compositorDesc);
    PrUiDesc uiDesc{.tree = w.tree, .compositor = w.compositor};
    w.ui = prUiCreate(&uiDesc);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, w.fonts);
    w.kit = prKitCreate(w.ui, &theme);
    w.player = prLayoutPlayerCreate();
    PrAppWindowDesc desc{
        .title = "Prax Perspective",
        .extent = {1180, 820},
        .handler = {.context = &w, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &w.window) != PrStatus_Ok) {
        printError("perspective: the window could not be created\n");
        prAppExit(app, 1);
        return false;
    }
    prAppWindowSetCapture(w.window, capture, &w);
    return true;
}

void appEvent(void* context, PrApp*, const PrAppEvent* e) {
    prAppHostEvent(static_cast<Window*>(context)->host, e);
}

// Frees what start composed, in reverse, whether or not it finished.
void shutdown(void* context, PrApp*) {
    Window& w = *static_cast<Window*>(context);
    closeDevice(w);
    prAppWindowDestroy(w.window);
    prLayoutPlayerDestroy(w.player);
    prKitDestroy(w.kit);
    prUiDestroy(w.ui);
    prLayoutCompositorDestroy(w.compositor);
    prLayoutTreeDestroy(w.tree);
    prTextShaperDestroy(w.shaper);
    prFontSetDestroy(w.fonts);
    closePanels(w.panels);
    prTaskPoolDestroy(w.pool);
    prAppHostDestroy(w.host);
    prCompressCodecSetDestroy(w.compress);
    prNetDestroy(w.net);
    prCommandRegistryDestroy(w.commands);
    prResourcesDestroy(w.resources);
    prFileSystemDestroy(w.files);
}

} // namespace

int main() {
    prCrashHandler();
    static Window w;
    PrApp* app = prAppCreate(PrAppBackend_Default, nullptr);
    return prAppRun(app, {.context = &w, .start = start, .event = appEvent, .shutdown = shutdown});
}
