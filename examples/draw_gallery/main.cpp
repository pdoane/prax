// The draw gallery: animated scenes drawn with lib/draw alone, in a window.
//
// main() reads the arguments and runs the application. The application's start composes everything that the gallery
// uses, and its shutdown frees it, in reverse. Each frame records the scene into a picture at the window's size, and
// renders the picture into the window's swap chain, which is made for HDR, with lib/draw's default renderer for the
// device. If the swap chain holds more than 8-bit sRGB, as it does for a display that shows more, the picture renders
// into a texture of half floats, and the display shader then maps that texture to the display (pr/draw_display.h).
// Otherwise the picture renders into the swap chain itself. Left and Right step through the scenes, and Space pauses
// the clock, as the caption under each scene says. The scenes follow the pointer and respond to a held primary button.
//
// Every few seconds, the gallery prints the device and the renderer that it draws with, and the time that a frame takes
// on the CPU, from recording the picture to submitting it, and on the GPU where the device measures it.
//
// Usage: draw [--scene NUMBER]. NUMBER is the scene shown first, counted from 1. On the web, the page's query passes
// the arguments. The environment chooses the device, as PR_BACKEND_GPU names it, and the device its renderer.

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_select.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/command.h"
#include "pr/compress_select.h"
#include "pr/draw_display.h"
#include "pr/draw_picture.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/file.h"
#include "pr/file_select.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/integer.h"
#include "pr/net_select.h"
#include "pr/print.h"
#include "pr/resource_select.h"
#include "pr/status.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/texture_cache.h"
#include "pr/time.h"

#include "examples/draw_gallery/scenes.h"

namespace {

using namespace pr;
using namespace scenes;

// The scenes in a window, and the device that they render on.
struct Window {
    uint32_t first = 1;         // the scene that --scene asked for, counted from 1
    PrFileSystem* PR_NULLABLE files = nullptr;
    PrClock* PR_NULLABLE appClock = nullptr;
    PrResources* PR_NULLABLE resources = nullptr;
    const Scene* scenes = nullptr;
    uint32_t sceneCount = 0;
    uint32_t scene = 0;
    double clock = 0;           // the scene's time, in seconds, which stands while paused
    PrVec2 pointer{};           // where the pointer last moved, in logical pixels
    bool pointed = false;       // the pointer has moved over the window
    bool held = false;          // the primary button is held
    float hold = 0;             // eases toward 1 while the button is held, and toward 0 after
    bool paused = false;
    PrDrawRecorder* recorder = nullptr;
    const PrDrawPicture* PR_NULLABLE picture = nullptr;  // the picture of the last frame, until it is done

    PrApp* app = nullptr;
    PrCommandRegistry* commands = nullptr;
    PrNet* PR_NULLABLE net = nullptr;       // only while automation is asked for
    PrCompressCodecSet* compress = nullptr;
    PrAppHost* host = nullptr;
    PrTextShaper* shaper = nullptr;
    PrAppWindow* window = nullptr;
    PrGpuDevice* device = nullptr;
    PrDrawRenderer* renderer = nullptr;
    PrDrawDisplayPresenter* presenter = nullptr;

    // The display shader, which the presenter maps the picture to the display with where the swap chain holds more than
    // 8-bit sRGB.
    PrDrawDisplay* display = nullptr;

    PrTaskPool* pool = nullptr;
    PrTextureCache* PR_NULLABLE textures = nullptr;  // on `device`

    // The frames since the last report, and their time on the CPU. The device's thread adds each frame's time on the
    // GPU once its work is done.
    PrClockTime reported{};     // the frame time of the last report, or of the first frame before one
    uint32_t frames = 0;
    double cpuMilliseconds = 0;
    Atomic<uint64_t> gpuNanoseconds;    // starts zero, as the window is static
    Atomic<uint32_t> gpuFrames;
};

// The seconds between reports of the frames' times.
constexpr double kReportMilliseconds = 2000;

void announce(const Window& w) {
    print("{}: {}\n", w.scenes[w.scene].name, w.scenes[w.scene].description);
}

// Destroys the device and every object created on it.
void closeDevice(Window& w) {
    prDrawDisplayPresenterDestroy(w.presenter);
    prDrawDisplayDestroy(w.display);
    prDrawRendererDestroy(w.renderer);
    // The scenes draw from the cache, which is destroyed with the device.
    scenesSetTextures(nullptr);
    prTextureCacheDestroy(w.textures);
    w.textures = nullptr;
    prGpuDeviceDestroy(w.device);
    w.presenter = nullptr;
    w.display = nullptr;
    w.renderer = nullptr;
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
// the device is ready, creates the renderer and a presenter for HDR. A device whose creation failed, or that cannot
// render to the window, stops the application.
bool openDevice(Window& w) {
    if (w.device != nullptr && prGpuDeviceIsLost(w.device)) {
        if (w.presenter == nullptr) {
            printError("draw: no GPU device to render with ({})\n", prStatusName(prGpuDeviceLostStatus(w.device)));
            prAppExit(w.app, 1);
            return false;
        }
        closeDevice(w);
    }
    requestDevice(w);
    if (w.device == nullptr || !prGpuDeviceIsReady(w.device) || prGpuDeviceIsLost(w.device))
        return false;
    if (w.presenter != nullptr)
        return true;
    // The window's images realize on its pool, in a cache on its device.
    PrTextureCacheDesc textures = prTextureCacheDescDefault(w.device);
    textures.tasks = w.pool;
    w.textures = prTextureCacheCreate(&textures);
    scenesSetTextures(w.textures);
    PrDrawRendererOptions options = prDrawRendererOptionsDefault();
    bool created = prDrawRendererCreateForDevice(w.device, &options, &w.renderer) == PrStatus_Ok;
    if (created) {
        w.display = prDrawDisplayCreate(w.device);
        PrDrawDisplayPresenterDesc desc{
            .renderer = w.renderer,
            .display = w.display,
            .surface = prAppWindowSurface(w.window),
            .swapChain = {.intent = PrGpuSwapChainIntent_Hdr},
        };
        created = prDrawDisplayPresenterCreate(&desc, &w.presenter) == PrStatus_Ok;
    }
    if (!created) {
        printError("draw: the device cannot render to the window\n");
        closeDevice(w);
        prAppExit(w.app, 1);
        return false;
    }
    PrGpuDeviceInfo info = prGpuDeviceInfo(w.device);
    print("draw: rendering with {} on {} ({})\n", prDrawRendererName(w.renderer), info.backend, info.adapter);
    return true;
}

// Adds a frame's time on the GPU to the window's.
void frameDone(void* PR_NULLABLE context, PrGpuOutcome, double seconds) {
    Window& w = *static_cast<Window*>(context);
    w.gpuNanoseconds.fetchAdd(uint64_t(seconds * 1e9));
    w.gpuFrames.fetchAdd(1);
}

// Prints the frames' average times since the last report, every kReportMilliseconds. A device without timestamps
// reports no time on the GPU.
void report(Window& w, PrClockTime time) {
    if (prClockTimeIsNone(w.reported))
        w.reported = time;
    if (time - w.reported < kReportMilliseconds || w.frames == 0)
        return;
    uint64_t gpuNanoseconds = w.gpuNanoseconds.exchange(0);
    uint32_t gpuFrames = w.gpuFrames.exchange(0);
    PrGpuDeviceInfo info = prGpuDeviceInfo(w.device);
    PrStringView renderer = prDrawRendererName(w.renderer);
    double cpu = w.cpuMilliseconds / w.frames;
    if ((info.features & PrGpuFeatureFlag_Timestamps) != 0 && gpuFrames != 0) {
        double gpu = double(gpuNanoseconds) / 1e6 / gpuFrames;
        print("draw: {} on {}: cpu {:.2f} ms, gpu {:.2f} ms a frame\n", renderer, info.backend, cpu, gpu);
    } else {
        print("draw: {} on {}: cpu {:.2f} ms a frame\n", renderer, info.backend, cpu);
    }
    w.reported = time;
    w.frames = 0;
    w.cpuMilliseconds = 0;
}

// Renders the picture into the window at `extent` target pixels and presents it, and returns what presenting returns.
PrStatus render(Window& w, PrUVec2 extent, const PrAppDisplay& display) {
    PrDrawPlay play{.picture = w.picture};
    PrDrawDisplayPresentDesc present{
        .play = &play,
        .extent = extent,
        .clear = PR_COLOR16(0, 0, 0, 1),
        .display = display.color,
        .done = frameDone,
        .doneContext = &w,
    };
    PrStatus presented = prDrawDisplayPresenterPresent(w.presenter, &present);
    prTextureCacheTrim(w.textures);
    return presented;
}

// Captures the window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    Window& w = *static_cast<Window*>(context);
    if (w.presenter != nullptr)
        prDrawDisplayPresenterRequestCapture(w.presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

bool open(void*, PrAppWindow*, const PrAppFrame*) {
    return true;
}

PrAppOutput frame(void* context, PrAppWindow*, const PrAppFrame* f) {
    Window& w = *static_cast<Window*>(context);
    // Frames continue while the device is being created.
    if (!openDevice(w))
        return PrAppOutput{.wantsFrame = creatingDevice(w)};
    prDrawDisplayPresenterWait(w.presenter);
    if (!w.paused)
        w.clock += f->delta / 1000;
    // The hold eases in a tenth of a second or so.
    float ease = 1 - prF32Exp(-float(f->delta) * 0.018f);
    w.hold += ((w.held ? 1.0f : 0.0f) - w.hold) * ease;

    // The scene draws in logical pixels, and the picture's transform takes them to the display's target pixels. The
    // last frame is done, so its picture goes.
    PrClockTime began = prClockNow(w.appClock);
    prDrawPictureRelease(w.picture);
    double ratio = double(f->display.pixelRatio);
    prDrawRecorderBegin(w.recorder);
    prDrawPushTransform(w.recorder, PrDrawTransform{.affine = PrDAffine2{ratio, 0, 0, ratio, 0, 0}});
    bool over =
        w.pointed && w.pointer.x >= 0 && w.pointer.y >= 0 && w.pointer.x < f->extent.x && w.pointer.y < f->extent.y;
    SceneInput input{.pointer = w.pointer, .over = over, .hold = w.hold};
    w.scenes[w.scene].draw(w.recorder, f->extent.x, f->extent.y, w.clock, input);
    drawCaption(w.recorder, f->extent.x, f->extent.y, w.scene, w.paused);
    prDrawPop(w.recorder);
    w.picture = prDrawRecorderFinish(w.recorder);

    PrUVec2 extent = prAppFrameTargetExtent(f);
    PrStatus presented = extent.x != 0 && extent.y != 0 ? render(w, extent, f->display) : PrStatus_Ok;
    w.cpuMilliseconds += prClockNow(w.appClock) - began;
    ++w.frames;
    report(w, f->time);
    // A frame whose pipelines compile shows the frame before.
    return PrAppOutput{.wantsFrame = true, .settling = presented == PrStatus_Pending};
}

void event(void* context, PrAppWindow*, const PrAppEvent* e) {
    Window& w = *static_cast<Window*>(context);
    if (e->kind == PrAppEventKind_CloseRequested) {
        prAppStop(w.app);
        return;
    }
    if (e->kind == PrAppEventKind_PointerMove || e->kind == PrAppEventKind_PointerDown ||
            e->kind == PrAppEventKind_PointerUp) {
        w.pointer = e->pointer.position;
        w.pointed = true;
        if (e->pointer.button == 0 && e->kind != PrAppEventKind_PointerMove)
            w.held = e->kind == PrAppEventKind_PointerDown;
        return;
    }
    if (e->kind != PrAppEventKind_KeyDown)
        return;
    if (e->keyboard.key == PrAppKey_Right || e->keyboard.key == PrAppKey_Left) {
        w.scene = (w.scene + (e->keyboard.key == PrAppKey_Right ? 1 : w.sceneCount - 1)) % w.sceneCount;
        announce(w);
    } else if (e->keyboard.key == ' ') {
        w.paused = !w.paused;
    } else if (e->keyboard.key == PrAppKey_Escape) {
        prAppStop(w.app);
    }
}

// Composes the gallery and opens its window. The device is created on the pool while the fonts load and the window
// opens. The window renders once the device is ready, and its close stops the application.
bool start(void* context, PrApp* app) {
    Window& w = *static_cast<Window*>(context);
    w.app = app;
    // The scenes' fonts are among the program's resources, and the host records automation in the files.
    w.files = prFileSystemCreate(PrFileBackend_Default);
    w.appClock = prAppClock(app);
    w.resources = prResourcesCreate(PrResourceBackend_Default);
    if (w.files == nullptr || w.resources == nullptr) {
        printError("draw: the build has no file system, or the program has no resources\n");
        prAppExit(app, 1);
        return false;
    }
    w.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    requestDevice(w);
    w.commands = prCommandRegistryCreate();
    w.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default, w.appClock) : nullptr;
    w.compress = prCompressCodecSetCreateDefault();
    PrAppHostDesc host{
        .app = app,
        .clock = w.appClock,
        .name = "draw_gallery",
        .commands = w.commands,
        .net = w.net,
        .files = w.files,
        .compress = w.compress,
    };
    w.host = prAppHostCreate(&host);
    w.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    scenesOpen(w.shaper, w.resources);
    w.scenes = allScenes(&w.sceneCount);
    w.scene = w.first >= 1 && w.first <= w.sceneCount ? w.first - 1 : 0;
    w.recorder = prDrawRecorderCreate();

    PrAppWindowDesc desc{
        .title = "Prax Draw",
        .extent = {960, 720},
        .handler = {.context = &w, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &w.window) != PrStatus_Ok) {
        printError("draw: the window could not be created\n");
        prAppExit(app, 1);
        return false;
    }
    prAppWindowSetCapture(w.window, capture, &w);
    announce(w);
    return true;
}

void appEvent(void* context, PrApp*, const PrAppEvent* e) {
    prAppHostEvent(static_cast<Window*>(context)->host, e);
}

// Frees what start composed, in reverse, whether or not it finished.
void shutdown(void* context, PrApp*) {
    Window& w = *static_cast<Window*>(context);
    prDrawPictureRelease(w.picture);
    closeDevice(w);
    prAppWindowDestroy(w.window);
    prDrawRecorderDestroy(w.recorder);
    if (w.shaper != nullptr)
        scenesClose();
    prTextShaperDestroy(w.shaper);
    prAppHostDestroy(w.host);
    prCompressCodecSetDestroy(w.compress);
    prNetDestroy(w.net);
    prCommandRegistryDestroy(w.commands);
    prTaskPoolDestroy(w.pool);
    prResourcesDestroy(w.resources);
    prFileSystemDestroy(w.files);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    static Window w;
    for (int i = 1; i < argc; ++i) {
        PrStringView argument = argv[i];
        if (argument == "--scene" && i + 1 < argc) {
            PrStringView number = argv[++i];
            uint64_t parsed = 0;
            w.first = prU64Parse(number.data, number.size, &parsed, 10) && parsed <= UINT32_MAX ? uint32_t(parsed) : 0;
        } else {
            printError("usage: draw [--scene NUMBER]\n");
            return 2;
        }
    }
    PrApp* app = prAppCreate(PrAppBackend_Default, nullptr);
    return prAppRun(app, {.context = &w, .start = start, .event = appEvent, .shutdown = shutdown});
}
