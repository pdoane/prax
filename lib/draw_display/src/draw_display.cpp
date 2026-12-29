// Displays: the display shader and presenters (draw_display.h).

#include "pr/draw_display.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/color_space.h"
#include "pr/float16.h"
#include "pr/image.h"
#include "pr/raw_array.h"

#include "draw_display/src/kDrawDisplayShaders.h"

namespace pr_impl {

// The display shader's pipeline for targets of one format.
struct DrawDisplayPipeline {
    PrGpuFormat format;
    PrGpuPipeline pipeline;     // zero if the device could not create it
};

// The display shader on a device (PrDrawDisplay).
struct DrawDisplay {
    PrGpuDevice* device;

    // The shader library, created for the first frame that needs mapping, and whether its creation was attempted. It
    // stays null on a device that takes none of the shaders.
    PrGpuShaderLibrary* PR_NULLABLE library;
    bool loaded;

    RawArray<DrawDisplayPipeline> pipelines;

    // The most OKLCH chroma that each gamut that the shader maps into (kGamuts) holds at each lightness and hue, in
    // red, as half floats: a column for each hue and a row for each lightness from 0 to 1.
    PrGpuTexture tables[3];
};

// A presenter (PrDrawDisplayPresenter). `mapped` is the half-float texture that frames render into while the swap chain
// needs mapping (prDrawDisplayRender). `capture` and `captureContext` belong to the latest capture request.
struct DrawPresenter {
    PrDrawRenderer* renderer;
    PrDrawDisplay* display;
    PrGpuSwapChain* swapChain;
    PrDrawFrame* frame;
    PrGpuTexture mapped;
    PrDrawDisplayCaptureFn PR_NULLABLE capture;
    void* PR_NULLABLE captureContext;
    const PrClock* PR_NULLABLE clock;
    PrDrawDisplayPresentTimes times;    // of the frame since the last wait
};

namespace {

// The gamuts that the shader maps into, which index DrawDisplay::tables.
constexpr PrColorSpace kGamuts[3] = {PrColorSpace_Srgb, PrColorSpace_DisplayP3, PrColorSpace_Rec2020};

// The extent of a gamut's table (DrawDisplay::tables): its hues and its lightnesses.
constexpr uint32_t kTableHues = 256;
constexpr uint32_t kTableLightnesses = 64;

// How the shader encodes the colors that it writes, numbered as the shader numbers them.
enum {
    DisplayOutput_Encoded,      // scRGB
    DisplayOutput_Linear,       // linear scRGB
    DisplayOutput_Pq,           // Rec. 2020's primaries, encoded with PQ
};
typedef uint32_t DisplayOutput;

// What the shader converts a frame with, laid out as the shader declares it. Each matrix is three rows of a float4,
// whose last element is unused.
struct DisplayArguments {
    float toGamut[3][4];        // from linear sRGB to the linear channels of the display's gamut
    float fromGamut[3][4];      // from the linear channels of the display's gamut to linear sRGB
    float toOutput[3][4];       // Pq: from linear sRGB to the linear channels of Rec. 2020
    float limit;                // the display's headroom, at least 1
    DisplayOutput output;
    float white;                // SDR white in the output's linear values (PrDrawDisplayDesc::sdrWhite)
    uint32_t _pad;
};
static_assert(kDrawDisplayShadersUniformBytes == 0 || sizeof(DisplayArguments) == kDrawDisplayShadersUniformBytes);

// Returns the gamut of kGamuts that the shader maps into for a display with the primaries of `gamut`: sRGB, Display P3,
// or Rec. 2020 for any other, which is the widest.
PrColorSpace mappedGamut(PrColorSpace gamut) {
    switch (gamut) {
        case PrColorSpace_Srgb:
        case PrColorSpace_SrgbLinear: return PrColorSpace_Srgb;
        case PrColorSpace_DisplayP3:
        case PrColorSpace_DisplayP3Linear: return PrColorSpace_DisplayP3;
        default: return PrColorSpace_Rec2020;
    }
}

// Returns the linear-light form of a gamut of kGamuts.
PrColorSpace linearGamut(PrColorSpace gamut) {
    if (gamut == PrColorSpace_Srgb)
        return PrColorSpace_SrgbLinear;
    return gamut == PrColorSpace_DisplayP3 ? PrColorSpace_DisplayP3Linear : PrColorSpace_Rec2100Linear;
}

// Writes the rows of the matrix from the RGB space `from` to `to`, both in linear light.
void writeMatrix(PrColorSpace from, PrColorSpace to, float rows[3][4]) {
    for (uint32_t column = 0; column < 3; ++column) {
        double in[3] = {column == 0 ? 1.0 : 0.0, column == 1 ? 1.0 : 0.0, column == 2 ? 1.0 : 0.0};
        double out[3];
        prColorConvert(from, to, in, out);
        for (uint32_t row = 0; row < 3; ++row)
            rows[row][column] = float(out[row]);
    }
    for (uint32_t row = 0; row < 3; ++row)
        rows[row][3] = 0;
}

// Returns the table of the most chroma that the gamut holds, or zero if the device cannot create it.
PrGpuTexture createTable(PrGpuDevice* device, PrColorSpace gamut) {
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba16F, PrUVec2{kTableHues, kTableLightnesses},
        PrGpuTextureUsageFlag_Sampled);
    desc.name = "display gamut";
    PrGpuTexture table{};
    if (prGpuTextureCreate(device, &desc, &table) != PrStatus_Ok)
        return PrGpuTexture{};
    RawArray<PrFloat16> texels;
    texels.resize(kTableHues * kTableLightnesses * 4);
    for (uint32_t y = 0; y < kTableLightnesses; ++y) {
        float lightness = float(y) / float(kTableLightnesses - 1);
        for (uint32_t x = 0; x < kTableHues; ++x) {
            float hue = 360.0f * float(x) / float(kTableHues);
            texels.data[(y * kTableHues + x) * 4] = prFloat16FromFloat(prColorGamutMaxChroma(gamut, lightness, hue));
        }
    }
    PrPixelView view{
        reinterpret_cast<const uint8_t*>(texels.data), size_t(kTableHues) * 8,
        {kTableHues, kTableLightnesses},
    };
    prGpuTextureWrite(device, table, PrIVec2{0, 0}, view);
    texels.reset();
    return table;
}

// The step, in target pixels, that the half-float texture's extent is rounded up to, so that resizing a window does not
// recreate the texture at every frame.
constexpr uint32_t kMappedGranularity = 256;

// Creates the shader library and the gamut tables on first use. Returns false if the device takes none of the shaders.
bool load(DrawDisplay* display) {
    if (!display->loaded) {
        display->loaded = true;
        PrGpuShaderLibrary* library = nullptr;
        if (prGpuShaderLibraryCreate(display->device, kDrawDisplayShaders, sizeof(kDrawDisplayShaders), &library) !=
                PrStatus_Ok)
            return false;
        display->library = library;
        for (uint32_t i = 0; i < 3; ++i)
            display->tables[i] = createTable(display->device, kGamuts[i]);
    }
    return display->library != nullptr;
}

// Returns the pipeline for targets of `format`, created the first time that a frame of the format is prepared or drawn
// into: deferred when a prepare asks for it, so that it compiles with the renderer's. Returns zero if the device cannot
// create it.
PrGpuPipeline pipelineFor(DrawDisplay* display, PrGpuFormat format, bool deferred) {
    for (const DrawDisplayPipeline& held : display->pipelines) {
        if (held.format == format)
            return held.pipeline;
    }
    PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(display->library);
    desc.vertex = "wholeVertex";
    desc.fragment = "convertPixel";
    desc.formats.colorCount = 1;
    desc.formats.color[0] = format;
    desc.name = "display";
    desc.deferred = deferred;
    PrGpuPipeline pipeline{};
    prGpuPipelineCreateGraphics(display->device, &desc, &pipeline);
    display->pipelines.push(DrawDisplayPipeline{.format = format, .pipeline = pipeline});
    return pipeline;
}

// Returns true if lib/draw's colors can render directly into a swap chain's texture that `info` describes: 8-bit sRGB
// that the format does not encode, so that the renderer's encoded values are stored as they are.
bool rendersDirectly(PrGpuSwapChainInfo info) {
    return info.space == PrColorSpace_Srgb && (info.format == PrGpuFormat_Bgra8 || info.format == PrGpuFormat_Rgba8);
}

// Returns the space of the values that the shader writes into a swap chain's texture that `info` describes. A format
// that encodes sRGB takes linear values.
PrColorSpace writtenSpace(PrGpuSwapChainInfo info) {
    if (info.space == PrColorSpace_Srgb && prGpuFormatIsSrgb(info.format))
        return PrColorSpace_SrgbLinear;
    return info.space;
}

// Passes the texels of a captured frame to the presenter's capture.
void captured(void* PR_NULLABLE context, PrPixelView texels, PrGpuSwapChainInfo info) {
    DrawPresenter* presenter = static_cast<DrawPresenter*>(context);
    if (presenter->capture != nullptr)
        prDrawDisplayCaptureConvert(texels, info, presenter->capture, presenter->captureContext);
}

// Returns the time on the presenter's clock, or none without one.
PrClockTime presenterNow(const DrawPresenter* presenter) {
    return presenter->clock != nullptr ? prClockNow(presenter->clock) : prClockTimeNone();
}

// Returns the milliseconds from `since` until now on the presenter's clock, or 0 without one.
double presenterSince(const DrawPresenter* presenter, PrClockTime since) {
    return presenter->clock != nullptr ? prClockNow(presenter->clock) - since : 0;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrDrawDisplay : DrawDisplay {};
struct PrDrawDisplayPresenter : DrawPresenter {};

PrDrawDisplay* prDrawDisplayCreate(PrGpuDevice* device) {
    PrDrawDisplay* display = allocZeroed<PrDrawDisplay>();
    display->device = device;
    return display;
}

void prDrawDisplayDestroy(PrDrawDisplay* PR_NULLABLE display) {
    if (display == nullptr)
        return;
    for (PrGpuTexture table : display->tables)
        prGpuTextureRelease(display->device, table);
    for (const DrawDisplayPipeline& held : display->pipelines)
        prGpuPipelineRelease(display->device, held.pipeline);
    display->pipelines.reset();
    prGpuShaderLibraryDestroy(display->library);
    prMemoryFree(display);
}

void prDrawDisplayDraw(PrDrawDisplay* display, PrGpuPass* pass, PrGpuTexture source, const PrDrawDisplayDesc* desc) {
    if (!load(display))
        return;
    PrColorSpace gamut = mappedGamut(desc->gamut);
    uint32_t index = gamut == PrColorSpace_Srgb ? 0 : gamut == PrColorSpace_DisplayP3 ? 1 : 2;
    PrGpuPipeline pipeline = pipelineFor(display, prGpuPassFormats(pass).color[0], false);
    if (pipeline.id == 0 || display->tables[index].id == 0)
        return;
    // A pipeline that a prepare asked for compiles until the prepare finds it ready, or waits for it.
    if (prGpuPipelineWait(display->device, pipeline) != PrGpuPipelineState_Ready)
        return;
    DisplayArguments arguments{};
    writeMatrix(PrColorSpace_SrgbLinear, linearGamut(gamut), arguments.toGamut);
    writeMatrix(linearGamut(gamut), PrColorSpace_SrgbLinear, arguments.fromGamut);
    writeMatrix(PrColorSpace_SrgbLinear, PrColorSpace_Rec2100Linear, arguments.toOutput);
    arguments.limit = desc->headroom > 1 ? desc->headroom : 1;
    if (desc->target == PrColorSpace_Rec2100Pq)
        arguments.output = DisplayOutput_Pq;
    else if (desc->target == PrColorSpace_SrgbLinear)
        arguments.output = DisplayOutput_Linear;
    else
        arguments.output = DisplayOutput_Encoded;
    PR_ASSERT(desc->sdrWhite > 0);
    arguments.white = desc->sdrWhite;
    PrGpuCommands* commands = prGpuPassCommands(pass);
    prGpuCommandsSetPipeline(commands, pipeline);
    prGpuCommandsSetTexture(commands, 0, source, PrGpuSampler{});
    prGpuCommandsSetTexture(commands, 1, display->tables[index], PrGpuSampler{});
    prGpuCommandsSetUniforms(commands, &arguments, sizeof(arguments));
    prGpuPassDraw(pass, 3, 1, 0, 0);
}

PrStatus prDrawDisplayPrepare(PrDrawDisplay* display, PrDrawFrame* frame, PrGpuCommands* commands,
        PrGpuSwapChainInfo info, const PrDrawDisplayPresentDesc* desc) {
    bool direct = rendersDirectly(info);
    PrGpuPipeline pipeline{};
    PrPixelFormat format = PrPixelFormat_RgbaF16;
    if (direct) {
        prGpuFormatToPixelFormat(info.format, &format);
    } else {
        if (!load(display))
            return PrStatus_NotSupported;
        // The display's pipeline compiles together with those that the renderer asks for.
        pipeline = pipelineFor(display, info.format, true);
    }
    PrStatus status = PrStatus_Ok;
    if (desc->play != nullptr) {
        // What lies beneath the play is the clear color, which backdrops read.
        PrDrawBeneath beneath{.kind = PrDrawBeneathKind_Color, .color = desc->clear};
        PrDrawTarget drawn{
            .extent = desc->extent,
            .format = format,
            .commands = commands,
            .beneath = &beneath,
            .times = desc->times,
            .timesContext = desc->timesContext,
        };
        status = prDrawFramePrepare(frame, desc->play, &drawn);
    }
    if (status != PrStatus_Ok || pipeline.id == 0)
        return status;
    PrGpuPipelineState state = prGpuPipelineState(display->device, pipeline);
    bool waits = prDrawFrameWaits(frame) && (prGpuDeviceInfo(display->device).features & PrGpuFeatureFlag_PipelineWait) != 0;
    if (state == PrGpuPipelineState_Compiling && waits)
        state = prGpuPipelineWait(display->device, pipeline);
    return state == PrGpuPipelineState_Compiling ? PrStatus_Pending : PrStatus_Ok;
}

PrStatus prDrawDisplayRender(PrDrawDisplay* display, PrDrawFrame* frame, PrGpuTexture* mapped, PrGpuCommands* commands,
        PrGpuTexture color, PrGpuSwapChainInfo info, const PrDrawDisplayPresentDesc* desc) {
    PrGpuSubresources all{};
    PrGpuTexture target = color;
    bool direct = rendersDirectly(info);
    if (direct) {
        prGpuTextureRelease(display->device, *mapped);
        *mapped = PrGpuTexture{};
    } else {
        PrUVec2 held{alignUp(desc->extent.x, kMappedGranularity), alignUp(desc->extent.y, kMappedGranularity)};
        PrGpuTextureDesc mappedDesc = prGpuTextureDesc2d(PrGpuFormat_Rgba16F, held,
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        mappedDesc.name = "display frame";
        PrStatus status = prGpuTextureEnsure(display->device, &mappedDesc, mapped);
        if (status != PrStatus_Ok)
            return status;
        target = *mapped;
    }
    // The previous frame's mapping read the texture, and this frame overwrites it.
    PrGpuAccessFlags before = direct ? PrGpuAccessFlag_Discard : PrGpuAccessFlag_FragmentRead | PrGpuAccessFlag_Discard;
    prGpuCommandsTextureBarrier(commands, target, all, before, PrGpuAccessFlag_ColorAttachment);
    // The target holds premultiplied colors.
    PrColor clear = prColorFromColor16(desc->clear);
    PrColor premultiplied{clear.r * clear.a, clear.g * clear.a, clear.b * clear.a, clear.a};
    PrGpuPassDesc passDesc = prGpuPassDescColor(target, PrGpuLoad_Clear, premultiplied);
    PrGpuPass* pass = prGpuPassBegin(commands, &passDesc);
    if (desc->play != nullptr)
        prDrawFrameRender(frame, pass, PrIVec2{0, 0});
    prGpuPassEnd(pass);
    if (!direct) {
        prGpuCommandsTextureBarrier(commands, target, all, PrGpuAccessFlag_ColorAttachment,
            PrGpuAccessFlag_FragmentRead);
        prGpuCommandsTextureBarrier(commands, color, all, PrGpuAccessFlag_Discard, PrGpuAccessFlag_ColorAttachment);
        PrGpuPassDesc shown = prGpuPassDescColor(color, PrGpuLoad_Discard, PrColor{});
        PrGpuPass* mapping = prGpuPassBegin(commands, &shown);
        // Only an HDR swap chain shows colors brighter than SDR white.
        bool hdr = info.intent == PrGpuSwapChainIntent_Hdr;
        PrDrawDisplayDesc mappedTo{
            .target = writtenSpace(info),
            .headroom = hdr ? desc->display.headroom : 1,
            .gamut = desc->display.gamut,
            .sdrWhite = prGpuSdrWhite(info, desc->display.sdrWhite),
        };
        prDrawDisplayDraw(display, mapping, target, &mappedTo);
        prGpuPassEnd(mapping);
    }
    prGpuCommandsTextureBarrier(commands, color, all, PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_Present);
    if (desc->done != nullptr)
        prGpuCommandsOnDone(commands, desc->done, desc->doneContext);
    return PrStatus_Ok;
}

PrStatus prDrawDisplayPresenterCreate(const PrDrawDisplayPresenterDesc* desc,
        PrDrawDisplayPresenter* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrGpuDevice* device = prDrawRendererDevice(desc->renderer);
    PR_ASSERT(device == desc->display->device);
    PrGpuSwapChain* swapChain = nullptr;
    PrStatus status = prGpuSwapChainCreate(device, desc->surface, &desc->swapChain, &swapChain);
    if (status != PrStatus_Ok)
        return status;
    PrDrawDisplayPresenter* presenter = allocZeroed<PrDrawDisplayPresenter>();
    presenter->renderer = desc->renderer;
    presenter->display = desc->display;
    presenter->swapChain = swapChain;
    presenter->clock = desc->clock;
    // A presenter's thread goes on with its events while pipelines compile, and shows the frame before meanwhile.
    presenter->frame = prDrawFrameCreate(desc->renderer);
    prDrawFrameSetWaits(presenter->frame, false);
    *out = presenter;
    return PrStatus_Ok;
}

void prDrawDisplayPresenterDestroy(PrDrawDisplayPresenter* PR_NULLABLE presenter) {
    if (presenter == nullptr)
        return;
    prGpuSwapChainDestroy(presenter->swapChain);
    prGpuTextureRelease(presenter->display->device, presenter->mapped);
    prDrawFrameDestroy(presenter->frame);
    prMemoryFree(presenter);
}

void prDrawDisplayPresenterWait(PrDrawDisplayPresenter* presenter) {
    PrClockTime began = presenterNow(presenter);
    prGpuSwapChainWait(presenter->swapChain);
    presenter->times = PrDrawDisplayPresentTimes{.wait = presenterSince(presenter, began)};
}

PrStatus prDrawDisplayPresenterPresent(PrDrawDisplayPresenter* presenter, const PrDrawDisplayPresentDesc* desc) {
    PrGpuCommands* commands = nullptr;
    if (!prGpuCommandsBegin(presenter->display->device, nullptr, &commands))
        return PrStatus_InvalidState;
    PrGpuSwapChainInfo info = prGpuSwapChainInfo(presenter->swapChain);
    // The swap chain's frame is acquired only for a frame that renders, so that it shows the frame before while the
    // prepare is Pending. A frame that presents nothing still submits its commands: what the prepare recorded serves
    // the next one.
    PrStatus status = prDrawDisplayPrepare(presenter->display, presenter->frame, commands, info, desc);
    PrGpuSwapChainFrame acquired{};
    if (status == PrStatus_Ok) {
        PrClockTime acquiring = presenterNow(presenter);
        status = prGpuSwapChainAcquire(presenter->swapChain, desc->extent, &acquired);
        presenter->times.wait += presenterSince(presenter, acquiring);
    }
    if (status == PrStatus_Ok) {
        status = prDrawDisplayRender(presenter->display, presenter->frame, &presenter->mapped, commands, acquired.color,
            info, desc);
    }
    if (status == PrStatus_Ok)
        prGpuSwapChainPresent(presenter->swapChain, commands);
    PrClockTime submitting = presenterNow(presenter);
    prGpuCommandsSubmit(commands);
    presenter->times.submit += presenterSince(presenter, submitting);
    return status;
}

PrDrawStats prDrawDisplayPresenterStats(const PrDrawDisplayPresenter* presenter) {
    return prDrawFrameStats(presenter->frame);
}

PrDrawDisplayPresentTimes prDrawDisplayPresenterTimes(const PrDrawDisplayPresenter* presenter) {
    return presenter->times;
}

void prDrawDisplayCaptureConvert(PrPixelView texels, PrGpuSwapChainInfo info, PrDrawDisplayCaptureFn capture,
        void* PR_NULLABLE context) {
    PrPixelFormat held{};
    if (texels.data == nullptr || !prGpuFormatToPixelFormat(info.format, &held)) {
        capture(context, PrPixelView{});
        return;
    }
    PrImageColor color{.encoding = PrImageColorEncoding_Named, .space = info.space};
    PrImageFormat from = prImageFormatFromPixelFormat(held, PrImageAlpha_Premultiplied, color);
    PrImageFormat to{
        .model = PrColorModel_Rgb,
        .sample = PrImageSample_U8,
        .alpha = PrImageAlpha_Straight,
        .color = {.encoding = PrImageColorEncoding_Named, .space = PrColorSpace_Srgb},
    };
    RawArray<uint8_t> pixels;
    pixels.resize(texels.extent.x * texels.extent.y * 4);
    PrPixels rgba{pixels.data, size_t(texels.extent.x) * 4, texels.extent};
    if (prImageConvert(texels, &from, rgba, &to, 0) == PrStatus_Ok)
        capture(context, prPixelsView(rgba));
    else
        capture(context, PrPixelView{});
    pixels.reset();
}

void prDrawDisplayPresenterRequestCapture(PrDrawDisplayPresenter* presenter, PrDrawDisplayCaptureFn capture,
        void* PR_NULLABLE context) {
    presenter->capture = capture;
    presenter->captureContext = context;
    prGpuSwapChainRequestCapture(presenter->swapChain, captured, presenter);
}
