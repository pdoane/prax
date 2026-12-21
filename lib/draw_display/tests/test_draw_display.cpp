// Tests of the display shader on the platform's GPU.

#include "pr/draw_display.h"
#include "pr/draw_picture.h"
#include "pr/draw_select.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"

#include "tools/harness/harness_gpu.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

constexpr uint32_t kTexels = 4;

struct Texels {
    PrColor at[kTexels];
};

// Writes `frame`, premultiplied texels of lib/draw, mapped to a target of `space` on an SDR display of sRGB's gamut, to
// `out`.
void mapped(const Texels& frame, PrColorSpace space, Texels* out) {
    PrGpuDevice* device = nullptr;
    REQUIRE(gpuDeviceCreate(PrGpuBackend_Default, nullptr, &device) == PrStatus_Ok);
    PrDrawDisplay* display = prDrawDisplayCreate(device);
    PrUVec2 extent{kTexels, 1};
    PrGpuTextureDesc frameDesc = prGpuTextureDesc2d(PrGpuFormat_Rgba32F, extent, PrGpuTextureUsageFlag_Sampled);
    PrGpuTextureDesc targetDesc = prGpuTextureDesc2d(PrGpuFormat_Rgba32F, extent,
        PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
    PrGpuTexture source{};
    PrGpuTexture target{};
    REQUIRE(prGpuTextureCreate(device, &frameDesc, &source) == PrStatus_Ok);
    REQUIRE(prGpuTextureCreate(device, &targetDesc, &target) == PrStatus_Ok);
    Texels texels = frame;
    PrPixelView upload{reinterpret_cast<const uint8_t*>(texels.at), sizeof texels, extent};
    prGpuTextureWrite(device, source, PrIVec2{0, 0}, upload);

    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
    prGpuCommandsTextureBarrier(commands, target, PrGpuSubresources{}, PrGpuAccessFlag_ShaderRead,
        PrGpuAccessFlag_ColorAttachment);
    PrGpuPassDesc passDesc = prGpuPassDescColor(target, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
    PrGpuPass* pass = prGpuPassBegin(commands, &passDesc);
    PrGpuSwapChainInfo info{.space = space, .unitNits = space == PrColorSpace_Rec2100Pq ? 10000.0f : 80.0f};
    PrDrawDisplayDesc desc{
        .target = space,
        .headroom = 1,
        .gamut = PrColorSpace_Srgb,
        .sdrWhite = prGpuSdrWhite(info, 0),
    };
    prDrawDisplayDraw(display, pass, source, &desc);
    prGpuPassEnd(pass);
    prGpuCommandsTextureBarrier(commands, target, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
        PrGpuAccessFlag_ShaderRead);
    gpuSubmitAndWait(commands);

    PrPixels read{reinterpret_cast<uint8_t*>(out->at), sizeof *out, extent};
    gpuTextureRead(device, target, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, read);
    prGpuTextureRelease(device, source);
    prGpuTextureRelease(device, target);
    prDrawDisplayDestroy(display);
    prGpuDeviceDestroy(device);
}

void checkColor(PrColor actual, PrColor expected) {
    CAPTURE(actual.r);
    CAPTURE(actual.g);
    CAPTURE(actual.b);
    CAPTURE(actual.a);
    CHECK(prF32Abs(actual.r - expected.r) < 1e-3f);
    CHECK(prF32Abs(actual.g - expected.g) < 1e-3f);
    CHECK(prF32Abs(actual.b - expected.b) < 1e-3f);
    CHECK(prF32Abs(actual.a - expected.a) < 1e-3f);
}

// sRGB's transfer function to linear light, for a channel in [0, 1].
float linearOf(float c) {
    return c <= 0.04045f ? c / 12.92f : prF32Pow((c + 0.055f) / 1.055f, 2.4f);
}

// Opaque, half covered in two colors, and uncovered.
const Texels kFrame{
    {
        PrColor{0.5f, 0.25f, 1, 1},
        PrColor{0.25f, 0.125f, 0.5f, 0.5f},
        PrColor{0.4f, 0.2f, 0.1f, 0.5f},
        PrColor{0, 0, 0, 0},
    },
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("SDR white is the display's over what a swap chain's linear 1 is, or 1 where its values are relative") {
    PrGpuSwapChainInfo relative{.format = PrGpuFormat_Rgba16F, .space = PrColorSpace_Srgb};
    CHECK(prGpuSdrWhite(relative, 240) == 1);
    CHECK(prGpuSdrWhite(relative, 0) == 1);
    PrGpuSwapChainInfo scrgb{.format = PrGpuFormat_Rgba16F, .space = PrColorSpace_SrgbLinear, .unitNits = 80};
    CHECK(prGpuSdrWhite(scrgb, 240) == doctest::Approx(3));
    CHECK(prGpuSdrWhite(scrgb, 0) == doctest::Approx(1));
    PrGpuSwapChainInfo pq{.format = PrGpuFormat_Rgb10A2, .space = PrColorSpace_Rec2100Pq, .unitNits = 10000};
    CHECK(prGpuSdrWhite(pq, 240) == doctest::Approx(0.024));
    CHECK(prGpuSdrWhite(pq, 0) == doctest::Approx(0.0203));
}

// The tests that draw on the platform's GPU, which a run without one skips (harness::gpuTests).
TEST_SUITE_BEGIN("gpu" * doctest::skip(!gpuTests()));

TEST_CASE("the display shader keeps the frame's alpha, with colors premultiplied") {
    SUBCASE("an encoded target takes the frame as it is") {
        Texels out{};
        mapped(kFrame, PrColorSpace_Srgb, &out);
        for (uint32_t i = 0; i < kTexels; ++i) {
            CAPTURE(i);
            checkColor(out.at[i], kFrame.at[i]);
        }
    }

    SUBCASE("a linear target premultiplies the linear color") {
        Texels out{};
        mapped(kFrame, PrColorSpace_SrgbLinear, &out);
        for (uint32_t i = 0; i < kTexels; ++i) {
            CAPTURE(i);
            PrColor f = kFrame.at[i];
            PrColor expected{0, 0, 0, 0};
            if (f.a > 0)
                expected = {linearOf(f.r / f.a) * f.a, linearOf(f.g / f.a) * f.a, linearOf(f.b / f.a) * f.a, f.a};
            checkColor(out.at[i], expected);
        }
    }

    SUBCASE("a PQ target is opaque, showing the frame over black") {
        Texels out{};
        mapped(kFrame, PrColorSpace_Rec2100Pq, &out);
        for (uint32_t i = 0; i < kTexels; ++i) {
            CAPTURE(i);
            CHECK(out.at[i].a == 1);
        }
        CHECK(out.at[3].r == doctest::Approx(out.at[3].g));
        CHECK(out.at[1].r < out.at[0].r);
    }
}

TEST_CASE("a frame renders directly into an 8-bit sRGB texture, and maps into any other through a texture of its own") {
    PrGpuDevice* device = nullptr;
    REQUIRE(gpuDeviceCreate(PrGpuBackend_Default, nullptr, &device) == PrStatus_Ok);
    PrDrawRenderer* renderer = nullptr;
    REQUIRE(prDrawRendererCreateForDevice(device, nullptr, &renderer) == PrStatus_Ok);
    PrDrawFrame* drawFrame = prDrawFrameCreate(renderer);
    PrDrawDisplay* display = prDrawDisplayCreate(device);
    PrGpuTexture mapped{};
    PrUVec2 extent{kTexels, 1};
    PrColor16 clear = PR_COLOR16(0.5f, 0.25f, 1, 1);
    float sdrWhite = 0;     // the luminance of the display's SDR white, in cd/m²

    // Renders a frame that clears to `clear` into a swap chain's texture of `format` that `info` describes, and returns
    // the texture's first texel.
    auto frame = [&](PrGpuFormat format, PrGpuSwapChainInfo info) {
        PrGpuTextureDesc desc = prGpuTextureDesc2d(format, extent,
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture color{};
        REQUIRE(prGpuTextureCreate(device, &desc, &color) == PrStatus_Ok);
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
        PrDrawDisplayPresentDesc present{
            .extent = extent,
            .clear = clear,
            .display = {.headroom = 1, .potentialHeadroom = 1, .sdrWhite = sdrWhite, .gamut = PrColorSpace_Srgb},
        };
        REQUIRE(prDrawDisplayPrepare(display, drawFrame, commands, info, &present) == PrStatus_Ok);
        REQUIRE(prDrawDisplayRender(display, drawFrame, &mapped, commands, color, info, &present) == PrStatus_Ok);
        gpuSubmitAndWait(commands);
        Texels out{};
        if (format == PrGpuFormat_Rgba32F) {
            PrPixels read{reinterpret_cast<uint8_t*>(out.at), sizeof out, extent};
            gpuTextureRead(device, color, PrGpuAccessFlag_Present, PrIVec2{0, 0}, read);
        } else {
            uint8_t bytes[kTexels * 4];
            PrPixels read{bytes, sizeof bytes, extent};
            gpuTextureRead(device, color, PrGpuAccessFlag_Present, PrIVec2{0, 0}, read);
            out.at[0] = PrColor{bytes[0] / 255.0f, bytes[1] / 255.0f, bytes[2] / 255.0f, bytes[3] / 255.0f};
        }
        prGpuTextureRelease(device, color);
        return out.at[0];
    };

    // An 8-bit sRGB texture takes lib/draw's colors as they are, and needs no texture of the frame's own.
    PrColor direct = frame(PrGpuFormat_Rgba8, PrGpuSwapChainInfo{.format = PrGpuFormat_Rgba8});
    CHECK(mapped.id == 0);
    CHECK(prF32Abs(direct.r - 0.5f) < 0.01f);
    CHECK(prF32Abs(direct.b - 1) < 0.01f);

    // A format that encodes sRGB maps through the texture, and the shader writes linear values that the format then
    // encodes, so the texel holds the color unchanged.
    PrColor encoded = frame(PrGpuFormat_Rgba8Srgb, PrGpuSwapChainInfo{.format = PrGpuFormat_Rgba8Srgb});
    CHECK(mapped.id != 0);
    CHECK(prF32Abs(encoded.r - 0.5f) < 0.02f);
    CHECK(prF32Abs(encoded.g - 0.25f) < 0.02f);

    // A linear texture maps to linear light.
    PrGpuSwapChainInfo linear{
        .format = PrGpuFormat_Rgba32F,
        .space = PrColorSpace_SrgbLinear,
        .intent = PrGpuSwapChainIntent_Hdr,
    };
    PrColor mappedColor = frame(PrGpuFormat_Rgba32F, linear);
    checkColor(mappedColor, PrColor{linearOf(0.5f), linearOf(0.25f), linearOf(1), 1});
    // SDR white is written as the display's level in the swap chain's values, here 200 cd/m² in scRGB's 80.
    PrGpuSwapChainInfo scrgb = linear;
    scrgb.unitNits = 80;
    sdrWhite = 200;
    PrColor scaled = frame(PrGpuFormat_Rgba32F, scrgb);
    sdrWhite = 0;
    checkColor(scaled, PrColor{2.5f * linearOf(0.5f), 2.5f * linearOf(0.25f), 2.5f * linearOf(1), 1});
    // The next frame that maps renders into the same texture, and a frame that does not releases it.
    PrGpuTexture held = mapped;
    frame(PrGpuFormat_Rgba32F, linear);
    CHECK(mapped.id == held.id);
    frame(PrGpuFormat_Rgba8, PrGpuSwapChainInfo{.format = PrGpuFormat_Rgba8});
    CHECK(mapped.id == 0);
    prDrawDisplayDestroy(display);
    prDrawFrameDestroy(drawFrame);
    prDrawRendererDestroy(renderer);
    prGpuDeviceDestroy(device);
}

TEST_CASE("a frame renders a play over its clear color, mapped where the swap chain takes the display shader") {
    PrGpuDevice* device = nullptr;
    REQUIRE(gpuDeviceCreate(PrGpuBackend_Default, nullptr, &device) == PrStatus_Ok);
    PrDrawRenderer* renderer = nullptr;
    REQUIRE(prDrawRendererCreateForDevice(device, nullptr, &renderer) == PrStatus_Ok);
    PrDrawFrame* drawFrame = prDrawFrameCreate(renderer);
    PrDrawDisplay* display = prDrawDisplayCreate(device);
    PrGpuTexture mapped{};
    PrUVec2 extent{8, 4};
    // The picture covers the left half in white, over a clear of opaque black.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    PrDrawGeometry half = prDrawGeometryRect(PrRect{0, 0, 4, 4});
    prDrawShape(recorder, half, PrDrawPaint{.color = PR_COLOR16(1, 1, 1, 1)});
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    prDrawRecorderDestroy(recorder);
    PrDrawPlay play{.picture = picture};
    auto render = [&](PrGpuFormat format, PrGpuSwapChainInfo info, const PrDrawPlay* drawn, float* left, float* right) {
        PrGpuTextureDesc desc = prGpuTextureDesc2d(format, extent,
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture color{};
        REQUIRE(prGpuTextureCreate(device, &desc, &color) == PrStatus_Ok);
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
        PrDrawDisplayPresentDesc present{
            .play = drawn,
            .extent = extent,
            .clear = PR_COLOR16(0, 0, 0, 1),
            .display = {.headroom = 1, .potentialHeadroom = 1, .gamut = PrColorSpace_Srgb},
        };
        REQUIRE(prDrawDisplayPrepare(display, drawFrame, commands, info, &present) == PrStatus_Ok);
        REQUIRE(prDrawDisplayRender(display, drawFrame, &mapped, commands, color, info, &present) == PrStatus_Ok);
        gpuSubmitAndWait(commands);
        float texels[8 * 4 * 4] = {};
        uint8_t bytes[8 * 4 * 4] = {};
        bool wide = format == PrGpuFormat_Rgba32F;
        PrPixels read = wide ? PrPixels{reinterpret_cast<uint8_t*>(texels), 8 * 16, extent} : PrPixels{bytes, 8 * 4, extent};
        gpuTextureRead(device, color, PrGpuAccessFlag_Present, PrIVec2{0, 0}, read);
        *left = wide ? texels[(8 + 1) * 4] : bytes[(8 + 1) * 4] / 255.0f;
        *right = wide ? texels[(8 + 6) * 4] : bytes[(8 + 6) * 4] / 255.0f;
        prGpuTextureRelease(device, color);
    };
    float left = 0;
    float right = 1;
    render(PrGpuFormat_Rgba8, PrGpuSwapChainInfo{.format = PrGpuFormat_Rgba8}, &play, &left, &right);
    CHECK(left > 0.99f);
    CHECK(right < 0.01f);
    PrGpuSwapChainInfo linear{.format = PrGpuFormat_Rgba32F, .space = PrColorSpace_SrgbLinear};
    render(PrGpuFormat_Rgba32F, linear, &play, &left, &right);
    CHECK(left == doctest::Approx(1).epsilon(0.01));
    CHECK(right == doctest::Approx(0).epsilon(0.01));
    // Without a play, the frame is its clear color.
    render(PrGpuFormat_Rgba8, PrGpuSwapChainInfo{.format = PrGpuFormat_Rgba8}, nullptr, &left, &right);
    CHECK(left < 0.01f);
    prDrawPictureRelease(picture);
    prGpuTextureRelease(device, mapped);
    prDrawDisplayDestroy(display);
    prDrawFrameDestroy(drawFrame);
    prDrawRendererDestroy(renderer);
    prGpuDeviceDestroy(device);
}

TEST_SUITE_END();
