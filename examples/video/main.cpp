// The video example: a video played with lib/media and drawn with lib/draw, in a window.
//
// main() is the composition root. The video is a texture source whose picture changes (prMediaVideoSource), which a
// texture cache plays on the example's timeline (prTextureCachePlay). Each frame shows the picture of the timeline's
// time: on Metal a texture of Y'CbCr over a CVPixelBuffer's IOSurface without a copy, which the renderer converts as it
// draws, and on a web page's Canvas 2D device a VideoFrame drawn into a canvas. The draw list draws it, fitted to the
// window, with rounded corners and a shadow, and the video's progress bar below it. Space pauses the timeline, and
// Escape quits.
//
// T shows the video as the fill of text instead. A frame's picture is a source that a brush paints with, and a brush
// fills glyphs as it fills any shape, so the letters are windows onto the video.
//
// Usage: video [FILE]. FILE is the video to play. Without it, the example plays its own video, the resource cat.mp4
// (./dev.sh fetch videos). On the web, the page's query passes the arguments. PR_BACKEND_RENDERER chooses the renderer.
//
// P shows the same video a few seconds behind in a corner, on a timeline of its own. The video decodes each timeline on
// a decoder of its own, so the two play at once without moving each other.

#include "pr/app.h"
#include "pr/app_select.h"
#include "pr/array.h"
#include "pr/atomic.h"
#include "pr/blob_ref.h"
#include "pr/draw_display.h"
#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/file.h"
#include "pr/float.h"
#include "pr/font.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/media.h"
#include "pr/media_select.h"
#include "pr/media_video.h"
#include "pr/print.h"
#include "pr/resource.h"
#include "pr/status.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/texture.h"
#include "pr/texture_cache.h"

namespace {

using namespace pr;

// The window, the device that it renders on, and the video that it plays.
struct Window {
    PrApp* app = nullptr;
    Atomic<PrApp*> wakes;           // the application, for the thread that creates the device
    PrAppWindow* window = nullptr;
    PrTaskPool* pool = nullptr;
    PrGpuDevice* device = nullptr;
    PrDrawRenderer* renderer = nullptr;
    PrDrawDisplay* display = nullptr;
    PrDrawPresenter* presenter = nullptr;
    PrTextureCache* textures = nullptr;     // on `device` while it exists
    PrDrawList* list = nullptr;
    bool failed = false;            // true if the run stopped on a failure

    PrMediaCodec* codec = nullptr;
    PrBlob* resource = nullptr;     // that the video plays
    PrMediaInfo info{};
    PrMediaVideo* video = nullptr;  // on `device` while it exists

    // The timeline that the video plays on, from the first frame's time, and whether it is paused. The picture in
    // picture plays on a timeline of its own, `kBehind` seconds behind, while `inset` is set.
    PrTextureTimeline timeline{};
    PrTextureTimeline behind{};
    bool paused = false;
    bool inset = false;
    bool reported = false;          // true once the example has printed the form of the frames

    // The text that the video fills while `lettered` is set, and what shapes it: a heavy font, the shaper and its
    // glyphs.
    bool lettered = false;
    const PrFont* font = nullptr;
    PrTextShaper* shaper = nullptr;
    PrTextGlyphBuffer* glyphs = nullptr;
};

// The text that the video fills.
constexpr PrStringView kLetters = "PRAX";

// Destroys the device and every object created on it.
void closeDevice(Window& w) {
    // The list holds the picture that it drew, so it is emptied before the cache leaves the device.
    if (w.list != nullptr)
        prDrawListClear(w.list);
    if (w.textures != nullptr)
        prTextureCacheSetDevice(w.textures, nullptr);
    prMediaVideoDestroy(w.video);
    w.video = nullptr;
    prDrawPresenterDestroy(w.presenter);
    prDrawDisplayDestroy(w.display);
    prDrawRendererDestroy(w.renderer);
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
    // The window draws nothing until the device is ready, and asks for no frame. The end of the creation wakes the
    // application, which asks the window for a frame.
    options.ready = [](void* PR_NULLABLE context, PrGpuDevice*) {
        // A creation that ends before the application starts needs no wake: the window's first frame finds the device.
        if (PrApp* app = static_cast<Window*>(context)->wakes.load())
            prAppWake(app);
    };
    options.readyContext = &w;
    w.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
}

// Prints `message` and stops the application with a failure.
void fail(Window& w, PrStringView message) {
    printError("video: {}\n", message);
    w.failed = true;
    prAppStop(w.app);
}

// Returns true if the window can render. Frees a lost device with everything created on it, and creates another. Once
// the device is ready, creates the renderer and a presenter for HDR. A device whose creation failed, or that cannot
// render to the window, stops the application.
bool openDevice(Window& w) {
    if (w.device != nullptr && prGpuDeviceIsLost(w.device)) {
        if (w.presenter == nullptr) {
            printError("video: no GPU device to render with ({})\n", prStatusName(prGpuDeviceLostStatus(w.device)));
            w.failed = true;
            prAppStop(w.app);
            return false;
        }
        closeDevice(w);
    }
    requestDevice(w);
    if (w.device == nullptr || !prGpuDeviceIsReady(w.device) || prGpuDeviceIsLost(w.device))
        return false;
    if (w.presenter != nullptr)
        return true;
    bool created = prDrawRendererCreate(PrDrawRendererBackend_Default, w.device, nullptr, &w.renderer) == PrStatus_Ok;
    if (created) {
        w.display = prDrawDisplayCreate(w.device);
        PrDrawPresenterDesc desc{
            .renderer = w.renderer,
            .display = w.display,
            .surface = prAppWindowSurface(w.window),
            .swapChain = {.intent = PrGpuSwapChainIntent_Hdr},
        };
        created = prDrawPresenterCreate(&desc, &w.presenter) == PrStatus_Ok;
    }
    if (!created) {
        closeDevice(w);
        fail(w, "the device cannot render to the window");
        return false;
    }
    prTextureCacheSetDevice(w.textures, w.device);
    // The video decodes on the device that draws it.
    w.video = prMediaVideoCreate(w.codec, w.resource, &w.info, w.device);
    if (w.video == nullptr) {
        closeDevice(w);
        fail(w, "the codec decodes no frames of the video");
        return false;
    }
    print("video: rendering with {} on {}, decoding with {}\n", prDrawRendererName(w.renderer),
        prGpuDeviceInfo(w.device).backend, prMediaVideoDecoder(w.video));
    return true;
}

// How far behind the main picture the picture in picture plays, in seconds.
constexpr double kBehind = 3;

// Returns the video's extent as it displays.
PrUVec2 shownExtent(const Window& w) {
    return prTextureDescDisplayedExtent(prTextureSourceDesc(prMediaVideoSource(w.video)));
}

// Returns a brush that draws the video's picture, `source`, upright over `area`.
PrDrawBrush uprightBrush(const Window& w, PrDrawSource source, PrRect area) {
    const PrTextureDesc& desc = *prTextureSourceDesc(prMediaVideoSource(w.video));
    PrDrawBrush brush = prDrawBrushImage(source, area, PrDrawSampling_Linear);
    prDrawBrushImageUpright(&brush, desc.orientation, PrRect{0, 0, float(desc.extent.x), float(desc.extent.y)});
    return brush;
}

// Writes to `*out` the source of the video's picture at the time of `timeline`, as it displays, and returns true, or
// returns false while the cache has none.
bool showFrame(Window& w, const PrTextureTimeline& timeline, PrDrawSource* out) {
    if (w.video == nullptr)
        return false;
    const PrTextureSource* video = prMediaVideoSource(w.video);
    // The texture follows the timeline's picture. The cache holds it until the list that records the source does.
    const PrTexture* texture = nullptr;
    PrTextureCacheState state = prTextureCachePlay(w.textures, video, prTextureCacheAskEncoded(0), &timeline, &texture);
    prTextureRelease(texture);
    if (state != PrTextureCacheState_Ready && state != PrTextureCacheState_Partial)
        return false;
    PrUVec2 shown = shownExtent(w);
    *out = prDrawSourceTexture(texture, PrRect{0, 0, float(shown.x), float(shown.y)},
        prTextureSourceDesc(video)->orientation);
    if (!w.reported && state == PrTextureCacheState_Ready) {
        PrTextureView view{};
        prTextureView(texture, &view);
        const char* form = view.ycbcr.bitDepth != 0 ? "Y'CbCr" : "RGB";
        print("video: {} shows each frame as {}\n", prGpuDeviceInfo(w.device).backend, form);
        w.reported = true;
    }
    return true;
}

// Records the text with the video as its fill. The text is as wide as the window allows, and the video covers the
// text's box, cropped to the box's shape, so that the letters show the middle of the picture.
void recordLetters(Window& w, PrDrawSource source, float width, float height) {
    PrDrawList* list = w.list;
    if (w.font == nullptr)
        return;
    // The text is shaped at a size of 100 to learn its width, and again at the size that fits.
    PrTextRun run{};
    run.font = w.font;
    run.text = kLetters;
    run.pixelsPerEm = 100;
    if (prTextShaperShape(w.shaper, &run, w.glyphs) != PrStatus_Ok)
        return;
    Array<PrFontGlyph> glyphs;
    glyphs.resize(prTextGlyphBufferGlyphCount(w.glyphs));
    float advance = prTextGlyphBufferPlace(w.glyphs, 100, PrVec2{0, 0}, glyphs.data(), nullptr).x;
    if (!(advance > 0))
        return;
    float size = 100 * (width - 96) / advance;
    run.pixelsPerEm = size;
    if (!(size > 0) || prTextShaperShape(w.shaper, &run, w.glyphs) != PrStatus_Ok)
        return;
    // The capitals stand on the baseline and reach about seven tenths of the size above it.
    float capHeight = size * 0.72f;
    PrVec2 origin{48, (height + capHeight) / 2};
    prTextGlyphBufferPlace(w.glyphs, size, origin, glyphs.data(), nullptr);
    PrRect box{origin.x, origin.y - capHeight, width - 48, origin.y};
    // The picture covers the box and keeps its shape.
    PrUVec2 extent = shownExtent(w);
    float scale = prF32Max((box.right - box.left) / float(extent.x), (box.bottom - box.top) / float(extent.y));
    PrVec2 middle{(box.left + box.right) / 2, (box.top + box.bottom) / 2};
    PrRect area{
        middle.x - float(extent.x) * scale / 2, middle.y - float(extent.y) * scale / 2,
        middle.x + float(extent.x) * scale / 2, middle.y + float(extent.y) * scale / 2,
    };
    PrDrawBrush brush = uprightBrush(w, source, area);
    PrFontGlyphRun drawn{};
    drawn.font = w.font;
    drawn.size = size;
    drawn.glyphs = glyphs.data();
    drawn.glyphCount = glyphs.count();
    prDrawListGlyphs(list, &drawn, PrVec2{}, {.brush = &brush});
}

// Records the frame: the video fitted to the window over its shadow, under rounded corners, and its progress beneath.
void record(Window& w, float width, float height, double seconds) {
    PrDrawList* list = w.list;
    prDrawListRect(list, PrRect{0, 0, width, height}, {.color = PrColor{0.09f, 0.08f, 0.1f, 1}});
    PrDrawSource source{};
    if (!showFrame(w, w.timeline, &source))
        return;
    if (w.lettered) {
        recordLetters(w, source, width, height);
        return;
    }
    PrUVec2 extent = shownExtent(w);
    float margin = 32;
    float bar = 24;
    float scale = prF32Min((width - 2 * margin) / float(extent.x), (height - 2 * margin - bar) / float(extent.y));
    if (!(scale > 0))
        return;
    float shownWidth = float(extent.x) * scale;
    float shownHeight = float(extent.y) * scale;
    float left = (width - shownWidth) / 2;
    float top = (height - bar - shownHeight) / 2;
    PrRect area{left, top, left + shownWidth, top + shownHeight};
    PrCornerRect shape = prCornerRectRound(area, 18);

    PrDrawShadow shadow{.shape = shape, .offset = PrVec2{0, 10}, .sigma = 16};
    prDrawListDropShadow(list, &shadow, {.color = PrColor{0, 0, 0, 0.6f}});
    PrDrawBrush brush = uprightBrush(w, source, area);
    prDrawListCornerRect(list, shape, {.brush = &brush});

    // The picture in picture, a quarter of the size, in the bottom right corner of the video.
    PrDrawSource earlier{};
    if (w.inset && showFrame(w, w.behind, &earlier)) {
        PrRect corner{
            area.right - shownWidth / 4 - 12, area.bottom - shownHeight / 4 - 12, area.right - 12, area.bottom - 12,
        };
        PrCornerRect insetShape = prCornerRectRound(corner, 8);
        PrDrawShadow insetShadow{.shape = insetShape, .offset = PrVec2{0, 4}, .sigma = 8};
        prDrawListDropShadow(list, &insetShadow, {.color = PrColor{0, 0, 0, 0.6f}});
        PrDrawBrush insetBrush = uprightBrush(w, earlier, corner);
        prDrawListCornerRect(list, insetShape, {.brush = &insetBrush});
    }

    // The progress through the video, beneath it.
    float trackTop = area.bottom + bar - 8;
    PrRect track{left, trackTop, area.right, trackTop + 4};
    prDrawListCornerRect(list, prCornerRectRound(track, 2), {.color = PrColor{1, 1, 1, 0.18f}});
    double duration = w.info.duration;
    if (prF64IsFinite(duration) && duration > 0) {
        float done = float(prF64Min(prF64Max(seconds / duration, 0), 1));
        PrRect fill{left, trackTop, left + shownWidth * done, trackTop + 4};
        prDrawListCornerRect(list, prCornerRectRound(fill, 2), {.color = PrColor{0.98f, 0.62f, 0.27f, 1}});
    }
}

// Renders the list into the window at `extent` target pixels, cleared to black, and presents it.
void render(Window& w, PrUVec2 extent, const PrAppDisplay& display) {
    PrDrawPresentDesc present{
        .list = w.list,
        .extent = extent,
        .clear = PR_COLOR16(0, 0, 0, 1),
        .display = display.color,
    };
    prDrawPresenterPresent(w.presenter, &present);
}

bool open(void*, PrAppWindow*, const PrAppFrame*) {
    return true;
}

PrAppOutput frame(void* context, PrAppWindow*, const PrAppFrame* f) {
    Window& w = *static_cast<Window*>(context);
    if (!openDevice(w))
        return PrAppOutput{};
    prDrawPresenterWait(w.presenter);
    prTextureCacheSetTime(w.textures, f->time);
    if (w.timeline.id == 0)
        w.timeline = prTextureTimelineCreate(f->time);
    // The video loops: the timeline goes back to the start once it passes the end.
    double seconds = prTextureTimelineAt(&w.timeline, f->time);
    if (prF64IsFinite(w.info.duration) && w.info.duration > 0 && seconds >= w.info.duration) {
        seconds = prF64FloorMod(seconds, w.info.duration);
        prTextureTimelineSeek(&w.timeline, f->time, seconds);
    }
    // The picture in picture follows the main timeline, `kBehind` seconds behind, wrapping as it does.
    if (w.behind.id == 0)
        w.behind = prTextureTimelineCreate(f->time);
    double behind = seconds - kBehind;
    if (prF64IsFinite(w.info.duration) && w.info.duration > 0)
        behind = prF64FloorMod(behind, w.info.duration);
    prTextureTimelineSeek(&w.behind, f->time, behind > 0 ? behind : 0);
    prTextureTimelineSetRate(&w.behind, f->time, w.timeline.rate);
    prDrawListClear(w.list);

    // The list is in logical pixels, and its transform takes them to the display's target pixels.
    float ratio = f->display.pixelRatio;
    prDrawListPushTransformAffine2(w.list, prAffine2Scale(PrVec2{ratio, ratio}));
    record(w, f->extent.x, f->extent.y, seconds);
    prDrawListPopTransform(w.list);
    PrUVec2 extent = prAppFrameTargetExtent(f);
    if (extent.x != 0 && extent.y != 0)
        render(w, extent, f->display);
    prTextureCacheTrim(w.textures);
    return PrAppOutput{.wantsFrame = true};
}

void event(void* context, PrAppWindow*, const PrAppEvent* e) {
    Window& w = *static_cast<Window*>(context);
    if (e->kind == PrAppEventKind_CloseRequested) {
        prAppStop(w.app);
        return;
    }
    if (e->kind != PrAppEventKind_KeyDown)
        return;
    if (e->keyboard.key == ' ') {
        // The timeline stops, or goes on, where it was at the last frame.
        w.paused = !w.paused;
        prTextureTimelineSetRate(&w.timeline, prTextureCacheTime(w.textures), w.paused ? 0 : 1);
    }
    else if (e->keyboard.key == 'p' || e->keyboard.key == 'P')
        w.inset = !w.inset;
    else if (e->keyboard.key == 't' || e->keyboard.key == 'T')
        w.lettered = !w.lettered;
    else if (e->keyboard.key == PrAppKey_Escape)
        prAppStop(w.app);
}

// Opens the window. The window renders once the device is ready, and its close stops the application.
bool start(void* context, PrApp* app) {
    Window& w = *static_cast<Window*>(context);
    w.app = app;
    w.wakes.store(app);
    PrAppWindowDesc desc{
        .title = "Prax Video",
        .extent = {960, 720},
        .handler = {.context = &w, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &w.window) != PrStatus_Ok) {
        printError("video: the window could not be created\n");
        w.failed = true;
        return false;
    }
    return true;
}

// A wake asks the window for a frame, which takes up the device that became ready.
void appEvent(void* context, PrApp*, const PrAppEvent* e) {
    Window& w = *static_cast<Window*>(context);
    if (e->kind == PrAppEventKind_Wake && w.window != nullptr)
        prAppWindowRequestFrame(w.window);
}

void shutdown(void* context, PrApp*) {
    Window& w = *static_cast<Window*>(context);
    // The list and the cache hold the video's pictures, which are on the device, so they go before it.
    prDrawListRelease(w.list);
    w.list = nullptr;
    prTextureCacheDestroy(w.textures);
    w.textures = nullptr;
    closeDevice(w);
    prBlobRelease(w.resource);
    prMediaCodecDestroy(w.codec);
    prTextGlyphBufferDestroy(w.glyphs);
    prTextShaperDestroy(w.shaper);
    prFontRelease(w.font);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    static Window w;
    PrStringView path{};
    for (int i = 1; i < argc; ++i) {
        PrStringView argument = argv[i];
        if (argument.size != 0 && argument.data[0] != '-') {
            path = argument;
        } else {
            printError("usage: video [FILE]\n");
            return 2;
        }
    }
    // The device is created on the pool while the video and the window open.
    w.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    requestDevice(w);
    // The example's own video is its resource, and a video that the arguments name is a file of the host.
    PrBlob* video = path.isEmpty() ? prResourceOpen("cat.mp4") : prFileOpen(path);
    if (path.isEmpty())
        path = "cat.mp4";
    if (video == nullptr) {
        printError("video: cannot read {}; ./dev.sh fetch videos fetches the example's own\n", path);
        closeDevice(w);
        prTaskPoolDestroy(w.pool);
        return 1;
    }
    w.codec = prMediaCodecCreate(PrMediaCodecBackend_Default);
    // A decoder reads what the resource holds, and the video, made with each device, decodes its frames on decoders of
    // its own.
    PrMediaDecoder* probe = nullptr;
    bool plays = w.codec != nullptr &&
        prMediaDecoderCreate(w.codec, video, PrMediaDecodeFlag_Frames, nullptr, &probe, &w.info) == PrStatus_Ok &&
        w.info.hasVideo && prMediaDecoderHasFrames(probe);
    prMediaDecoderDestroy(probe);
    w.resource = video;
    if (!plays) {
        printError("video: no codec plays {}\n", path);
        closeDevice(w);
        prTaskPoolDestroy(w.pool);
        return 1;
    }
    w.list = prDrawListCreate();
    // The cache realizes the video's pictures on the device once it is ready.
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(nullptr);
    texturesDesc.tasks = w.pool;
    w.textures = prTextureCacheCreate(&texturesDesc);
    // The text that the video fills is set in the heaviest weight of the example's font, so that the letters show much
    // of the picture.
    w.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    w.glyphs = prTextGlyphBufferCreate();
    const PrFont* base = nullptr;
    if (BlobRef resource = BlobRef::adopt(prResourceOpen("font_bundle/NotoSans[wdth,wght].ttf"))) {
        if (prFontCreate(resource, 0, nullptr, &base) == PrStatus_Ok) {
            const PrFontVariation heavy{PR_FONT_TAG('w', 'g', 'h', 't'), 900};
            PrFontDerivation derivation = prFontDerivationDefault();
            derivation.variations = &heavy;
            derivation.variationCount = 1;
            w.font = prFontCreateDerived(base, &derivation);
            prFontRelease(base);
        }
    }

    PrApp* app = prAppCreate(PrAppBackend_Default, nullptr);
    prAppRun(app, {.context = &w, .start = start, .event = appEvent, .shutdown = shutdown});
    prAppDestroy(app);
    prTaskPoolDestroy(w.pool);
    return w.failed ? 1 : 0;
}
