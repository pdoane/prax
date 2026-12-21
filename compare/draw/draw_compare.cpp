// draw_compare: lib/draw's renderers beside Blend2D and CoreGraphics, on draw_features' drawings and workloads,
// draw_gallery's scenes, and captured pages. ./dev.sh compare draw runs it (compare/draw.py).
//
// Each drawing is recorded into a lib/draw picture as draw_bench records it, at its collection's size times the pixel
// ratio. Each page that --page names (an HTML file beside its capture's JSON) is loaded without its scripts, laid out
// in kPageViewport and played, as draw_bench's Pages collection does. The images are textures of a memory device, and
// the picture or the play draws over the canvas's color. The engines render the picture onto premultiplied BGRA pixels:
//
// - prax: lib/draw's CPU renderer, on the memory device, rendering steady frames of one frame object.
// - prax-gpu: lib/draw's GPU renderer, on the platform's device, where the build has it and a device exists. Its
//   drawing is recorded again with its images on that device. A render prepares a frame, draws it in a pass that
//   clears to the canvas, submits it and waits for the device, so its time is the CPU's and the device's together.
// - blend2d: Blend2D, without its JIT (CMakeLists.txt).
// - coregraphics: Quartz 2D, on macOS.
//
// Blend2D and CoreGraphics draw through lib/draw's translator walk (pr/draw_translate.h): what they have a form of they
// draw, and the walk rasterizes the rest with Prax's CPU renderer. Every engine renders on one thread.
//
// Speed: `draw_compare [--pixel-ratio R] [--page FILE]... [--images DIR] [CASE]...` writes a row of JSON per line, one
// for each engine and case, {"engine", "name", "time", "counts", "rasterized"}, measured by harnessMeasure after a
// render that fills the caches. "rasterized" counts the images of what the walk rasterized for an engine, which the
// runner leaves out of its like-for-like totals. A drawing's name is "<collection> <number> <drawing>", and a page's
// "pages <file>". The cases are those whose names hold one of the CASE arguments, or every case. --images writes what
// each engine rendered into DIR as PNGs.
//
// Agreement: `draw_compare --agree --list` names the cases, "<engine>/<case>" for each engine beside Prax's CPU
// renderer, and `draw_compare --agree [--page FILE]... [--images DIR] KEY...` writes {"ok", "detail"} for each. The
// engine's render and Prax's are reduced to a cell of kCell by kCell pixels, each the mean of its pixels, so that the
// engines' different antialiasing averages out; they agree unless a cell differs by more than kCellTolerance in a
// channel. What differs is gross: missing or extra content, a wrong color, an effect out of place.

#include "pr/app_display.h"
#include "pr/css_presentation.h"
#include "pr/draw_cpu.h"
#include "pr/draw_glyph_bitmap.h"
#include "pr/draw_glyph_svg.h"
#include "pr/draw_lower.h"
#include "pr/draw_picture.h"
#include "pr/gpu.h"
#include "pr/gpu_memory.h"
#include "pr/html_page.h"
#include "pr/image.h"
#include "pr/layout_scene.h"
#include "pr/text_select.h"
#include "pr/texture_cache.h"
#if defined(COMPARE_DRAW_GPU)
#include "pr/draw_gpu.h"
#endif

#include "compare/draw/draw_engines.h"
#include "examples/draw_features/drawing.h"
#include "examples/draw_features/features.h"
#include "examples/draw_features/workloads.h"
#include "examples/draw_gallery/scenes.h"
#include "tools/harness/harness.h"
#include "tools/harness/harness_codecs.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/harness_gpu.h"
#include "tools/harness/harness_png.h"
#include "tools/harness/harness_resources.h"
#include "tools/shell/page_host.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

using namespace drawings;
using namespace harness;

namespace draw_compare {

// ---------------------------------------------------------------------------------------------------------------------
// Translated engines

TranslatedEngine::~TranslatedEngine() {
    prDrawTranslatorDestroy(translator_);
    prDrawRendererDestroy(rasterizer_);
}

void TranslatedEngine::start(const PrDrawTranslateFormat& format) {
    translator_ = prDrawTranslatorCreate(&format, rasterizer_, 1);
}

void TranslatedEngine::walk(const PrDrawPlay& play, PrRect area) {
    rasterized_ = 0;
    prDrawTranslatorDraw(translator_, &play, prDAffine2Identity(), area);
}

void gradientStops(const PrDrawBrush& brush, PrColor color, std::vector<PrDrawGradientStop>& out) {
    // The colors per unit of the parameter in pieces that do not mix linearly.
    constexpr uint32_t kResolution = 256;
    out.resize(prDrawGradientStopsMax(brush.stopCount, kResolution));
    out.resize(prDrawGradientStops(&brush, color, PrDrawAlpha_Straight, kResolution, out.data()));
}

void imageToBgra(const PrDrawTranslateImage& image, PrPixels out) {
    // Colors in lib/draw are encoded sRGB. An opaque texture's alpha holds nothing, so it is read as straight and set
    // opaque after.
    PrImageColor srgb{.encoding = PrImageColorEncoding_Named, .space = PrColorSpace_Srgb};
    bool premultiplied = image.key.alpha == PrTextureAlpha_Premultiplied;
    PrImageFormat from = prImageFormatFromPixelFormat(image.format,
        premultiplied ? PrImageAlpha_Premultiplied : PrImageAlpha_Straight, srgb);
    PrImageFormat to = prImageFormatFromPixelFormat(PrPixelFormat_Bgra8, PrImageAlpha_Premultiplied, srgb);
    prImageConvert(image.pixels, &from, out, &to, 0);
    if (image.key.alpha != PrTextureAlpha_None)
        return;
    for (uint32_t y = 0; y < out.extent.y; ++y) {
        uint8_t* row = out.data + size_t(y) * out.stride;
        for (uint32_t x = 0; x < out.extent.x; ++x)
            row[x * 4 + 3] = 255;
    }
}

} // namespace draw_compare

using namespace draw_compare;

namespace {

// The size that the drawings are drawn at, in logical pixels, as draw_bench draws them.
constexpr float kWidth = 1100;
constexpr float kHeight = 800;

// The side of a cell that agreement compares, in target pixels, and how far a cell's channel may differ, in 8-bit
// units.
constexpr uint32_t kCell = 8;
constexpr int kCellTolerance = 48;

// The most scenes of the gallery that its collection holds.
constexpr uint32_t kGalleryMaxScenes = 16;

// Draws the gallery's scene `index` as draw_bench draws it: with the drawing's shaper and cache, at time zero, with the
// pointer away from the scene.
template <uint32_t index>
void drawScene(PrDrawRecorder* recorder, float width, float height, double time) {
    scenes::scenesOpen(drawingShaper(), drawingResources());
    scenes::scenesSetTextures(drawingTextures());
    uint32_t count = 0;
    const scenes::Scene* all = scenes::allScenes(&count);
    all[index].draw(recorder, width, height, time, scenes::SceneInput{});
}

const Array<Drawing>& galleryDrawings() {
    static const Array<Drawing> drawings = [] {
        constexpr void (*draws[kGalleryMaxScenes])(PrDrawRecorder*, float, float, double) = {
            drawScene<0>, drawScene<1>, drawScene<2>, drawScene<3>, drawScene<4>, drawScene<5>, drawScene<6>,
            drawScene<7>, drawScene<8>, drawScene<9>, drawScene<10>, drawScene<11>, drawScene<12>, drawScene<13>,
            drawScene<14>, drawScene<15>,
        };
        uint32_t count = 0;
        const scenes::Scene* all = scenes::allScenes(&count);
        Array<Drawing> out;
        for (uint32_t i = 0; i < count && i < kGalleryMaxScenes; ++i)
            out.push(Drawing{all[i].name, all[i].description, draws[i], kInk});
        return out;
    }();
    return drawings;
}

struct Collection {
    const char* name;
    const Array<Drawing>& (*drawings)();
};

constexpr Collection kCollections[] = {
    {"features", allFeatures},
    {"workloads", workloadDrawings},
    {"gallery", galleryDrawings},
};

// The viewport that a page is laid out in, the draw-pages benchmark's.
constexpr PrVec2 kPageViewport = {800, 600};

// Returns the name as a file name: lowercase letters and digits, with dashes between words.
std::string fileNameOf(const char* name) {
    std::string out = name;
    for (char& c : out)
        c = c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ? c : '-';
    return out;
}

// A case, by its row's name: a drawing of a collection, or a captured page, by the path of its HTML file.
struct Case {
    std::string name;
    const Drawing* PR_NULLABLE drawing;
    std::string page;

    // Returns the extent of the target in pixels at the pixel ratio: the drawings' size, or the page's viewport.
    PrUVec2 extent(float pixelRatio) const {
        PrVec2 size = drawing != nullptr ? PrVec2{kWidth, kHeight} : kPageViewport;
        return PrUVec2{uint32_t(size.x * pixelRatio), uint32_t(size.y * pixelRatio)};
    }
};

std::string numbered(const char* collection, uint32_t index, const std::string& name) {
    return std::string(collection) + " " + (index < 9 ? "0" : "") + std::to_string(index + 1) + " " + name;
}

// Returns the cases: the drawings of each collection, then the pages.
std::vector<Case> allCases(const std::vector<std::string>& pages) {
    std::vector<Case> cases;
    for (const Collection& collection : kCollections) {
        const Array<Drawing>& drawings = collection.drawings();
        for (uint32_t d = 0; d < drawings.count(); ++d)
            cases.push_back(Case{numbered(collection.name, d, fileNameOf(drawings[d].name)), &drawings[d], ""});
    }
    for (const std::string& page : pages) {
        std::string stem = std::filesystem::path(page).stem().string();
        cases.push_back(Case{"pages " + stem, nullptr, page});
    }
    return cases;
}

// The host that loads the captured pages without their scripts, as the draw-pages benchmark loads them, laid out in
// kPageViewport. A page's images realize in the cache that it was loaded for, so a page loads again for each cache.
class Pages {
public:
    Pages() : shaper_(prTextShaperCreate(PrTextShaperBackend_Default)), host_(shaper_, nullptr, nullptr) {
        host_.disableScripts();
        host_.useVirtualTime();
    }

    ~Pages() {
        prLayoutSceneRelease(scene_);
        prLayoutPlayerDestroy(player_);
        host_.reset();
        prTextShaperDestroy(shaper_);
    }

    Pages(const Pages&) = delete;
    Pages& operator=(const Pages&) = delete;

    // Loads the page, with its images realized in `textures`, and lays it out at the pixel ratio. Returns false, saying
    // why on stderr, if it cannot.
    bool load(const std::string& page, PrTextureCache* textures, float pixelRatio) {
        if (scene_ != nullptr && page == page_ && textures == textures_)
            return true;
        prLayoutSceneRelease(scene_);
        scene_ = nullptr;
        page_ = page;
        textures_ = textures;
        host_.reset();
        host_.setTextures(textures);
        std::string capture = std::filesystem::path(page).replace_extension(".json").string();
        std::string url;
        if (!host_.addCapture(capture, &url, page))
            return false;
        page_host::Page* loaded = host_.load(url, page_host::Capture_Wait);
        if (loaded == nullptr || host_.run() == page_host::RunEnd_Failed) {
            std::fprintf(stderr, "draw_compare: %s did not load\n", page.c_str());
            return false;
        }
        PrAppDisplay display = prAppDisplayDefault();
        display.pixelRatio = pixelRatio;
        PrDrawPlay painted{};
        bool rendered = host_.paint(loaded, page_host::Media_Screen, kPageViewport, display, host_.userPreferences(),
            prAffine2Identity(), player_, &painted);
        PrHtmlPage* html = page_host::PageHost::htmlPage(loaded);
        PrCssPresentation* presentation = html != nullptr ? prHtmlPagePresentation(html) : nullptr;
        if (!rendered || presentation == nullptr) {
            std::fprintf(stderr, "draw_compare: %s has no rendering\n", page.c_str());
            return false;
        }
        scene_ = prLayoutTreeScene(prCssPresentationTree(presentation));
        return true;
    }

    // Returns the play of the loaded page's scene, over its canvas, at the pixel ratio.
    PrDrawPlay record(float pixelRatio) const {
        PrLayoutScenePlayOptions options = prLayoutScenePlayOptionsDefault();
        options.canvasFilled = true;
        options.transform = PrAffine2{pixelRatio, 0, 0, pixelRatio, 0, 0};
        return prLayoutScenePlay(scene_, player_, &options);
    }

    // The color of the loaded page's canvas.
    PrColor canvas() const { return prColorFromColor16(prLayoutSceneCanvasColor(scene_)); }

private:
    PrTextShaper* shaper_;
    page_host::PageHost host_;
    std::string page_;
    PrTextureCache* PR_NULLABLE textures_ = nullptr;
    const PrLayoutScene* PR_NULLABLE scene_ = nullptr;
    PrLayoutPlayer* player_ = prLayoutPlayerCreate();
};

// A device's texture cache, and the pictures that draw its textures. The cache realizes an image inside the call that
// asks for it, so a drawing has its images once it is recorded.
struct Recording {
    PrTextureCache* textures = nullptr;
    PrTextShaper* shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    PrDrawRecorder* drawing = prDrawRecorderCreate();
    const PrDrawPicture* PR_NULLABLE drawn = nullptr;      // the drawing's own picture, if the case is a drawing
    const PrDrawPicture* PR_NULLABLE framed = nullptr;

    explicit Recording(PrGpuDevice* device) {
        PrTextureCacheDesc desc = prTextureCacheDescDefault(device);
        textures = prTextureCacheCreate(&desc);
    }

    ~Recording() {
        prDrawPictureRelease(framed);
        prDrawPictureRelease(drawn);
        prDrawRecorderDestroy(recorder);
        prDrawRecorderDestroy(drawing);
        prTextShaperDestroy(shaper);
        prTextureCacheDestroy(textures);
    }

    Recording(const Recording&) = delete;
    Recording& operator=(const Recording&) = delete;

    // Records the case at the pixel ratio over its canvas, which it writes to `canvas`, and writes the play of its
    // picture to `play`. Returns false if a page did not load. The canvas is part of the picture, as what lies beneath
    // the drawing, because the translator walk renders what it rasterizes over transparent pixels: drawing that reads
    // what lies beneath reads the canvas only if the picture holds it.
    bool record(const Case& c, float pixelRatio, Pages& pages, PrDrawPlay* play, PrColor* canvas) {
        PrDrawPlay played{};
        prDrawPictureRelease(drawn);
        drawn = nullptr;
        if (c.drawing != nullptr) {
            prDrawRecorderBegin(drawing);
            double ratio = double(pixelRatio);
            prDrawPushTransform(drawing, PrDrawTransform{.affine = PrDAffine2{ratio, 0, 0, ratio, 0, 0}});
            PrAppDisplay display = prAppDisplayDefault();
            display.pixelRatio = pixelRatio;
            drawDrawing(*c.drawing, drawing, shaper, nullptr, display, textures, kWidth, kHeight, 0);
            prDrawPop(drawing);
            *canvas = drawingCanvas(*c.drawing);
            drawn = prDrawRecorderFinish(drawing);
            played.picture = drawn;
        } else {
            if (!pages.load(c.page, textures, pixelRatio))
                return false;
            played = pages.record(pixelRatio);
            *canvas = pages.canvas();
        }
        PrUVec2 extent = c.extent(pixelRatio);
        prDrawPictureRelease(framed);
        prDrawRecorderBegin(recorder);
        prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, float(extent.x), float(extent.y)}),
            PrDrawPaint{.color = prColor16FromColor(*canvas)});
        prDrawPlayRecord(recorder, &played);
        framed = prDrawRecorderFinish(recorder);
        *play = PrDrawPlay{.picture = framed};
        return true;
    }

    // Lets the cache free what the last drawing kept.
    void trim() { prTextureCacheTrim(textures); }
};

// The glyph decoders that Prax's renderers draw bitmap and SVG glyphs with.
struct Glyphs {
    std::vector<PrDrawGlyphDecoderSet*> sets;

    ~Glyphs() {
        for (PrDrawGlyphDecoderSet* set : sets)
            prDrawGlyphDecoderSetDestroy(set);
    }

    // Returns options with decoders of their own, whose images realize in `textures`.
    PrDrawRendererOptions options(PrTextureCache* textures) {
        PrDrawGlyphDecoder* decoders[] = {
            prDrawGlyphSvgCreate(harnessCompress(), textures),
            prDrawGlyphBitmapCreate(harnessImages(), textures),
        };
        sets.push_back(prDrawGlyphDecoderSetCreate(decoders, 2));
        PrDrawRendererOptions options = prDrawRendererOptionsDefault();
        options.glyphDecoders = sets.back();
        return options;
    }
};

// Creates a CPU renderer on the memory device.
PrDrawRenderer* PR_NULLABLE cpuRenderer(PrGpuDevice* device, Glyphs& glyphs, PrTextureCache* textures) {
    PrDrawExecutor* executor = nullptr;
    PrDrawRenderer* renderer = nullptr;
    PrDrawRendererOptions options = glyphs.options(textures);
    if (prDrawCpuCreate(device, nullptr, &executor) != PrStatus_Ok ||
            prDrawRendererCreate(executor, &options, &renderer) != PrStatus_Ok)
        return nullptr;
    return renderer;
}

// lib/draw's CPU renderer, rendering steady frames: one frame object prepares each render's play and draws it into the
// target's pixels, adopted as a texture of the memory device, as a host that renders frame after frame does.
class PraxCpu : public Engine {
public:
    PraxCpu(PrDrawRenderer* renderer) : renderer_(renderer), frame_(prDrawFrameCreate(renderer)) {}

    ~PraxCpu() override {
        prDrawFrameDestroy(frame_);
        release();
        prDrawRendererDestroy(renderer_);
    }

    void render(const PrDrawPlay& play, PrPixels pixels) override {
        PrGpuDevice* device = prDrawRendererDevice(renderer_);
        if (pixels.data != adopted_.data || pixels.extent.x != adopted_.extent.x ||
                pixels.extent.y != adopted_.extent.y) {
            release();
            PrGpuNativeTexture native{.kind = PrGpuNativeTextureKind_Pixels, .pixels = {pixels, PrGpuFormat_Bgra8}};
            PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Bgra8, pixels.extent,
                PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
            if (prGpuTextureAdopt(device, &native, &desc, nullptr, nullptr, &texture_) != PrStatus_Ok)
                return;
            adopted_ = pixels;
        }
        PrGpuCommands* commands = nullptr;
        if (!prGpuCommandsBegin(device, nullptr, &commands))
            return;
        PrDrawTarget target{.extent = pixels.extent, .format = PrPixelFormat_Bgra8, .commands = commands};
        if (prDrawFramePrepare(frame_, &play, &target) == PrStatus_Ok) {
            PrGpuSubresources all{};
            prGpuCommandsTextureBarrier(commands, texture_, all, PrGpuAccessFlag_ShaderRead,
                PrGpuAccessFlag_ColorAttachment);
            PrGpuPassDesc desc = prGpuPassDescColor(texture_, PrGpuLoad_Keep, PrColor{});
            PrGpuPass* pass = prGpuPassBegin(commands, &desc);
            prDrawFrameRender(frame_, pass, PrIVec2{0, 0});
            prGpuPassEnd(pass);
            prGpuCommandsTextureBarrier(commands, texture_, all, PrGpuAccessFlag_ColorAttachment,
                PrGpuAccessFlag_ShaderRead);
        }
        // The memory device runs the work when it is submitted.
        prGpuCommandsSubmit(commands);
    }

private:
    void release() {
        if (texture_.id != 0)
            prGpuTextureRelease(prDrawRendererDevice(renderer_), texture_);
        texture_ = PrGpuTexture{};
        adopted_ = PrPixels{};
    }

    PrDrawRenderer* renderer_;
    PrDrawFrame* frame_;
    PrGpuTexture texture_{};
    PrPixels adopted_{};
};

#if defined(COMPARE_DRAW_GPU)

// lib/draw's GPU renderer, rendering into a texture of the target's size, whose texels a render reads back only for
// images. Its plays draw the textures of its own device, which its own recording makes.
class PraxGpu {
public:
    PraxGpu(PrGpuDevice* device, Glyphs& glyphs) : device_(device), recording(device) {
        PrDrawExecutor* executor = nullptr;
        PrDrawRendererOptions options = glyphs.options(recording.textures);
        if (prDrawGpuCreate(device, nullptr, &executor) != PrStatus_Ok ||
                prDrawRendererCreate(executor, &options, &renderer_) != PrStatus_Ok)
            renderer_ = nullptr;
    }

    ~PraxGpu() {
        prDrawFrameDestroy(frame_);
        if (texture_.id != 0)
            prGpuTextureRelease(device_, texture_);
        prDrawRendererDestroy(renderer_);
    }

    bool ready() const { return renderer_ != nullptr; }

    // Renders the play over the canvas's color into the texture, and waits for the device. Returns the device's time
    // for the render, in milliseconds.
    double render(const PrDrawPlay& play, PrUVec2 extent, PrColor canvas) {
        if (texture_.id == 0 || extent_.x != extent.x || extent_.y != extent.y) {
            if (texture_.id != 0)
                prGpuTextureRelease(device_, texture_);
            PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Bgra8, extent,
                PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
            prGpuTextureCreate(device_, &desc, &texture_);
            extent_ = extent;
        }
        if (frame_ == nullptr)
            frame_ = prDrawFrameCreate(renderer_);
        PrGpuCommands* commands = nullptr;
        if (!prGpuCommandsBegin(device_, nullptr, &commands))
            return 0;
        PrDrawBeneath beneath{};
        beneath.color = canvas;
        PrDrawTarget target{.extent = extent, .format = PrPixelFormat_Bgra8, .commands = commands, .beneath = &beneath};
        if (prDrawFramePrepare(frame_, &play, &target) == PrStatus_Ok) {
            PrGpuSubresources all{};
            prGpuCommandsTextureBarrier(commands, texture_, all, PrGpuAccessFlag_ShaderRead,
                PrGpuAccessFlag_ColorAttachment);
            PrColor clear{canvas.r * canvas.a, canvas.g * canvas.a, canvas.b * canvas.a, canvas.a};
            PrGpuPassDesc desc = prGpuPassDescColor(texture_, PrGpuLoad_Clear, clear);
            PrGpuPass* pass = prGpuPassBegin(commands, &desc);
            prDrawFrameRender(frame_, pass, PrIVec2{0, 0});
            prGpuPassEnd(pass);
            prGpuCommandsTextureBarrier(commands, texture_, all, PrGpuAccessFlag_ColorAttachment,
                PrGpuAccessFlag_ShaderRead);
        }
        return gpuSubmitAndWait(commands) * 1000;
    }

    // Reads what the last render left in the texture into `pixels`.
    void read(PrPixels pixels) {
        gpuTextureRead(device_, texture_, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, pixels);
    }

private:
    PrGpuDevice* device_;
    PrDrawRenderer* PR_NULLABLE renderer_ = nullptr;
    PrDrawFrame* PR_NULLABLE frame_ = nullptr;
    PrGpuTexture texture_{};
    PrUVec2 extent_{};

public:
    Recording recording;
};

#endif

// Pixels of the target's size, premultiplied BGRA, and the canvas that each render starts from.
struct Target {
    PrUVec2 extent;
    std::vector<uint8_t> background;
    std::vector<uint8_t> pixels;

    Target(PrUVec2 size) : extent(size), background(size_t(size.x) * size.y * 4), pixels(background.size()) {}

    PrPixels view() { return PrPixels{pixels.data(), size_t(extent.x) * 4, extent}; }

    // Fills the background with the canvas's color, premultiplied.
    void setCanvas(PrColor color) {
        auto byte = [](float v) { return uint8_t(std::lround((v < 0 ? 0 : v > 1 ? 1 : v) * 255)); };
        float a = color.a < 0 ? 0 : color.a > 1 ? 1 : color.a;
        uint8_t pixel[4] = {byte(color.b * a), byte(color.g * a), byte(color.r * a), byte(a)};
        for (size_t i = 0; i < background.size(); i += 4)
            std::memcpy(&background[i], pixel, 4);
    }

    void clear() { std::memcpy(pixels.data(), background.data(), pixels.size()); }

    void render(Engine& engine, const PrDrawPlay& play) {
        clear();
        engine.render(play, view());
    }

    // Writes the pixels as a PNG.
    void write(const std::string& path) const {
        std::vector<uint8_t> rgba(pixels.size());
        harnessStraightRgba(PrPixelView{pixels.data(), size_t(extent.x) * 4, extent}, rgba.data());
        harnessWritePng(path.c_str(), PrPixelView{rgba.data(), size_t(extent.x) * 4, extent});
    }
};

// The memory device that the engines in memory render on, which outlives what is made on it.
struct MemoryDevice {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    ~MemoryDevice() { prGpuDeviceDestroy(device); }
};

// The engines in memory, by name: Prax's CPU renderer first, then each engine that draws through the walk. They draw
// what the recording on the memory device records.
struct Engines {
    MemoryDevice memory;
    Recording recording{memory.device};
    Glyphs glyphs;
    std::vector<std::pair<const char*, std::unique_ptr<Engine>>> all;

    Engines() {
        if (PrDrawRenderer* renderer = cpuRenderer(memory.device, glyphs, recording.textures))
            all.emplace_back("prax", std::make_unique<PraxCpu>(renderer));
        if (PrDrawRenderer* rasterizer = cpuRenderer(memory.device, glyphs, recording.textures))
            all.emplace_back("blend2d", createBlend2d(rasterizer));
#if defined(COMPARE_DRAW_COREGRAPHICS)
        if (PrDrawRenderer* rasterizer = cpuRenderer(memory.device, glyphs, recording.textures))
            all.emplace_back("coregraphics", createCoreGraphics(rasterizer));
#endif
    }

    Engine* PR_NULLABLE find(const std::string& name) {
        for (auto& [engineName, engine] : all)
            if (name == engineName)
                return engine.get();
        return nullptr;
    }
};

void writeRow(const char* engine, const std::string& name, const HarnessCounters& cost, uint32_t rasterized) {
    PrTextBuffer row{};
    prTextBufferAppend(&row, "{\"engine\": ");
    harnessWriteString(&row, engine);
    prTextBufferAppend(&row, ", \"name\": ");
    harnessWriteString(&row, name);
    harnessAppendFormat(&row, ", \"time\": %.9g, \"rasterized\": %u", cost.millis, rasterized);
    HarnessCounts counts{};
    harnessCountsAdd(&counts, "time", cost);
    harnessCountsWrite(&counts, &row);
    prTextBufferAppend(&row, "}");
    harnessWriteLine(prTextBufferView(&row));
    std::fflush(stdout);
    prTextBufferReset(&row);
}

bool wanted(const std::string& name, const std::vector<std::string>& words) {
    if (words.empty())
        return true;
    for (const std::string& word : words)
        if (name.find(word) != std::string::npos)
            return true;
    return false;
}

// The options of a run: the pixel ratio, the pages, and the directory that what each engine rendered is written to.
struct Options {
    float pixelRatio = 2;
    std::vector<std::string> pages;
    const char* PR_NULLABLE images = nullptr;
};

int speed(const Options& options, const std::vector<std::string>& words) {
    Engines engines;
    Pages pages;
#if defined(COMPARE_DRAW_GPU)
    PrGpuDevice* device = nullptr;
    gpuDeviceCreate(PrGpuBackend_Default, nullptr, &device);
    std::unique_ptr<PraxGpu> gpu = device != nullptr ? std::make_unique<PraxGpu>(device, engines.glyphs) : nullptr;
    if (gpu != nullptr && !gpu->ready())
        gpu.reset();
#endif
    int status = 0;
    for (const Case& c : allCases(options.pages)) {
        if (!wanted(c.name, words))
            continue;
        PrUVec2 extent = c.extent(options.pixelRatio);
        Target target(extent);
        PrDrawPlay play{};
        PrColor canvas{};
        if (!engines.recording.record(c, options.pixelRatio, pages, &play, &canvas)) {
            status = 1;
            continue;
        }
        target.setCanvas(canvas);
        for (auto& [name, engine] : engines.all) {
            HarnessCounters cost = harnessMeasure([&] { target.render(*engine, play); });
            writeRow(name, c.name, cost, engine->rasterized());
            if (options.images != nullptr)
                target.write(std::string(options.images) + "/" + c.name + " - " + name + ".png");
        }
        engines.recording.trim();
#if defined(COMPARE_DRAW_GPU)
        PrDrawPlay onDevice{};
        if (gpu != nullptr && gpu->recording.record(c, options.pixelRatio, pages, &onDevice, &canvas)) {
            // The first render compiles pipelines and fills caches, so the device's time is the mean of the others.
            double gpuMillis = 0;
            uint32_t renders = 0;
            HarnessCounters cost = harnessMeasure([&] {
                double spent = gpu->render(onDevice, extent, canvas);
                if (renders++ != 0)
                    gpuMillis += spent;
            });
            cost.gpu = renders > 1 ? gpuMillis / (renders - 1) : 0;
            writeRow("prax-gpu", c.name, cost, 0);
            if (options.images != nullptr) {
                gpu->read(target.view());
                target.write(std::string(options.images) + "/" + c.name + " - prax-gpu.png");
            }
            gpu->recording.trim();
        }
#endif
    }
#if defined(COMPARE_DRAW_GPU)
    gpu.reset();
    prGpuDeviceDestroy(device);
#endif
    return status;
}

// Reduces premultiplied BGRA pixels to cells of kCell by kCell pixels, each the mean of the pixels that it holds.
std::vector<int> reduce(const Target& target) {
    uint32_t columns = (target.extent.x + kCell - 1) / kCell;
    uint32_t rows = (target.extent.y + kCell - 1) / kCell;
    std::vector<uint32_t> sums(size_t(columns) * rows * 4);
    std::vector<uint32_t> counts(size_t(columns) * rows);
    for (uint32_t y = 0; y < target.extent.y; ++y) {
        const uint8_t* row = target.pixels.data() + size_t(y) * target.extent.x * 4;
        for (uint32_t x = 0; x < target.extent.x; ++x) {
            size_t cell = size_t(y / kCell) * columns + x / kCell;
            for (int k = 0; k < 4; ++k)
                sums[cell * 4 + k] += row[x * 4 + k];
            ++counts[cell];
        }
    }
    std::vector<int> cells(sums.size());
    for (size_t i = 0; i < sums.size(); ++i)
        cells[i] = int((sums[i] + counts[i / 4] / 2) / counts[i / 4]);
    return cells;
}

int agree(const Options& options, const std::vector<std::string>& keys, bool list) {
    Engines engines;
    Pages pages;
    std::vector<Case> cases = allCases(options.pages);
    if (list) {
        for (auto& [name, engine] : engines.all) {
            if (std::strcmp(name, "prax") == 0)
                continue;
            for (const Case& c : cases)
                std::printf("%s/%s\n", name, c.name.c_str());
        }
        return 0;
    }
    Engine* prax = engines.find("prax");
    for (const std::string& key : keys) {
        size_t slash = key.find('/');
        std::string engineName = key.substr(0, slash);
        std::string caseName = slash == std::string::npos ? "" : key.substr(slash + 1);
        Engine* engine = engines.find(engineName);
        const Case* found = nullptr;
        for (const Case& c : cases)
            if (c.name == caseName)
                found = &c;
        PrTextBuffer line{};
        PrDrawPlay play{};
        PrColor canvas{};
        if (engine == nullptr || found == nullptr || prax == nullptr) {
            prTextBufferAppend(&line, "{\"ok\": false, \"detail\": \"no such case\"}");
        } else if (!engines.recording.record(*found, options.pixelRatio, pages, &play, &canvas)) {
            prTextBufferAppend(&line, "{\"ok\": false, \"detail\": \"the page did not load\"}");
        } else {
            PrUVec2 extent = found->extent(options.pixelRatio);
            Target ours(extent);
            Target theirs(extent);
            ours.setCanvas(canvas);
            theirs.setCanvas(canvas);
            ours.render(*prax, play);
            theirs.render(*engine, play);
            engines.recording.trim();
            if (options.images != nullptr) {
                std::string stem = std::string(options.images) + "/" + found->name;
                ours.write(stem + " - prax.png");
                theirs.write(stem + " - " + engineName + ".png");
            }
            std::vector<int> a = reduce(ours);
            std::vector<int> b = reduce(theirs);
            uint32_t columns = (extent.x + kCell - 1) / kCell;
            uint32_t differ = 0;
            int worst = 0;
            size_t at = 0;
            for (size_t i = 0; i < a.size(); i += 4) {
                int most = 0;
                for (int k = 0; k < 4; ++k)
                    most = std::max(most, std::abs(a[i + k] - b[i + k]));
                if (most > kCellTolerance)
                    ++differ;
                if (most > worst) {
                    worst = most;
                    at = i / 4;
                }
            }
            char detail[160];
            std::snprintf(detail, sizeof(detail),
                "%u of %zu cells of %ux%u pixels differ by more than %d; the most, %d, at (%u, %u); %u rasterized",
                differ, a.size() / 4, kCell, kCell, kCellTolerance, worst, uint32_t(at % columns) * kCell,
                uint32_t(at / columns) * kCell, engine->rasterized());
            prTextBufferAppend(&line, differ == 0 ? "{\"ok\": true, \"detail\": " : "{\"ok\": false, \"detail\": ");
            harnessWriteString(&line, detail);
            prTextBufferAppend(&line, "}");
        }
        harnessWriteLine(prTextBufferView(&line));
        std::fflush(stdout);
        prTextBufferReset(&line);
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    setDrawingFiles(systemFiles(), programResources());
    Options options;
    bool agreement = false;
    bool list = false;
    std::vector<std::string> words;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--pixel-ratio") == 0 && i + 1 < argc)
            options.pixelRatio = std::strtof(argv[++i], nullptr);
        else if (std::strcmp(argv[i], "--images") == 0 && i + 1 < argc)
            options.images = argv[++i];
        else if (std::strcmp(argv[i], "--page") == 0 && i + 1 < argc)
            options.pages.push_back(argv[++i]);
        else if (std::strcmp(argv[i], "--agree") == 0)
            agreement = true;
        else if (std::strcmp(argv[i], "--list") == 0)
            list = true;
        else
            words.push_back(argv[i]);
    }
    int status = agreement ? agree(options, words, list) : speed(options, words);
    scenes::scenesClose();
    releaseDrawings();
    return status;
}
