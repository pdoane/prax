// draw_features: the drawings of lib/draw's features and workloads, in a window.
//
// main() reads the arguments and runs the application. The application's start composes everything that the window
// uses, and its shutdown frees it, in reverse. Each frame records the drawing into a picture at the window's size and
// renders the picture with lib/draw's default renderer for the device and a presenter whose swap chain asks for HDR
// (pr/draw_display.h). If the swap chain holds more than 8-bit sRGB, as it does for a display that shows more, the
// picture renders into a texture of half floats, which the display shader then maps to the display. Otherwise it
// renders into the swap chain itself. Left and Right turn through the drawings, Space pauses the clock, and a caption
// under the drawing names it. The renderer draws bitmap and SVG glyphs with decoders of their own.
//
// `draw_features [word]` opens on the first drawing whose name contains the word.

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_select.h"
#include "pr/assert.h"
#include "pr/command.h"
#include "pr/compress_select.h"
#include "pr/draw_display.h"
#include "pr/draw_glyph_bitmap.h"
#include "pr/draw_glyph_svg.h"
#include "pr/draw_picture.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/file.h"
#include "pr/file_select.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/image_select.h"
#include "pr/net_select.h"
#include "pr/print.h"
#include "pr/resource_select.h"
#include "pr/status.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/texture_cache.h"

#include "examples/draw_features/drawing.h"
#include "examples/draw_features/features.h"
#include "examples/draw_features/limits.h"
#include "examples/draw_features/workloads.h"

namespace {

using namespace drawings;
using namespace pr;

// The height of the band under the drawing that holds its caption, in logical pixels.
constexpr float kCaptionHeight = 28;

// The drawings in a window, and the device that they render on.
struct Window {
    const char* PR_NULLABLE word = nullptr;     // a word of the name of the drawing to open on
    PrFileSystem* PR_NULLABLE files = nullptr;
    PrClock* PR_NULLABLE appClock = nullptr;
    PrResources* PR_NULLABLE resources = nullptr;
    Array<Drawing> drawings;
    uint32_t drawing = 0;
    double clock = 0;           // the drawing's time, in seconds, which stands while paused
    bool paused = false;
    PrDrawRecorder* recorder = nullptr;
    const PrDrawPicture* PR_NULLABLE picture = nullptr;  // the picture of the last frame, until it is done
    PrTextShaper* shaper = nullptr;

    PrApp* app = nullptr;
    PrCommandRegistry* commands = nullptr;
    PrNet* PR_NULLABLE net = nullptr;           // only while automation is asked for
    PrAppHost* host = nullptr;
    PrAppWindow* window = nullptr;
    PrGpuDevice* device = nullptr;
    PrDrawRenderer* renderer = nullptr;
    PrDrawDisplayPresenter* presenter = nullptr;

    // The codecs and the decoders of bitmap and SVG glyphs, which outlive every renderer created on a device.
    PrCompressCodecSet* compressCodec = nullptr;
    PrImageCodecSet* imageCodec = nullptr;
    PrDrawGlyphDecoderSet* glyphDecoders = nullptr;

    // The display shader, which the presenter maps the picture to the display with where the swap chain holds more than
    // 8-bit sRGB.
    PrDrawDisplay* display = nullptr;

    PrTaskPool* pool = nullptr;
    PrTextureCache* PR_NULLABLE textures = nullptr;  // on `device`
};

void announce(const Window& w) {
    print("{}: {}\n", w.drawings[w.drawing].name, w.drawings[w.drawing].description);
}

// Destroys the device and every object created on it.
void closeDevice(Window& w) {
    prDrawDisplayPresenterDestroy(w.presenter);
    prDrawDisplayDestroy(w.display);
    prDrawRendererDestroy(w.renderer);
    prDrawGlyphDecoderSetDestroy(w.glyphDecoders);
    w.glyphDecoders = nullptr;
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
            printError("draw_features: no GPU device to render with ({})\n",
                prStatusName(prGpuDeviceLostStatus(w.device)));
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
    // The window's images, and its glyphs' images, realize on its pool, in a cache on its device.
    PrTextureCacheDesc textures = prTextureCacheDescDefault(w.device);
    textures.tasks = w.pool;
    w.textures = prTextureCacheCreate(&textures);
    PrDrawGlyphDecoder* decoders[] = {
        prDrawGlyphSvgCreate(w.compressCodec, w.textures),
        prDrawGlyphBitmapCreate(w.imageCodec, w.textures),
    };
    w.glyphDecoders = prDrawGlyphDecoderSetCreate(decoders, 2);
    PrDrawRendererOptions options = prDrawRendererOptionsDefault();
    options.glyphDecoders = w.glyphDecoders;
    if (prDrawRendererCreateForDevice(w.device, &options, &w.renderer) == PrStatus_Ok) {
        w.display = prDrawDisplayCreate(w.device);
        PrDrawDisplayPresenterDesc desc{
            .renderer = w.renderer,
            .display = w.display,
            .surface = prAppWindowSurface(w.window),
            .swapChain = {.intent = PrGpuSwapChainIntent_Hdr},
        };
        if (prDrawDisplayPresenterCreate(&desc, &w.presenter) == PrStatus_Ok)
            return true;
    }
    printError("draw_features: the device cannot render to the window\n");
    closeDevice(w);
    prAppExit(w.app, 1);
    return false;
}

// Renders the picture over the drawing's canvas into the window at `extent` target pixels and presents it, and returns
// what presenting returns.
PrStatus render(Window& w, PrUVec2 extent, const PrAppDisplay& display) {
    PrDrawPlay play{.picture = w.picture};
    PrDrawDisplayPresentDesc present{
        .play = &play,
        .extent = extent,
        .clear = drawingCanvas(w.drawings[w.drawing]),
        .display = display.color,
    };
    PrStatus presented = prDrawDisplayPresenterPresent(w.presenter, &present);
    prTextureCacheTrim(w.textures);
    return presented;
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

    // The drawing draws in logical pixels above the caption, and the picture's transform takes them to the display's
    // target pixels. The caption is a label, which the drawing draws over what it drew. The last frame is done, so its
    // picture goes.
    prDrawPictureRelease(w.picture);
    double ratio = double(f->display.pixelRatio);
    prDrawRecorderBegin(w.recorder);
    prDrawPushTransform(w.recorder, PrDrawTransform{.affine = PrDAffine2{ratio, 0, 0, ratio, 0, 0}});
    const Drawing& drawing = w.drawings[w.drawing];
    String caption = format("{} of {}: {}{}. Left and Right turn, Space pauses.", w.drawing + 1, w.drawings.count(),
        drawing.name, w.paused ? ", paused" : "");
    label(caption, PrVec2{12, f->extent.y - 10}, 13, kInk);
    drawDrawing(drawing, w.recorder, w.shaper, nullptr, f->display, w.textures, f->extent.x,
        f->extent.y - kCaptionHeight, w.clock);
    prDrawPop(w.recorder);
    w.picture = prDrawRecorderFinish(w.recorder);

    PrUVec2 extent = prAppFrameTargetExtent(f);
    PrStatus presented = extent.x != 0 && extent.y != 0 ? render(w, extent, f->display) : PrStatus_Ok;
    // A frame whose pipelines compile shows the frame before.
    return PrAppOutput{.wantsFrame = true, .settling = presented == PrStatus_Pending};
}

void event(void* context, PrAppWindow*, const PrAppEvent* e) {
    Window& w = *static_cast<Window*>(context);
    if (e->kind == PrAppEventKind_CloseRequested) {
        prAppStop(w.app);
        return;
    }
    if (e->kind != PrAppEventKind_KeyDown)
        return;
    uint32_t count = w.drawings.count();
    if (e->keyboard.key == PrAppKey_Right || e->keyboard.key == PrAppKey_Left) {
        w.drawing = (w.drawing + (e->keyboard.key == PrAppKey_Right ? 1 : count - 1)) % count;
        announce(w);
    } else if (e->keyboard.key == ' ') {
        w.paused = !w.paused;
    } else if (e->keyboard.key == PrAppKey_Escape) {
        prAppStop(w.app);
    }
}

// Captures the window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    Window& w = *static_cast<Window*>(context);
    if (w.presenter != nullptr)
        prDrawDisplayPresenterRequestCapture(w.presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

// Composes the window: the files and resources that the drawings read fonts from, the host, the pool, the codecs, the
// drawings, the shaper and the recorder. The device is created on the pool while the drawings load and the window
// opens. The window renders once the device is ready, and its close stops the application.
bool start(void* context, PrApp* app) {
    Window& w = *static_cast<Window*>(context);
    w.app = app;
    w.files = prFileSystemCreate(PrFileBackend_Default);
    w.appClock = prAppClock(app);
    w.resources = prResourcesCreate(PrResourceBackend_Default);
    if (w.files == nullptr || w.resources == nullptr) {
        printError("draw_features: the build has no file system, or the program has no resources\n");
        prAppExit(app, 1);
        return false;
    }
    w.compressCodec = prCompressCodecSetCreateDefault();
    w.commands = prCommandRegistryCreate();
    w.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default, w.appClock) : nullptr;
    PrAppHostDesc host{
        .app = app,
        .clock = w.appClock,
        .name = "draw_features",
        .commands = w.commands,
        .net = w.net,
        .files = w.files,
        .compress = w.compressCodec,
    };
    w.host = prAppHostCreate(&host);
    setDrawingFiles(w.files, w.resources);
    w.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    w.imageCodec = prImageCodecSetCreateDefault(w.compressCodec);
    requestDevice(w);
    w.drawings.append(allFeatures().span());
    w.drawings.append(workloadDrawings().span());
    w.drawings.append(limitDrawings().span());
    for (uint32_t i = 0; w.word != nullptr && i < w.drawings.count(); ++i) {
        if (prStringContains(w.drawings[i].name, w.word)) {
            w.drawing = i;
            break;
        }
    }
    w.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    w.recorder = prDrawRecorderCreate();

    PrAppWindowDesc desc{
        .title = "Prax Draw Features",
        .extent = {1100, 828},
        .handler = {.context = &w, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &w.window) != PrStatus_Ok) {
        printError("draw_features: the window could not be created\n");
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
    prTextShaperDestroy(w.shaper);
    releaseDrawings();
    prImageCodecSetDestroy(w.imageCodec);
    prTaskPoolDestroy(w.pool);
    prAppHostDestroy(w.host);
    prNetDestroy(w.net);
    prCommandRegistryDestroy(w.commands);
    prCompressCodecSetDestroy(w.compressCodec);
    prResourcesDestroy(w.resources);
    prFileSystemDestroy(w.files);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    static Window w;
    w.word = argc > 1 ? argv[1] : nullptr;
    PrApp* app = prAppCreate(PrAppBackend_Default, nullptr);
    return prAppRun(app, {.context = &w, .start = start, .event = appEvent, .shutdown = shutdown});
}
