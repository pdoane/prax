// A minimal client of lib/draw for ./dev.sh size draw: it records a small drawing into a picture and renders it once,
// with the executor that the build names. PR_DRAW_SIZE_GPU renders on the platform's GPU device with the renderer that
// the selector creates for it, as a client of a window does, and PR_DRAW_SIZE_CPU with the CPU executor on a memory
// device, which a program creates itself. Every client records the same drawing, so the difference between two clients
// is what their executors and devices add. PR_DRAW_SIZE_EMOJI also draws color emoji from bitmap strikes, with a glyph
// decoder of bitmap glyphs and a PNG codec and nothing of lib/svg, from the font file that the first argument names, as
// a client that shows emoji does. Exits with a nonzero status if the render fails.

#include "pr/draw.h"
#include "pr/draw_picture.h"
#include "pr/draw_renderer.h"
#include "pr/draw_renderer_backend.h"
#include "pr/gpu.h"
#include "pr/path.h"

#if defined(PR_DRAW_SIZE_GPU)
#include "pr/draw_select.h"
#if defined(__APPLE__)
#include "pr/gpu_metal.h"
#elif defined(_WIN32)
#include "pr/gpu_d3d12.h"
#else
#include "pr/gpu_vulkan.h"
#endif
#elif defined(PR_DRAW_SIZE_CPU)
#include "pr/draw_cpu.h"
#include "pr/gpu_memory.h"
#else
#error "a draw size client names its executor"
#endif

#if defined(PR_DRAW_SIZE_EMOJI)
#include "pr/compress_deflate.h"
#include "pr/draw_glyph_bitmap.h"
#include "pr/font.h"
#include "pr/image_png.h"
#include "pr/texture_cache.h"

#include <cstdio>
#endif

#include <vector>

namespace {

constexpr PrUVec2 kExtent = {256, 256};

// The options of the renderer: with PR_DRAW_SIZE_EMOJI, the glyph decoders, which draw the images of bitmap glyphs.
PrDrawRendererOptions gOptions = prDrawRendererOptionsDefault();

void fill(PrDrawRecorder* recorder, PrDrawGeometry geometry, PrDrawPaint paint) {
    prDrawShape(recorder, geometry, paint);
}

// Records the drawing: shapes, a path filled and stroked, a gradient, and a run of the font's glyphs if there is one.
const PrDrawPicture* record(PrPath* path, const PrFont* PR_NULLABLE font) {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    fill(recorder, prDrawGeometryRect(PrRect{0, 0, 256, 256}), {.color = PR_COLOR16(1, 1, 1, 1)});
    PrCorner corner{{12, 12}, 1};
    PrCornerRect card{{16, 16, 112, 80}, {corner, corner, corner, corner}};
    fill(recorder, prDrawGeometryCornerRect(card), {.color = PR_COLOR16(0.2f, 0.4f, 0.9f, 1)});
    fill(recorder, prDrawGeometryEllipse(PrVec2{192, 56}, PrVec2{40, 28}), {.color = PR_COLOR16(0.9f, 0.3f, 0.2f, 0.8f)});
    PrDrawColorStop stops[] = {
        {.offset = 0, .color = PR_COLOR16(1, 0.8f, 0.1f, 1)},
        {.offset = 1, .color = PR_COLOR16(0.1f, 0.6f, 0.4f, 1)},
    };
    PrDrawBrush gradient = prDrawBrushLinear(PrVec2{16, 112}, PrVec2{240, 240}, stops, 2);
    fill(recorder, prDrawGeometryRect(PrRect{16, 112, 224, 128}), {.brush = &gradient});
    prPathMoveTo(path, PrVec2{40, 220});
    prPathCubicTo(path, PrVec2{80, 120}, PrVec2{170, 260}, PrVec2{220, 140});
    prPathLineTo(path, PrVec2{220, 230});
    prPathClose(path);
    PrDrawGeometry shape = prDrawGeometryPath(path, PrPathFillRule_NonZero);
    fill(recorder, shape, {.color = PR_COLOR16(0.3f, 0.1f, 0.5f, 0.7f)});
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 3;
    fill(recorder, shape, {.color = PR_COLOR16(0, 0, 0, 1), .stroke = &stroke});
    if (font != nullptr) {
        PrFontGlyph glyphs[3];
        const uint32_t codePoints[] = {0x1F600, 0x1F389, 0x2764};
        for (uint32_t i = 0; i < 3; ++i)
            glyphs[i] = PrFontGlyph{prFontCodePointGlyph(font, codePoints[i]), PrVec2{24 + 72 * float(i), 240}};
        PrFontGlyphRun run{.font = font, .size = 48, .glyphs = glyphs, .glyphCount = 3};
        prDrawGlyphs(recorder, &run, PrVec2{0, 0}, PrDrawPaint{.color = PR_COLOR16(0, 0, 0, 1)});
    }
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    prDrawRecorderDestroy(recorder);
    return picture;
}

#if defined(PR_DRAW_SIZE_GPU)

PrGpuDevice* createDevice() {
#if defined(__APPLE__)
    return prGpuMetalCreate(nullptr);
#elif defined(_WIN32)
    return prGpuD3d12Create(nullptr);
#else
    return prGpuVulkanCreate(nullptr);
#endif
}

// Renders the picture into a texture of the device, as a host renders a frame, and waits for the device.
PrStatus render(PrGpuDevice* device, const PrDrawPicture* picture) {
    PrDrawRenderer* renderer = nullptr;
    PrStatus status = prDrawRendererCreateForDevice(device, &gOptions, &renderer);
    PrGpuTexture texture{};
    if (status == PrStatus_Ok) {
        PrGpuTextureDesc desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_Bgra8), kExtent,
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        status = prGpuTextureCreate(device, &desc, &texture);
    }
    PrGpuCommands* commands = nullptr;
    if (status == PrStatus_Ok && !prGpuCommandsBegin(device, nullptr, &commands))
        status = PrStatus_Lost;
    PrDrawFrame* frame = status == PrStatus_Ok ? prDrawFrameCreate(renderer) : nullptr;
    if (status == PrStatus_Ok) {
        PrDrawPlay play{.picture = picture};
        PrDrawTarget target{.extent = kExtent, .format = PrPixelFormat_Bgra8, .commands = commands};
        status = prDrawFramePrepare(frame, &play, &target);
        if (status == PrStatus_Ok) {
            PrGpuSubresources all{};
            prGpuCommandsTextureBarrier(commands, texture, all, PrGpuAccessFlag_ShaderRead,
                PrGpuAccessFlag_ColorAttachment);
            PrGpuPassDesc pass = prGpuPassDescColor(texture, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
            PrGpuPass* encoder = prGpuPassBegin(commands, &pass);
            prDrawFrameRender(frame, encoder, PrIVec2{0, 0});
            prGpuPassEnd(encoder);
            prGpuCommandsTextureBarrier(commands, texture, all, PrGpuAccessFlag_ColorAttachment,
                PrGpuAccessFlag_ShaderRead);
        }
        prGpuDeviceWait(device, prGpuCommandsSubmit(commands));
    }
    prDrawFrameDestroy(frame);
    if (texture.id != 0)
        prGpuTextureRelease(device, texture);
    prDrawRendererDestroy(renderer);
    return status;
}

#else

PrGpuDevice* createDevice() {
    return prGpuMemoryCreate(nullptr);
}

// Renders the picture into pixels in memory.
PrStatus render(PrGpuDevice* device, const PrDrawPicture* picture) {
    PrDrawExecutor* executor = nullptr;
    PrDrawRenderer* renderer = nullptr;
    PrStatus status = prDrawCpuCreate(device, nullptr, &executor);
    if (status == PrStatus_Ok)
        status = prDrawRendererCreate(executor, &gOptions, &renderer);
    if (status == PrStatus_Ok) {
        std::vector<uint8_t> pixels(size_t(kExtent.x) * kExtent.y * 4);
        PrDrawPlay play{.picture = picture};
        status = prDrawRendererRenderPixels(renderer, &play, PrPixels{pixels.data(), size_t(kExtent.x) * 4, kExtent},
            PrPixelFormat_Bgra8);
    }
    prDrawRendererDestroy(renderer);
    return status;
}

#endif

#if defined(PR_DRAW_SIZE_EMOJI)

// Returns the font of the file at `path`, or null if it does not open.
const PrFont* PR_NULLABLE openFont(const char* path) {
    std::FILE* file = std::fopen(path, "rb");
    if (file == nullptr)
        return nullptr;
    std::vector<uint8_t>* bytes = new std::vector<uint8_t>();
    uint8_t chunk[4096];
    for (size_t read; (read = std::fread(chunk, 1, sizeof(chunk), file)) != 0;)
        bytes->insert(bytes->end(), chunk, chunk + read);
    std::fclose(file);
    const PrBlob* blob = prBlobCreate(PrByteView{bytes->data(), bytes->size()},
        [](void* context, PrByteView) { delete static_cast<std::vector<uint8_t>*>(context); }, bytes);
    const PrFont* font = nullptr;
    PrStatus status = prFontCreate(blob, 0, nullptr, &font);
    prBlobRelease(blob);
    return status == PrStatus_Ok ? font : nullptr;
}

#endif

} // namespace

int main(int argc, char** argv) {
    PrGpuDevice* device = createDevice();
    if (device == nullptr)
        return 1;
    PrStatus status = prGpuDeviceIsReady(device) ? prGpuDeviceLostStatus(device) : PrStatus_NotSupported;
    const PrFont* font = nullptr;
#if defined(PR_DRAW_SIZE_EMOJI)
    // Color emoji: PNG images in bitmap strikes, which a glyph decoder of bitmap glyphs draws.
    PrCompressCodec* deflate = prCompressDeflateCreate();
    PrCompressCodecSet* compress = prCompressCodecSetCreate(&deflate, 1);
    PrImageCodec* png = prImagePngCreate(compress);
    PrImageCodecSet* images = prImageCodecSetCreate(&png, 1);
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(device);
    PrTextureCache* textures = prTextureCacheCreate(&texturesDesc);
    PrDrawGlyphDecoder* bitmap = prDrawGlyphBitmapCreate(images, textures);
    PrDrawGlyphDecoderSet* glyphs = prDrawGlyphDecoderSetCreate(&bitmap, 1);
    gOptions.glyphDecoders = glyphs;
    font = argc > 1 ? openFont(argv[1]) : nullptr;
#else
    (void)argc;
    (void)argv;
#endif
    PrPath* path = prPathCreate();
    const PrDrawPicture* picture = record(path, font);
    if (status == PrStatus_Ok)
        status = render(device, picture);
    prDrawPictureRelease(picture);
    prPathDestroy(path);
#if defined(PR_DRAW_SIZE_EMOJI)
    prFontRelease(font);
    prDrawGlyphDecoderSetDestroy(glyphs);
    prTextureCacheDestroy(textures);
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
#endif
    prGpuDeviceDestroy(device);
    return status == PrStatus_Ok ? 0 : 1;
}
