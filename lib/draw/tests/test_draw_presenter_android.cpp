// Tests of presenting to Android's native windows: an image reader's window, whose images the tests read back.

#include "pr/draw_display.h"
#include "pr/draw_select.h"
#include "pr/gpu.h"
#include "pr/thread.h"

#include "tools/harness/harness_gpu.h"

#include "tools/harness/test.h"

#include <media/NdkImageReader.h>

namespace pr_impl {

using namespace harness;

namespace {

constexpr int32_t kExtent = 16;

// A native window whose images the test reads.
struct Reader {
    AImageReader* reader;
    PrSurface surface;
};

Reader readerCreate() {
    Reader r{};
    REQUIRE(AImageReader_newWithUsage(kExtent, kExtent, AIMAGE_FORMAT_RGBA_8888,
        AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER, 4, &r.reader) == AMEDIA_OK);
    ANativeWindow* window = nullptr;
    REQUIRE(AImageReader_getWindow(r.reader, &window) == AMEDIA_OK);
    r.surface = PrSurface{.kind = PrSurfaceKind_AndroidWindow, .handle = window};
    return r;
}

// Returns the RGBA texel at the middle of the next image that the window shows, or zero if none comes.
uint32_t shown(const Reader& r) {
    AImage* image = nullptr;
    for (uint32_t i = 0; i < 500 && AImageReader_acquireNextImage(r.reader, &image) != AMEDIA_OK; ++i)
        prThreadSleep(10);
    if (image == nullptr)
        return 0;
    uint8_t* data = nullptr;
    int size = 0;
    int32_t stride = 0;
    uint32_t texel = 0;
    if (AImage_getPlaneData(image, 0, &data, &size) == AMEDIA_OK &&
            AImage_getPlaneRowStride(image, 0, &stride) == AMEDIA_OK) {
        const uint8_t* at = data + stride * (kExtent / 2) + 4 * (kExtent / 2);
        texel = uint32_t(at[0]) << 24 | uint32_t(at[1]) << 16 | uint32_t(at[2]) << 8 | at[3];
    }
    AImage_delete(image);
    return texel;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a swap chain follows its window's surface as the window loses it and gets another") {
    PrGpuDevice* device = nullptr;
    REQUIRE(gpuDeviceCreate(PrGpuBackend_Default, nullptr, &device) == PrStatus_Ok);
    PrDrawRenderer* renderer = nullptr;
    REQUIRE(prDrawRendererCreate(PrDrawRendererBackend_Default, device, nullptr, &renderer) == PrStatus_Ok);
    PrDrawDisplay* display = prDrawDisplayCreate(device);
    Reader first = readerCreate();
    Reader second = readerCreate();
    PrSurface none{.kind = PrSurfaceKind_AndroidWindow, .handle = nullptr};

    PrDrawPresenter* presenter = prDrawPresenterCreate(renderer, display);
    PrGpuSwapChain* swapChain = nullptr;
    auto present = [&](PrSurface surface, PrColor clear) {
        PrGpuSwapChainDesc desc{.intent = PrGpuSwapChainIntent_Sdr};
        PrStatus status = prGpuSwapChainEnsure(device, surface, &desc, &swapChain);
        if (status != PrStatus_Ok)
            return status;
        PrDrawPresentDesc frame{
            .extent = PrUVec2{kExtent, kExtent},
            .clear = prColor16FromColor(clear),
            .display = {.headroom = 1, .potentialHeadroom = 1, .gamut = PrColorSpace_Srgb},
        };
        prGpuSwapChainWait(swapChain);
        return prDrawPresenterPresent(presenter, swapChain, &frame);
    };
    // A capture waits for the first frame of a window that has no surface yet.
    uint32_t captured = 0;
    prDrawPresenterRequestCapture(presenter, [](void* PR_NULLABLE context, PrPixelView rgba) {
        const uint8_t* at = static_cast<const uint8_t*>(rgba.data);
        *static_cast<uint32_t*>(context) =
            at == nullptr ? 1 : uint32_t(at[0]) << 24 | uint32_t(at[1]) << 16 | uint32_t(at[2]) << 8 | at[3];
    }, &captured);
    CHECK(present(none, PrColor{1, 1, 1, 1}) == PrStatus_InvalidState);
    CHECK(swapChain == nullptr);
    CHECK(captured == 0);

    CHECK(present(first.surface, PrColor{1, 0, 0, 1}) == PrStatus_Ok);
    prGpuDeviceWaitIdle(device);
    CHECK(captured == 0xFF0000FF);
    CHECK(present(first.surface, PrColor{0, 1, 0, 1}) == PrStatus_Ok);
    CHECK(shown(first) == 0x00FF00FF);

    CHECK(present(second.surface, PrColor{0, 0, 1, 1}) == PrStatus_Ok);
    CHECK(shown(second) == 0x0000FFFF);
    CHECK(present(none, PrColor{1, 1, 1, 1}) == PrStatus_InvalidState);
    CHECK(present(second.surface, PrColor{1, 1, 0, 1}) == PrStatus_Ok);
    CHECK(shown(second) == 0xFFFF00FF);

    prGpuSwapChainDestroy(swapChain);
    prDrawPresenterDestroy(presenter);
    AImageReader_delete(first.reader);
    AImageReader_delete(second.reader);
    prDrawDisplayDestroy(display);
    prDrawRendererDestroy(renderer);
    prGpuDeviceDestroy(device);
}
