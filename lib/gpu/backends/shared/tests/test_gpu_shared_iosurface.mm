// The Metal devices' adoption of IOSurfaces, of BGRA and of biplanar Y'CbCr.

#include "pr/mem.h"

#include "gpu/tests/gpu_fixture.h"
#include "tools/harness/harness_gpu.h"

#include "tools/harness/test.h"

#import <CoreVideo/CoreVideo.h>

namespace pr_impl {

namespace {

// Returns a pixel buffer of `extent` in `format`, backed by an IOSurface, whose contents the caller writes.
CVPixelBufferRef surfaceBuffer(PrUVec2 extent, OSType format) {
    CFMutableDictionaryRef properties = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFMutableDictionaryRef attributes = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(attributes, kCVPixelBufferIOSurfacePropertiesKey, properties);
    CVPixelBufferRef buffer = nullptr;
    CVReturn made = CVPixelBufferCreate(kCFAllocatorDefault, extent.x, extent.y, format, attributes, &buffer);
    CFRelease(attributes);
    CFRelease(properties);
    REQUIRE(made == kCVReturnSuccess);
    return buffer;
}

// Returns the kind of texture object that the fixture's device hands out.
PrGpuNativeTextureKind metalKind(const Fixture& f) {
    if (f.backend == PrGpuBackend_Metal4)
        return PrGpuNativeTextureKind_Metal4;
    return PrGpuNativeTextureKind_Metal;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a device adopts an IOSurface of biplanar Y'CbCr, and reads each plane through a view of it") {
    onEachBackend([](Fixture& f) {
        if (!prGpuDeviceAdoptsTexture(f.device, PrGpuNativeTextureKind_IoSurface))
            return;
        // A 4 by 2 picture whose luma is 10 x + y, and whose 2 by 1 chroma samples are 100 + x and 200 + x.
        CVPixelBufferRef buffer = surfaceBuffer({4, 2}, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
        CVPixelBufferLockBaseAddress(buffer, 0);
        uint8_t* luma = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buffer, 0));
        size_t lumaStride = CVPixelBufferGetBytesPerRowOfPlane(buffer, 0);
        for (uint32_t y = 0; y < 2; ++y) {
            for (uint32_t x = 0; x < 4; ++x)
                luma[y * lumaStride + x] = uint8_t(10 * x + y);
        }
        uint8_t* chroma = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buffer, 1));
        for (uint32_t x = 0; x < 2; ++x) {
            chroma[2 * x] = uint8_t(100 + x);
            chroma[2 * x + 1] = uint8_t(200 + x);
        }
        CVPixelBufferUnlockBaseAddress(buffer, 0);

        PrGpuNativeTexture native{.kind = PrGpuNativeTextureKind_IoSurface};
        native.ioSurface = CVPixelBufferGetIOSurface(buffer);
        const PrGpuTextureUsageFlags sampled = PrGpuTextureUsageFlag_Sampled;
        PrGpuTextureDesc unmatched = prGpuTextureDesc2d(PrGpuFormat_Gbr10Biplanar420, {4, 2}, sampled);
        PrGpuTexture refused{};
        CHECK(prGpuTextureAdopt(f.device, &native, &unmatched, nullptr, nullptr, &refused) == PrStatus_NotSupported);
        bool released = false;
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Gbr8Biplanar420, {4, 2}, sampled);
        PrGpuTexture texture{};
        REQUIRE(prGpuTextureAdopt(f.device, &native, &desc, [](void* context) { *static_cast<bool*>(context) = true; },
            &released, &texture) == PrStatus_Ok);
        // The device holds the surface, and the planar texture has no object of its own.
        CVPixelBufferRelease(buffer);
        PrGpuNativeTexture none{};
        CHECK_FALSE(prGpuTextureNative(f.device, texture, metalKind(f), &none));

        const PrGpuTexture planes[2] = {prGpuTexturePlane(f.device, texture, 0), prGpuTexturePlane(f.device, texture, 1)};
        PrGpuTextureDesc lumaDesc = prGpuTextureDesc(f.device, planes[0]);
        PrGpuTextureDesc chromaDesc = prGpuTextureDesc(f.device, planes[1]);
        CHECK(lumaDesc.format == PrGpuFormat_R8);
        CHECK(lumaDesc.extent.width == 4);
        CHECK(lumaDesc.extent.height == 2);
        CHECK(chromaDesc.format == PrGpuFormat_Rg8);
        CHECK(chromaDesc.extent.width == 2);
        CHECK(chromaDesc.extent.height == 1);
        uint8_t lumaRead[8]{};
        gpuTextureRead(f.device, planes[0], PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, PrPixels{lumaRead, 4, {4, 2}});
        CHECK(lumaRead[0] == 0);
        CHECK(lumaRead[3] == 30);
        CHECK(lumaRead[4 + 2] == 21);
        uint8_t chromaRead[4]{};
        gpuTextureRead(f.device, planes[1], PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, PrPixels{chromaRead, 4, {2, 1}});
        CHECK(chromaRead[0] == 100);
        CHECK(chromaRead[1] == 200);
        CHECK(chromaRead[2] == 101);
        CHECK(chromaRead[3] == 201);

        // The planes go with the texture, which releases the surface once its work is done.
        CHECK_FALSE(released);
        prGpuTextureRelease(f.device, texture);
        prGpuDeviceWaitIdle(f.device);
        CHECK(released);
    });
}

TEST_CASE("a device adopts an IOSurface of BGRA as a texture of its single plane") {
    onEachBackend([](Fixture& f) {
        if (!prGpuDeviceAdoptsTexture(f.device, PrGpuNativeTextureKind_IoSurface))
            return;
        CVPixelBufferRef buffer = surfaceBuffer({2, 1}, kCVPixelFormatType_32BGRA);
        CVPixelBufferLockBaseAddress(buffer, 0);
        const uint8_t bgra[8] = {255, 0, 0, 255, 0, 0, 255, 255};
        prMemCopy(CVPixelBufferGetBaseAddress(buffer), bgra, sizeof(bgra));
        CVPixelBufferUnlockBaseAddress(buffer, 0);
        PrGpuNativeTexture native{.kind = PrGpuNativeTextureKind_IoSurface};
        native.ioSurface = CVPixelBufferGetIOSurface(buffer);
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Bgra8, {2, 1}, PrGpuTextureUsageFlag_Sampled);
        PrGpuTexture texture{};
        REQUIRE(prGpuTextureAdopt(f.device, &native, &desc, nullptr, nullptr, &texture) == PrStatus_Ok);
        CVPixelBufferRelease(buffer);
        uint8_t read[8]{};
        gpuTextureRead(f.device, texture, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, PrPixels{read, 8, {2, 1}});
        CHECK(prMemEquals(read, bgra, sizeof(bgra)));
        prGpuTextureRelease(f.device, texture);
    });
}
