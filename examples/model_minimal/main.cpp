// A model on screen: opens a glTF or USD file, presents it on a stage, orbits it with a drag and the wheel, and draws
// it with the forward renderer in a GPU view of a Studio window. With --windows, each of several windows shows the
// model in a view of its own, and every view draws with the application's one renderer.
//
// model_minimal FILE [--capture PNG] [--windows 1-4]

#include "pr/array.h"
#include "pr/atomic.h"
#include "pr/camera_orbit.h"
#include "pr/compress_select.h"
#include "pr/construct.h"
#include "pr/file.h"
#include "pr/image_select.h"
#include "pr/kit.h"
#include "pr/kit_image.h"
#include "pr/model_select.h"
#include "pr/render_display.h"
#include "pr/render_forward.h"
#include "pr/render_mesh_content.h"
#include "pr/stage.h"
#include "pr/studio_app.h"
#include "pr/texture_select.h"
#include "pr/thread.h"

namespace {

using namespace pr;

constexpr uint32_t kMaxWindows = 4;

// The renderer on the application's device, which every view on the device shares.
struct Renderer {
    PrRender* render;
    PrRenderForward* forward;
};

void* PR_NULLABLE createRenderer(PrGpuDevice* device, PrTextureCache* PR_NULLABLE textures, PrTaskPool* PR_NULLABLE pool) {
    Renderer r{};
    PrRenderOptions options{.textures = textures, .tasks = pool};
    if (prRenderCreate(device, &options, &r.render) != PrStatus_Ok)
        return nullptr;
    if (prRenderForwardCreate(r.render, nullptr, &r.forward) != PrStatus_Ok) {
        prRenderDestroy(r.render);
        return nullptr;
    }
    return create<Renderer>(r);
}

constexpr PrStudioAppDeviceObjectType kRenderer{
    .create = createRenderer,
    .destroy = [](void* object) {
        Renderer* r = static_cast<Renderer*>(object);
        prRenderForwardDestroy(r->forward);
        prRenderDestroy(r->render);
        destroy(r);
    },
    .frameBegin = [](void* object) { prRenderFrameBegin(static_cast<Renderer*>(object)->render); },
};

struct Minimal;

// A window's view of the model: its presentation on the renderer that it last rendered with, and its camera.
struct View {
    Minimal* minimal;
    PrStudioWindow* window;
    PrStudioWindowGpuView* gpu;
    Renderer* renderer;
    PrRenderScene scene;
    PrRenderContent* content;       // the scene's mesh content
    PrModelPlacement* placement;
    PrStage* stage;
    PrGpuDevice* device;
    PrGpuTexture texture;           // what the view shows, in half floats of lib/draw's colors
    PrUVec2 textureExtent;
    PrCameraOrbit orbit;
    PrCameraInput input;
    uint64_t fitted;
};

// The model, which every view shows, and the capture of the first window.
struct Minimal {
    PrStringView capture;
    const PrImageCodecSet* images;
    const PrStudioWindowDesc* window;   // of every window, each with a view of its own as its context
    PrModel* model;
    uint32_t presented;             // the views that present the model on its renderer
    View views[kMaxWindows];
    uint32_t viewCount;
    PrThread waker;                 // wakes the application once the capture is due
    Atomic<bool> due;
    Atomic<bool> captured;          // set on the device's thread once the capture is written
};

View& viewOf(void* context) {
    return *static_cast<View*>(context);
}

Minimal& minimalOf(void* context) {
    return *static_cast<Minimal*>(context);
}

// Frees the view's presentation. The model leaves the renderer with the last view that presents it.
void unpresent(View& v) {
    if (v.renderer == nullptr)
        return;
    prStageDestroy(v.stage);
    prModelPlacementDestroy(v.placement);
    prRenderContentDestroy(v.content);
    prRenderSceneDestroy(v.renderer->render, v.scene);
    if (--v.minimal->presented == 0)
        prModelPopulate(v.minimal->model, nullptr);
    prGpuTextureRelease(v.device, v.texture);
    v.renderer = nullptr;
    v.placement = nullptr;
    v.stage = nullptr;
    v.texture = PrGpuTexture{};
    v.textureExtent = PrUVec2{};
    v.fitted = 0;
}

// Writes the captured frame as a PNG. Called on the device's thread.
void writeCapture(void* context, PrPixelView rgba) {
    Minimal& m = minimalOf(context);
    size_t size = 0;
    prImageCodecSetEncode(m.images, "image/png", rgba, nullptr, 0, &size);
    Array<uint8_t> png(size);
    if (prImageCodecSetEncode(m.images, "image/png", rgba, png.begin(), size, &size) == PrStatus_Ok)
        prFileWrite(m.capture, PrByteView{png.begin(), size});
    m.captured.store(true);
    prAppWake(prStudioWindowApp(m.views[0].window));
}

// Wakes the application once the window has shown for a while. The wake comes whether or not the display shows the
// window, and the frame that it asks for is captured.
void wakeForCapture(void* context) {
    Minimal& m = minimalOf(context);
    prThreadSleep(3000);
    m.due.store(true);
    prAppWake(prStudioWindowApp(m.views[0].window));
}

// Opens the other windows, and takes up a wake: captures the next frame once the capture is due, and stops once it is
// written.
bool start(void* context, PrStudioApp* app) {
    Minimal& m = minimalOf(context);
    PrStudioWindowDesc desc = *m.window;
    for (uint32_t i = 1; i < m.viewCount; ++i) {
        desc.context = &m.views[i];
        PrStudioWindow* window = nullptr;
        if (prStudioWindowCreate(app, &desc, &window) != PrStatus_Ok)
            return false;
    }
    return true;
}

void appEvent(void* context, PrStudioApp* app, const PrAppEvent*) {
    Minimal& m = minimalOf(context);
    if (m.captured.load())
        prStudioAppStop(app);
    else if (m.due.exchange(false))
        prStudioWindowCapture(m.views[0].window, writeCapture, &m);
}

// The model, the view's presentation and its camera move on, before the frame's rounds. The camera fits the stage
// whenever its sphere changes.
void beginFrame(void* context, PrStudioWindow*, const PrAppFrame* f) {
    View& v = viewOf(context);
    prModelUpdate(v.minimal->model);
    if (v.stage != nullptr) {
        prStageUpdate(v.stage, float(f->delta));
        PrSphere sphere{};
        if (prStageRevision(v.stage) != v.fitted && prStageSphere(v.stage, &sphere)) {
            prCameraOrbitFit(&v.orbit, sphere);
            v.fitted = prStageRevision(v.stage);
        }
    }
    prCameraOrbitAdvance(&v.orbit, &v.input, float(f->delta));
    v.input = PrCameraInput{};
    prStudioWindowGpuViewInvalidate(v.gpu);
}

// The view fills the window. A drag turns the orbit, and the wheel moves it nearer or farther.
void build(void* context, PrStudioWindow* window, PrLayoutNode root, PrVec2) {
    View& v = viewOf(context);
    PrUi* ui = prStudioWindowUi(window);
    PrKitPlace place{.width = prKitPercent(100), .height = prKitPercent(100)};
    PrLayoutNode shown = prKitEmbed(prStudioWindowKit(window), root, {.embed = prStudioWindowGpuViewEmbed(v.gpu)}, place);
    prUiSetFlags(ui, shown, PrUiFlag_Pressable | PrUiFlag_Wheel);
    PrUiDrag drag{};
    if (prUiDrag(ui, shown, 0, 0, &drag))
        v.input.drag = v.input.drag + drag.delta;
    PrVec2 wheel{};
    if (prUiWheel(ui, shown, &wheel))
        v.input.wheel += wheel.y / 50;
}

// Presents the model on the renderer's device the first time, then draws the stage's light, the scene's content and one
// view, which the display pass maps into the view's texture.
PrStudioWindowGpuOutput render(void* context, const PrStudioWindowRender* render) {
    View& v = viewOf(context);
    Renderer* r = static_cast<Renderer*>(prStudioAppDeviceObject(render->app, &kRenderer));
    if (r == nullptr || render->extent.x == 0 || render->extent.y == 0)
        return PrStudioWindowGpuOutput{};
    if (v.renderer != r) {
        v.renderer = r;
        v.device = render->device;
        v.scene = prRenderSceneCreate(r->render);
        v.content = prRenderMeshContentCreate(r->render, v.scene);
        if (v.minimal->presented++ == 0)
            prModelPopulate(v.minimal->model, r->render);
        PrModelPlacementDesc placed = prModelPlacementDescDefault(v.scene);
        v.placement = prModelPlacementCreate(v.minimal->model, &placed);
        v.stage = prStageCreate(r->render, v.scene, nullptr);
        prStageAdd(v.stage, v.placement);
    }
    PrRenderContentFrame* content = prRenderContentPrepare(v.content, render->graph, nullptr, 0);
    PrStageFrame lit{};
    prStageFrame(v.stage, render->graph, content, &lit);
    PrRenderForwardViewDesc view = prRenderForwardViewDescDefault();
    view.camera = prCameraOrbitCamera(&v.orbit, float(render->extent.x) / float(render->extent.y));
    view.extent = render->extent;
    view.exposure = lit.exposure;
    PrRenderForwardDesc desc = prRenderForwardDescDefault();
    desc.contents = &content;
    desc.contentCount = 1;
    desc.lights = lit.lights;
    desc.environment = lit.environment;
    desc.time = lit.time;
    desc.probes = lit.probes;
    desc.views = &view;
    desc.viewCount = 1;
    PrRenderForwardViewTextures textures{};
    prRenderForwardAdd(r->forward, render->graph, &desc, &textures);
    if (v.textureExtent.x != render->extent.x || v.textureExtent.y != render->extent.y) {
        prGpuTextureRelease(v.device, v.texture);
        PrGpuTextureDesc shown = prGpuTextureDesc2d(PrGpuFormat_Rgba16F, render->extent,
            PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_Sampled);
        if (prGpuTextureCreate(v.device, &shown, &v.texture) != PrStatus_Ok)
            return PrStudioWindowGpuOutput{};
        v.textureExtent = render->extent;
    }
    PrGpuGraphTexture shown = prGpuGraphImportTexture(render->graph, v.texture, PrGpuAccessFlag_ShaderRead);
    PrRenderDisplayOptions display{
        .exposure = 1.45f,
        .headroom = render->headroom > 1 ? render->headroom : 1,
        .toneMap = PrRenderToneMap_AcesLuminance,
    };
    prRenderDisplayAdd(r->render, render->graph, textures.color, shown, &display);
    prGpuGraphLeaveTexture(render->graph, shown, PrGpuAccessFlag_ShaderRead);
    return PrStudioWindowGpuOutput{.texture = shown, .alpha = PrTextureAlpha_None};
}

// Gives the window its view, and starts the capture's timer with the first window.
bool open(void* context, PrStudioWindow* window) {
    View& v = viewOf(context);
    v.window = window;
    PrStudioWindowGpuViewDesc gpu{
        .render = render,
        .lost = [](void* lostContext, PrGpuDevice*) { unpresent(viewOf(lostContext)); },
        .context = &v,
    };
    v.gpu = prStudioWindowGpuViewCreate(window, &gpu);
    Minimal& m = *v.minimal;
    if (&v == &m.views[0] && !m.capture.isEmpty())
        prThreadStart(&m.waker, wakeForCapture, &m);
    return true;
}

void close(void* context, PrStudioWindow*, PrStatus) {
    View& v = viewOf(context);
    unpresent(v);
    prStudioWindowGpuViewDestroy(v.gpu);
}

} // namespace

int main(int argc, char** argv) {
    static Minimal m{.viewCount = 1};
    for (int i = 2; i + 1 < argc; i += 2) {
        PrStringView argument = argv[i];
        if (argument == "--capture")
            m.capture = argv[i + 1];
        else if (argument == "--windows" && argv[i + 1][0] >= '1' && argv[i + 1][0] < char('1' + kMaxWindows))
            m.viewCount = uint32_t(argv[i + 1][0] - '0');
    }
    for (View& v : m.views)
        v = View{.minimal = &m, .orbit = prCameraOrbitDefault()};
    PrTaskPool* pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 4);
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    m.images = images;
    PrModelFormatSet* formats = prModelFormatSetCreateDefault(compress);
    PrTextureFormatSet* textureFormats = prTextureFormatSetCreateDefault(compress, images, PrImageTextureColor_Stored);
    PrModelOptions options{.textures = textureFormats, .pool = pool};
    m.model = prModelOpenFile(argc > 1 ? argv[1] : "", formats, &options);
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrStudioWindowDesc window{
        .title = "Model",
        .extent = {960, 640},
        .open = open,
        .beginFrame = beginFrame,
        .build = build,
        .close = close,
        .context = &m.views[0],
    };
    m.window = &window;
    PrAppOptions app = prAppOptionsDefault();
    app.windowModel = PrAppWindowModel_Multiple;
    PrStudioAppDesc desc{
        .fonts = fonts,
        .options = &app,
        .pool = pool,
        .compress = compress,
        .images = images,
        .window = &window,
        .start = start,
        .event = appEvent,
        .context = &m,
    };
    PrStatus status = prStudioAppRun(&desc);
    if (m.views[0].window != nullptr && !m.capture.isEmpty())
        prThreadJoin(&m.waker);
    prModelDestroy(m.model);
    prFontSetDestroy(fonts);
    prTextureFormatSetDestroy(textureFormats);
    prModelFormatSetDestroy(formats);
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
    prTaskPoolDestroy(pool);
    return status == PrStatus_Ok ? 0 : 1;
}
