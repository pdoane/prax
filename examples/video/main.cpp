// The video example: videos that lib/media decodes, lib/draw draws and lib/draw renders, in a window with Studio Kit's
// controls.
//
// The bar above the video chooses what plays: the example's cat, and Sintel's trailer and a shot of Cosmos Laundromat's
// HDR in each format that `./dev.sh fetch videos` encodes (tools/fetch/NOTICES.md names their sources), or the file
// that the arguments name. It also chooses what decodes the frames: the device's own video API where it decodes the
// format, and the platform codec's decoders otherwise, or the platform codec's alone
// (PrMediaDecodeFlag_PlatformFrames). The status line names the decoder, the depth of the frames, the renderer and the
// time. A choice whose video was not fetched is left out.
//
// main() is the composition root. The video is a texture source whose picture changes (prMediaVideoSource), which a
// texture cache plays on the example's timeline (prTextureCachePlay). Each frame shows the picture of the timeline's
// time: on Metal a texture of Y'CbCr over a CVPixelBuffer's IOSurface without a copy, which the renderer converts as it
// draws, and on a web page's Canvas 2D device a VideoFrame drawn into a canvas. The picture draws it, fitted to the
// pane under the bar, with rounded corners and a shadow, and the video's progress bar below it. Space pauses the
// timeline, and Escape quits.
//
// T shows the video as the fill of text instead. A frame's picture is a source that a brush paints with, and a brush
// fills glyphs as it fills any shape, so the letters are windows onto the video.
//
// P shows the same video a few seconds behind in a corner, on a timeline of its own. The video decodes each timeline on
// a decoder of its own, so the two play at once without moving each other.
//
// The controls are a Kit window: the bar, an empty pane that fills the room under it, and the status line. Each frame
// records the compositor's frame of the controls, and then the video into the pane's bounds over it, on a presenter of
// HDR.
//
// Usage: video [--video NAME] [--platform] [FILE]. FILE is a video to play beside the example's own. `--video` chooses
// the example's video to play first by its name, such as sintel-hevc10, and `--platform` the platform codec's decoders.
// On the web, the page's query passes the arguments. PR_BACKEND_GPU chooses the device, and the device its renderer.
//
// main() reads the arguments and runs the application. The application's start composes everything that the window
// uses, and its shutdown frees it, in reverse. The app host (pr/app_host.h) serves automation, whose captures the
// presenter takes.

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_select.h"
#include "pr/array.h"
#include "pr/blob_ref.h"
#include "pr/command.h"
#include "pr/compress_select.h"
#include "pr/count_of.h"
#include "pr/draw_display.h"
#include "pr/draw_picture.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/file.h"
#include "pr/file_select.h"
#include "pr/float.h"
#include "pr/font.h"
#include "pr/font_bundle.h"
#include "pr/format.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_choice.h"
#include "pr/kit_panel.h"
#include "pr/kit_text.h"
#include "pr/kit_theme.h"
#include "pr/kit_window.h"
#include "pr/layout_compositor.h"
#include "pr/layout_frame.h"
#include "pr/layout_tree.h"
#include "pr/layout_unit.h"
#include "pr/media.h"
#include "pr/media_select.h"
#include "pr/media_video.h"
#include "pr/net_select.h"
#include "pr/print.h"
#include "pr/resource.h"
#include "pr/resource_select.h"
#include "pr/status.h"
#include "pr/string.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/texture.h"
#include "pr/texture_cache.h"
#include "pr/ui.h"

namespace {

using namespace pr;

// A video that the bar chooses: its group, its label, and its resource, or the file that the arguments name for none.
struct Choice {
    const char* group;
    const char* label;
    const char* PR_NULLABLE resource;
};

// The videos, by group: the cat, Sintel's trailer in each format and depth, and Cosmos Laundromat's HDR in each format.
constexpr Choice kChoices[] = {
    {"Cat", "H.264", "video/cat.mp4"},
    {"Sintel", "H.264", "video/sintel.mp4"},
    {"Sintel", "HEVC", "video/sintel-hevc.mp4"},
    {"Sintel", "HEVC 10", "video/sintel-hevc10.mp4"},
    {"Sintel", "AV1", "video/sintel-av1.mp4"},
    {"Sintel", "AV1 10", "video/sintel-av110.mp4"},
    {"Sintel", "VP9", "video/sintel-vp9.mp4"},
    {"Sintel", "VP9 10", "video/sintel-vp910.mp4"},
    {"Cosmos HDR", "HEVC", "video/cosmos-hevc.mp4"},
    {"Cosmos HDR", "AV1", "video/cosmos-av1.mp4"},
    {"Cosmos HDR", "VP9", "video/cosmos-vp9.mp4"},
    {"File", "File", nullptr},
};
constexpr uint32_t kChoiceCount = countOf(kChoices);

// The window, the device that it renders on, and the video that it plays.
struct Window {
    PrApp* app = nullptr;
    PrAppWindow* window = nullptr;
    PrFileSystem* PR_NULLABLE files = nullptr;
    PrClock* PR_NULLABLE clock = nullptr;
    PrResources* PR_NULLABLE resources = nullptr;
    PrCommandRegistry* commands = nullptr;
    PrNet* PR_NULLABLE net = nullptr;           // only while automation is asked for
    PrCompressCodecSet* compress = nullptr;
    PrAppHost* host = nullptr;
    PrTaskPool* pool = nullptr;
    PrGpuDevice* device = nullptr;
    PrDrawRenderer* renderer = nullptr;
    PrDrawDisplay* display = nullptr;
    PrDrawDisplayPresenter* presenter = nullptr;
    PrTextureCache* textures = nullptr;     // on `device` while it exists
    PrDrawRecorder* recorder = nullptr;
    const PrDrawPicture* PR_NULLABLE picture = nullptr; // the picture of the last frame, until it is done
    PrLayoutPlayer* player = nullptr;                   // plays the compositor's frames of the controls

    PrMediaCodec* codec = nullptr;
    const PrBlob* PR_NULLABLE resource = nullptr; // that the video plays
    PrMediaInfo info{};
    PrMediaVideo* video = nullptr;  // on `device` while it exists
    String path;                    // of the file that the arguments name, or empty
    String named;                   // of the example's video that the arguments choose to play first, or empty
    bool available[kChoiceCount] = {};
    uint32_t choice = 0;            // of kChoices
    bool platform = false;          // the platform codec's decoders alone decode the frames
    String problem;                 // why the chosen video does not play, or empty
    double resumeAt = kPrF64Nan;    // where the next video starts, in seconds: where the last one was, or NaN for 0
    uint32_t bitDepth = 0;          // of the frames that the device shows, once one has shown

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

    // The controls: the fonts and the layout tree that they set, the compositor that records them, the UI context, its
    // kit, and the bounds of the pane that the video draws in, in logical pixels.
    PrFontSet* fonts = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    PrRect pane{};

};

// The text that the video fills.
constexpr PrStringView kLetters = "PRAX";

// Destroys the device and every object created on it.
void closeDevice(Window& w) {
    // The picture holds the textures that it drew, so it goes before the cache leaves the device.
    prDrawPictureRelease(w.picture);
    w.picture = nullptr;
    if (w.textures != nullptr)
        prTextureCacheSetDevice(w.textures, nullptr);
    prMediaVideoDestroy(w.video);
    w.video = nullptr;
    prDrawDisplayPresenterDestroy(w.presenter);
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
    options.ready = [](void* PR_NULLABLE context, PrGpuDevice*) { prAppWake(static_cast<PrApp*>(context)); };
    options.readyContext = w.app;
    w.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
}

// Prints `message` and stops the application with a failure.
void fail(Window& w, PrStringView message) {
    printError("video: {}\n", message);
    prAppExit(w.app, 1);
}

// Returns true if the window can render. Frees a lost device with everything created on it, and creates another. Once
// the device is ready, creates the renderer and a presenter for HDR. A device whose creation failed, or that cannot
// render to the window, stops the application.
bool openDevice(Window& w) {
    if (w.device != nullptr && prGpuDeviceIsLost(w.device)) {
        if (w.presenter == nullptr) {
            printError("video: no GPU device to render with ({})\n", prStatusName(prGpuDeviceLostStatus(w.device)));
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
    bool created = prDrawRendererCreateForDevice(w.device, nullptr, &w.renderer) == PrStatus_Ok;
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
        closeDevice(w);
        fail(w, "the device cannot render to the window");
        return false;
    }
    prTextureCacheSetDevice(w.textures, w.device);
    return true;
}

// Returns the name of the chosen video: its resource, or the file that the arguments name.
PrStringView nameOf(const Window& w) {
    const char* resource = kChoices[w.choice].resource;
    return resource != nullptr ? PrStringView(resource) : w.path.view();
}

// Forgets the video that plays, and its resource.
void closeVideo(Window& w) {
    prMediaVideoDestroy(w.video);
    w.video = nullptr;
    prBlobRelease(w.resource);
    w.resource = nullptr;
    w.info = PrMediaInfo{};
    w.problem.clear();
    w.bitDepth = 0;
    w.reported = false;
}

// Opens the chosen video's resource, and reads what it holds. A video that does not open says why in the status line.
// With `keepTime`, as for another format of the same movie, the video starts where the last one was.
void openResource(Window& w, bool keepTime) {
    w.resumeAt = kPrF64Nan;
    if (keepTime && w.video != nullptr)
        w.resumeAt = prTextureTimelineAt(&w.timeline, prTextureCacheTime(w.textures));
    closeVideo(w);
    const Choice& choice = kChoices[w.choice];
    w.resource = choice.resource != nullptr ? prResourcesOpen(w.resources, choice.resource) : prFileOpen(w.files, w.path);
    if (w.resource == nullptr) {
        w.problem = format("cannot read {}", nameOf(w));
        return;
    }
    // A decoder reads what the resource holds, and the video, made with each device, decodes its frames on decoders of
    // its own.
    PrMediaDecoder* probe = nullptr;
    bool plays = w.codec != nullptr &&
        prMediaDecoderCreate(w.codec, w.resource, PrMediaDecodeFlag_Frames, nullptr, &probe, &w.info) == PrStatus_Ok &&
        w.info.hasVideo && prMediaDecoderHasFrames(probe);
    prMediaDecoderDestroy(probe);
    if (!plays) {
        prBlobRelease(w.resource);
        w.resource = nullptr;
        w.problem = "no codec plays it";
    }
}

// Makes the chosen video on the device that draws it, which its decoders decode on, once the device is ready. The
// timelines start where the last video was, for another format of the same movie, and otherwise from the start.
void openVideo(Window& w, PrClockTime now) {
    if (w.video != nullptr || w.resource == nullptr || !w.problem.isEmpty())
        return;
    PrMediaDecodeFlags decodes =
        w.platform ? PrMediaDecodeFlags(PrMediaDecodeFlag_PlatformFrames) : PrMediaDecodeFlags(0);
    w.video = prMediaVideoCreate(w.codec, w.resource, &w.info, decodes, w.device);
    if (w.video == nullptr) {
        w.problem = w.platform ? "the platform codec decodes no frames of it" : "no decoder decodes its frames";
        return;
    }
    w.timeline = prTextureTimelineCreate(now);
    if (prF64IsFinite(w.resumeAt))
        prTextureTimelineSeek(&w.timeline, now, w.resumeAt);
    w.resumeAt = kPrF64Nan;
    prTextureTimelineSetRate(&w.timeline, now, w.paused ? 0 : 1);
    w.behind = prTextureTimelineCreate(now);
    print("video: {} plays, decoded with {}\n", nameOf(w), prMediaVideoDecoder(w.video));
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
    // The texture follows the timeline's picture. The cache holds it until the picture that records the source does.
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
        w.bitDepth = view.ycbcr.bitDepth;
        w.reported = true;
    }
    return true;
}

// Records the text with the video as its fill. The text is as wide as the window allows, and the video covers the
// text's box, cropped to the box's shape, so that the letters show the middle of the picture.
void recordLetters(Window& w, PrDrawSource source, float width, float height) {
    PrDrawRecorder* recorder = w.recorder;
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
    prDrawGlyphs(recorder, &drawn, PrVec2{}, {.brush = &brush});
}

// Records the video into the pane, of `width` by `height`: fitted to it over its shadow, under rounded corners, and its
// progress beneath.
void record(Window& w, float width, float height, double seconds) {
    PrDrawRecorder* recorder = w.recorder;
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
    prDrawShadow(recorder, &shadow, {.color = PrColor{0, 0, 0, 0.6f}});
    PrDrawBrush brush = uprightBrush(w, source, area);
    prDrawShape(recorder, prDrawGeometryCornerRect(shape), {.brush = &brush});

    // The picture in picture, a quarter of the size, in the bottom right corner of the video.
    PrDrawSource earlier{};
    if (w.inset && showFrame(w, w.behind, &earlier)) {
        PrRect corner{
            area.right - shownWidth / 4 - 12, area.bottom - shownHeight / 4 - 12, area.right - 12, area.bottom - 12,
        };
        PrCornerRect insetShape = prCornerRectRound(corner, 8);
        PrDrawShadow insetShadow{.shape = insetShape, .offset = PrVec2{0, 4}, .sigma = 8};
        prDrawShadow(recorder, &insetShadow, {.color = PrColor{0, 0, 0, 0.6f}});
        PrDrawBrush insetBrush = uprightBrush(w, earlier, corner);
        prDrawShape(recorder, prDrawGeometryCornerRect(insetShape), {.brush = &insetBrush});
    }

    // The progress through the video, beneath it.
    float trackTop = area.bottom + bar - 8;
    PrRect track{left, trackTop, area.right, trackTop + 4};
    prDrawShape(recorder, prDrawGeometryCornerRect(prCornerRectRound(track, 2)), {.color = PrColor{1, 1, 1, 0.18f}});
    double duration = w.info.duration;
    if (prF64IsFinite(duration) && duration > 0) {
        float done = float(prF64Min(prF64Max(seconds / duration, 0), 1));
        PrRect fill{left, trackTop, left + shownWidth * done, trackTop + 4};
        prDrawShape(recorder, prDrawGeometryCornerRect(prCornerRectRound(fill, 2)),
            {.color = PrColor{0.98f, 0.62f, 0.27f, 1}});
    }
}

// Returns the status line: what plays, what decodes it and what draws it, and where the timeline is.
String statusOf(const Window& w) {
    const Choice& choice = kChoices[w.choice];
    String line = format("{} {}", choice.group, choice.label);
    if (!w.problem.isEmpty()) {
        formatTo(line, ": {}", w.problem);
        return line;
    }
    if (w.video == nullptr) {
        line.append(": waiting for the device");
        return line;
    }
    PrUVec2 extent = shownExtent(w);
    formatTo(line, ".  {}x{}", extent.x, extent.y);
    if (w.bitDepth != 0)
        formatTo(line, ", {}-bit Y'CbCr", w.bitDepth);
    formatTo(line, ", decoded with {}, drawn with {} on {}.  {:.1f} of {:.1f} s{}", prMediaVideoDecoder(w.video),
        prDrawRendererName(w.renderer), prGpuDeviceInfo(w.device).backend,
        prTextureTimelineAt(&w.timeline, prTextureCacheTime(w.textures)), w.info.duration, w.paused ? ", paused" : "");
    return line;
}

// Declares the segmented choice of a group of videos, of the videos that were fetched, and opens the one chosen.
void videoGroup(Window& w, PrLayoutNode row, const char* group) {
    PrKit* kit = w.kit;
    PrLayoutNode box{};
    PrLayoutNode segments{};
    for (uint32_t i = 0; i < kChoiceCount; ++i) {
        if (!w.available[i] || PrStringView(kChoices[i].group) != PrStringView(group))
            continue;
        if (segments == 0) {
            box = prKitBox(kit, row, {}, {.direction = PrKitDirection_Row, .align = PrKitAlign_Center, .gap = 8});
            PrKitTextStyle meta{.role = PrKitTextRole_Meta, .tone = PrKitTone_Secondary, .wrap = PrKitWrap_Nowrap};
            prKitLabel(kit, box, {.text = group}, meta);
            segments = prKitSegmented(kit, box, {}, {});
        }
        PrKitChoice choice{.label = kChoices[i].label, .selected = w.choice == i};
        if (prKitActivated(kit, prKitSegment(kit, segments, choice)) && w.choice != i) {
            // Another format of the same movie goes on from where the last was.
            bool sameMovie = PrStringView(kChoices[w.choice].group) == PrStringView(group);
            w.choice = i;
            openResource(w, sameMovie);
        }
    }
}

// Declares a round: the bar of the controls and the choices of the videos, the pane that the video draws in, and the
// status line.
void build(void* context, PrUi*, const PrUiRound*) {
    Window& w = *static_cast<Window*>(context);
    PrKit* kit = w.kit;
    PrLayoutNode root = prKitWindow(kit, {}).content;
    PrKitPanelStyle header{
        .box = {.direction = PrKitDirection_Column, .gap = 10, .padding = prKitEdgesXY(10, 14)},
        .background = PrKitBackground_Hud,
        .rules = PrKitRuleFlag_Bottom,
    };
    PrLayoutNode panel = prKitPanel(kit, root, {}, header);
    PrKitBoxStyle row{.direction = PrKitDirection_Row, .align = PrKitAlign_Center, .wrap = true, .gap = 14};
    PrLayoutNode bar = prKitBox(kit, panel, {}, row);
    PrLayoutNode videos = prKitBox(kit, panel, {}, row);
    PrKitTextStyle title{.role = PrKitTextRole_Heading, .wrap = PrKitWrap_Nowrap};
    PrLayoutNode heading = prKitLabel(kit, bar, {.text = "Video"}, title);
    prKitPlace(kit, heading, {.flex = PrKitFlex_Fixed});
    PrKitButtonStyle small{.size = PrKitControlSize_Sm};
    if (prKitActivated(kit, prKitButton(kit, bar, {.text = w.paused ? "Play" : "Pause"}, small))) {
        w.paused = !w.paused;
        prTextureTimelineSetRate(&w.timeline, prTextureCacheTime(w.textures), w.paused ? 0 : 1);
    }
    prKitToggle(kit, bar, {.value = &w.inset, .label = "Picture in picture"}, {});
    prKitToggle(kit, bar, {.value = &w.lettered, .label = "Text"}, {});
    // The decoders: the device's video API first, or the platform codec's alone. A change makes the video again.
    PrLayoutNode route = prKitSegmented(kit, bar, {}, {});
    bool platform = w.platform;
    if (prKitActivated(kit, prKitSegment(kit, route, {.label = "Device video API", .selected = !w.platform})))
        platform = false;
    if (prKitActivated(kit, prKitSegment(kit, route, {.label = "Platform codec", .selected = w.platform})))
        platform = true;
    if (platform != w.platform) {
        w.platform = platform;
        openResource(w, true);
    }
    const char* groups[] = {"Cat", "Sintel", "Cosmos HDR", "File"};
    for (const char* group : groups)
        videoGroup(w, videos, group);

    // The pane fills the room under the bar. The frame draws the video over it.
    PrLayoutNode pane = prLayoutTreeFrameReplaced(kit->tree, root, 0, 0);
    prKitPlace(kit, pane, {.flex = PrKitFlex_Fill});
    PrLayoutContent nothing{};
    prLayoutTreeFrameSetContent(kit->tree, pane, &nothing);
    w.pane = prLayoutRectToPx(prLayoutNodeBounds(kit->tree, pane, PrLayoutCoordinates_Viewport));

    PrKitPanelStyle footer{
        .box = {.padding = prKitEdgesXY(6, 14)},
        .background = PrKitBackground_Hud,
        .rules = PrKitRuleFlag_Top,
    };
    PrLayoutNode status = prKitPanel(kit, root, {}, footer);
    String line = statusOf(w);
    prKitLabel(kit, status, {.text = line}, {.role = PrKitTextRole_Meta, .tone = PrKitTone_Secondary});
}

// Renders the picture into the window at `extent` target pixels, cleared to `clear`, and presents it. Returns what
// presenting returns.
PrStatus render(Window& w, PrUVec2 extent, const PrAppDisplay& display, PrColor16 clear) {
    PrDrawPlay play{.picture = w.picture};
    PrDrawDisplayPresentDesc present{.play = &play, .extent = extent, .clear = clear, .display = display.color};
    return prDrawDisplayPresenterPresent(w.presenter, &present);
}

bool open(void*, PrAppWindow* window, const PrAppFrame*) {
    prAppWindowRequestFrame(window);
    return true;
}

// Runs the UI's rounds, records the compositor's frame of the controls at the display's pixel ratio, and the video over
// the pane, and renders them into the window.
PrAppOutput frame(void* context, PrAppWindow*, const PrAppFrame* f) {
    Window& w = *static_cast<Window*>(context);
    // Until its device is ready, the window shows nothing of the application.
    if (!openDevice(w))
        return PrAppOutput{.settling = true};
    prDrawDisplayPresenterWait(w.presenter);
    prTextureCacheSetTime(w.textures, f->time);
    openVideo(w, f->time);
    double seconds = 0;
    if (w.video != nullptr) {
        // The video loops: the timeline goes back to the start once it passes the end.
        seconds = prTextureTimelineAt(&w.timeline, f->time);
        if (prF64IsFinite(w.info.duration) && w.info.duration > 0 && seconds >= w.info.duration) {
            seconds = prF64FloorMod(seconds, w.info.duration);
            prTextureTimelineSeek(&w.timeline, f->time, seconds);
        }
        // The picture in picture follows the main timeline, `kBehind` seconds behind, wrapping as it does.
        double behind = seconds - kBehind;
        if (prF64IsFinite(w.info.duration) && w.info.duration > 0)
            behind = prF64FloorMod(behind, w.info.duration);
        prTextureTimelineSeek(&w.behind, f->time, behind > 0 ? behind : 0);
        prTextureTimelineSetRate(&w.behind, f->time, w.timeline.rate);
    }
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(f);
    prUiFrame(w.ui, &desc, build, &w);

    float ratio = f->display.pixelRatio;
    // The controls' play draws in the frame's picture. The last frame is done, so its picture goes.
    prDrawPictureRelease(w.picture);
    prDrawRecorderBegin(w.recorder);
    PrDrawPlay controls{};
    PrColor16 canvas = prLayoutCompositorPlay(w.compositor, 0, prAffine2Scale(PrVec2{ratio, ratio}), w.player,
        &controls);
    if (controls.picture != nullptr)
        prDrawEmbed(w.recorder, controls.picture, PrDVec2{0, 0});
    // The video draws in the pane, in logical pixels from the pane's top left.
    float width = w.pane.right - w.pane.left;
    float height = w.pane.bottom - w.pane.top;
    if (w.video != nullptr && width >= 1 && height >= 1) {
        PrAffine2 place = prAffine2Concat(prAffine2Translate(PrVec2{w.pane.left, w.pane.top}),
            prAffine2Scale(PrVec2{ratio, ratio}));
        prDrawPushTransform(w.recorder, PrDrawTransform{.affine = prDAffine2FromAffine2(place)});
        record(w, width, height, seconds);
        prDrawPop(w.recorder);
    }
    w.picture = prDrawRecorderFinish(w.recorder);
    PrUVec2 extent = prAppFrameTargetExtent(f);
    PrStatus presented = extent.x != 0 && extent.y != 0 ? render(w, extent, f->display, canvas) : PrStatus_Ok;
    prTextureCacheTrim(w.textures);
    PrAppOutput output = prUiOutput(w.ui);
    output.wantsFrame = true;
    // A frame whose pipelines compile shows the frame before.
    output.settling = output.settling || presented == PrStatus_Pending;
    return output;
}

// Takes the keys of the example, Space, P, T and Escape, and a request to close the window. The UI context takes the
// rest.
void event(void* context, PrAppWindow* window, const PrAppEvent* e) {
    Window& w = *static_cast<Window*>(context);
    if (e->kind == PrAppEventKind_CloseRequested) {
        prAppStop(w.app);
        return;
    }
    bool key = e->kind == PrAppEventKind_KeyDown;
    if (key && e->keyboard.key == ' ') {
        // The timeline stops, or goes on, where it was at the last frame.
        w.paused = !w.paused;
        prTextureTimelineSetRate(&w.timeline, prTextureCacheTime(w.textures), w.paused ? 0 : 1);
    } else if (key && (e->keyboard.key == 'p' || e->keyboard.key == 'P')) {
        w.inset = !w.inset;
    } else if (key && (e->keyboard.key == 't' || e->keyboard.key == 'T')) {
        w.lettered = !w.lettered;
    } else if (key && e->keyboard.key == PrAppKey_Escape) {
        prAppStop(w.app);
    } else {
        prUiPushEvent(w.ui, kPrUiViewportMain, e);
    }
    prAppWindowRequestFrame(window);
}

// Captures the window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    Window& w = *static_cast<Window*>(context);
    if (w.presenter != nullptr)
        prDrawDisplayPresenterRequestCapture(w.presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

// Finds the videos that were fetched, and chooses the one that plays first: the one that the arguments name, or the
// file, or the first that was fetched. Returns false if there is none.
bool chooseVideo(Window& w) {
    for (uint32_t i = 0; i < kChoiceCount; ++i) {
        const char* resource = kChoices[i].resource;
        if (resource == nullptr) {
            w.available[i] = !w.path.isEmpty();
            continue;
        }
        const PrBlob* blob = prResourcesOpen(w.resources, resource);
        w.available[i] = blob != nullptr;
        prBlobRelease(blob);
    }
    w.choice = kChoiceCount;
    String wantedName = format("video/{}.mp4", w.named);
    for (uint32_t i = 0; i < kChoiceCount && w.choice == kChoiceCount; ++i) {
        const char* resource = kChoices[i].resource;
        bool wanted = w.path.isEmpty() || resource == nullptr;
        if (!w.named.isEmpty())
            wanted = resource != nullptr && PrStringView(resource) == wantedName.view();
        if (w.available[i] && wanted)
            w.choice = i;
    }
    if (w.choice != kChoiceCount)
        return true;
    if (!w.named.isEmpty())
        printError("video: no video {}; ./dev.sh fetch videos fetches the example's own\n", w.named);
    else
        printError("video: no video to play; ./dev.sh fetch videos fetches the example's own\n");
    return false;
}

// Composes the window: the files and resources that the videos are read from, the host, the pool, the codec and the
// video that plays first, the texture cache, the fonts and the controls, and the text's font. The device is created on
// the pool while the window opens, and its end wakes the application. The window renders once the device is ready, and
// its close stops the application.
bool start(void* context, PrApp* app) {
    Window& w = *static_cast<Window*>(context);
    w.app = app;
    w.files = prFileSystemCreate(PrFileBackend_Default);
    w.clock = prAppClock(app);
    w.resources = prResourcesCreate(PrResourceBackend_Default);
    if (w.files == nullptr || w.resources == nullptr) {
        printError("video: the build has no file system, or the program has no resources\n");
        prAppExit(app, 1);
        return false;
    }
    w.commands = prCommandRegistryCreate();
    w.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default, w.clock) : nullptr;
    w.compress = prCompressCodecSetCreateDefault();
    PrAppHostDesc host{
        .app = app,
        .clock = w.clock,
        .name = "video",
        .commands = w.commands,
        .net = w.net,
        .files = w.files,
        .compress = w.compress,
    };
    w.host = prAppHostCreate(&host);
    w.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    requestDevice(w);
    w.codec = prMediaCodecCreate(PrMediaCodecBackend_Default);
    if (!chooseVideo(w)) {
        prAppExit(app, 1);
        return false;
    }
    openResource(w, false);
    w.recorder = prDrawRecorderCreate();
    w.player = prLayoutPlayerCreate();
    // The cache realizes the video's pictures on the device once it is ready.
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(nullptr);
    texturesDesc.tasks = w.pool;
    w.textures = prTextureCacheCreate(&texturesDesc);
    // The controls set their text in the fonts that the example carries.
    w.fonts = prFontSetCreate(nullptr);
    const PrFontBundle bundles[] = {PrFontBundle_Complete};
    if (prFontBundleInstall(w.fonts, w.resources, bundles, 1) == 0) {
        printError("video: the font bundles among its resources could not be installed\n");
        prAppExit(app, 1);
        return false;
    }
    w.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    w.glyphs = prTextGlyphBufferCreate();
    PrLayoutTreeDesc treeDesc{.shaper = w.shaper};
    w.tree = prLayoutTreeCreate(&treeDesc);
    PrLayoutCompositorDesc compositorDesc{.clock = w.clock, .canvasFilled = true};
    w.compositor = prLayoutCompositorCreate(&compositorDesc);
    PrUiDesc uiDesc{.tree = w.tree, .compositor = w.compositor};
    w.ui = prUiCreate(&uiDesc);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, w.fonts);
    w.kit = prKitCreate(w.ui, &theme);
    prKitSetTextures(w.kit, w.textures);
    // The text that the video fills is set in the heaviest weight of the example's font, so that the letters show much
    // of the picture.
    if (BlobRef resource = BlobRef::adopt(prResourcesOpen(w.resources, "font_bundle/NotoSans[wdth,wght].ttf"))) {
        const PrFont* base = nullptr;
        if (prFontCreate(resource, 0, nullptr, &base) == PrStatus_Ok) {
            const PrFontVariation heavy{PR_FONT_TAG('w', 'g', 'h', 't'), 900};
            PrFontDerivation derivation = prFontDerivationDefault();
            derivation.variations = &heavy;
            derivation.variationCount = 1;
            w.font = prFontCreateDerived(base, &derivation);
            prFontRelease(base);
        }
    }
    PrAppWindowDesc desc{
        .title = "Prax Video",
        .extent = {1280, 860},
        .handler = {.context = &w, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &w.window) != PrStatus_Ok) {
        printError("video: the window could not be created\n");
        prAppExit(app, 1);
        return false;
    }
    prUiSetWindow(w.ui, w.window);
    prAppWindowSetCapture(w.window, capture, &w);
    return true;
}

// The host takes the events of automation, and a wake asks the window for a frame, which takes up the device that
// became ready.
void appEvent(void* context, PrApp*, const PrAppEvent* e) {
    Window& w = *static_cast<Window*>(context);
    if (prAppHostEvent(w.host, e))
        return;
    if (e->kind == PrAppEventKind_Wake && w.window != nullptr)
        prAppWindowRequestFrame(w.window);
}

// Frees what start composed, in reverse, whether or not it finished. The picture and the cache hold the video's
// pictures, which are on the device, so they go before it.
void shutdown(void* context, PrApp*) {
    Window& w = *static_cast<Window*>(context);
    prKitDestroy(w.kit);
    prUiDestroy(w.ui);
    prLayoutCompositorDestroy(w.compositor);
    prLayoutTreeDestroy(w.tree);
    prDrawPictureRelease(w.picture);
    w.picture = nullptr;
    prDrawRecorderDestroy(w.recorder);
    w.recorder = nullptr;
    prLayoutPlayerDestroy(w.player);
    w.player = nullptr;
    prTextureCacheDestroy(w.textures);
    w.textures = nullptr;
    closeDevice(w);
    closeVideo(w);
    prAppWindowDestroy(w.window);
    prMediaCodecDestroy(w.codec);
    prTextGlyphBufferDestroy(w.glyphs);
    prTextShaperDestroy(w.shaper);
    prFontRelease(w.font);
    prFontSetDestroy(w.fonts);
    prTaskPoolDestroy(w.pool);
    prResourcesDestroy(w.resources);
    prFileSystemDestroy(w.files);
    prAppHostDestroy(w.host);
    prCompressCodecSetDestroy(w.compress);
    prNetDestroy(w.net);
    prCommandRegistryDestroy(w.commands);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    static Window w;
    for (int i = 1; i < argc; ++i) {
        PrStringView argument = argv[i];
        if (argument == "--video" && i + 1 < argc) {
            w.named = argv[++i];
        } else if (argument == "--platform") {
            w.platform = true;
        } else if (argument.size != 0 && argument.data[0] != '-' && w.path.isEmpty()) {
            w.path = argument;
        } else {
            printError("usage: video [--video NAME] [--platform] [FILE]\n");
            return 2;
        }
    }
    PrApp* app = prAppCreate(PrAppBackend_Default, nullptr);
    return prAppRun(app, {.context = &w, .start = start, .event = appEvent, .shutdown = shutdown});
}
