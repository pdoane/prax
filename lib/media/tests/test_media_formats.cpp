// The tests of each video format on each decoder that the machine has, on movies that FFmpeg encoded (data/mp4): 12
// frames of 128 x 128 of HEVC (x265, with B frames), AV1 (SVT-AV1) and VP9 (libvpx, with alternate references), each at
// 8 and 10 bits. Every decoder's pictures hold, bit for bit, what FFmpeg's decoders make of the movies: each GPU's
// video API (prMediaSampleDecoderCreateGpu), and the platform codec's decoders of samples and of whole resources. A
// decoder that the machine lacks, or that does not decode a format, skips it.

#include "pr/array.h"
#include "pr/blob.h"
#include "pr/blob_ref.h"
#include "pr/float.h"
#include "pr/gpu_select.h"
#include "pr/media_backend.h"
#include "pr/media_gpu_video.h"
#include "pr/media_movie.h"
#include "pr/media_select.h"
#include "pr/resource.h"
#include "pr/sort.h"
#include "pr/texture.h"
#include "pr/thread.h"

#include "tools/harness/harness_gpu.h"
#include "tools/harness/harness_resources.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;
using namespace pr;

namespace {

// The FNV-1a hashes of each frame of FFmpeg's decode of each movie, in presentation order: NV12 for 8 bits, and P010
// for 10 bits, whose samples are in the high bits of 16, as a planar texture of 10 bits holds them.
constexpr uint64_t kHevcHashes[] = {
    0xbf0d5de8abe24146ull, 0xf5b5324745d95299ull, 0x5a13dc75eec40586ull, 0x1797ecc327325c7eull,
    0x3426eae7e567827dull, 0xe15fd5c07585ebd5ull, 0xa72d7fa2981992daull, 0x5a77c4433f1dbf34ull,
    0x7c00031b12f47608ull, 0x57b27f58d38fa7fbull, 0xc87270241598c4e3ull, 0xd91c94e52937d4cfull,
};
constexpr uint64_t kHevc10Hashes[] = {
    0xce699935778d5e12ull, 0xabb55183a3df4f80ull, 0x670fa8fb58e2cc85ull, 0xc5b0e1a4cb925584ull,
    0x9fc23f7ee56b71b1ull, 0xaeb673935473bff3ull, 0x1c35d2b5aea72e9cull, 0xbbb76a5061d36bfbull,
    0xd12aff8c95f358abull, 0xc2901ee333e420daull, 0xaa2b4e245b07f0fdull, 0x8671ce34007d3379ull,
};
constexpr uint64_t kAv1Hashes[] = {
    0x5cf6bc9c621e55f7ull, 0x010328433e10fb32ull, 0x1d6c93dc5b7a865cull, 0x52542666fa5c7931ull,
    0x4d06dd9d6ce2493dull, 0x4bf7ec7982bac153ull, 0xc751b71f648b1ff6ull, 0x5ff9cf05566bc03dull,
    0x49901ab88fb1b35eull, 0x88d49ab2cd30dab1ull, 0x2bd70d56f8dc5bd1ull, 0xfab09490ac422790ull,
};
constexpr uint64_t kAv110Hashes[] = {
    0xd8c3f72a6de0c930ull, 0x8299b2277b081373ull, 0x82948d76bc3c0cb6ull, 0x4e8df4bbe4492d45ull,
    0xb5efc6d7673509f7ull, 0x8636e2cf024447e7ull, 0x39629571ac184bbaull, 0xfcd10f6e876c4c56ull,
    0xf389cb5a369ab037ull, 0x6da8f1c57d99de1cull, 0x27034ca6c00403d0ull, 0x83b0f6b89a137a70ull,
};
constexpr uint64_t kVp9Hashes[] = {
    0x58eadecfd8e4242cull, 0xe5314de8957fad7full, 0xec16e5e3e89d3f8eull, 0x728330316e1ac5dbull,
    0xfaca60381bb7b2f2ull, 0x7327e64fde402738ull, 0xaa78cfaec552c568ull, 0x3ec5b967c1fd1f75ull,
    0x50567e322284b379ull, 0x498007e694392e05ull, 0x2ba9b3f03d3485c6ull, 0x8324b8da290064b9ull,
};
constexpr uint64_t kVp910Hashes[] = {
    0xc9b67eeba90017cfull, 0x1b5451ea88b93a5full, 0x1b1ed4ed1a3e5151ull, 0xfd1dbf4e2815d79cull,
    0x2fbe07b50214598full, 0x8ac8fe9cb51253d6ull, 0xd30fa54f3520af7aull, 0x119cec13544a506eull,
    0x1a9fb7b7d0fc1a22ull, 0x605e95b55780b11aull, 0xbce48e6cfef0fc07ull, 0x35b4eb6205bcc1a6ull,
};

struct Format {
    const char* file;
    const uint64_t* hashes;
    uint32_t count;
};

const Format kFormats[] = {
    {"mp4/hevc.mp4", kHevcHashes, 12},
    {"mp4/hevc10.mp4", kHevc10Hashes, 12},
    {"mp4/av1.mp4", kAv1Hashes, 12},
    {"mp4/av110.mp4", kAv110Hashes, 12},
    {"mp4/vp9.mp4", kVp9Hashes, 12},
    {"mp4/vp910.mp4", kVp910Hashes, 12},
};

// The devices that read the platform codec's pictures: the platform's own, and on Windows, Direct3D 11 and Vulkan
// devices too, which open the textures that Direct3D shares, or read them from memory where they refuse them.
#if defined(_WIN32)
constexpr PrGpuBackend kPlatformBackends[] = {PrGpuBackend_Default, PrGpuBackend_D3d11, PrGpuBackend_Vulkan};
#else
constexpr PrGpuBackend kPlatformBackends[] = {PrGpuBackend_Default};
#endif

uint64_t fnv(const uint8_t* bytes, size_t size, uint64_t hash) {
    for (size_t i = 0; i < size; ++i)
        hash = (hash ^ bytes[i]) * 0x100000001b3ull;
    return hash;
}

// Returns the hash of a picture's planes, which it reads on `device`, or zero if the device cannot read it.
uint64_t hashOf(PrGpuDevice* device, const PrTextureSource* picture) {
    const PrTextureDesc& desc = *prTextureSourceDesc(picture);
    PrTextureReadDesc read = prTextureReadDescAll(&desc);
    read.device = device;
    PrTextureRead* reading = prTextureReadCreate(picture, &read);
    REQUIRE(prTextureReadIsDone(reading));
    PrGpuTexture texture =
        prTextureReadStatus(reading) == PrStatus_Ok ? prTextureReadTakeTexture(reading) : PrGpuTexture{};
    prTextureReadDestroy(reading);
    if (texture.id == 0)
        return 0;
    uint64_t hash = 0xcbf29ce484222325ull;
    for (uint32_t plane = 0; plane < 2; ++plane) {
        PrGpuTexture view = prGpuTexturePlane(device, texture, plane);
        uint32_t bytes = prGpuFormatBlock(prGpuTextureDesc(device, view).format).bytes;
        PrUVec2 extent = plane == 0 ? desc.extent : PrUVec2{desc.extent.x / 2, desc.extent.y / 2};
        uint32_t row = extent.x * bytes;
        Array<uint8_t> texels(row * extent.y);
        gpuTextureRead(device, view, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, PrPixels{texels.data(), row, extent});
        hash = fnv(texels.data(), texels.count(), hash);
    }
    prGpuTextureRelease(device, texture);
    return hash;
}

// A picture that a decoder gave, and when it presents.
struct Shown {
    const PrTextureSource* picture;
    double presentation;
};

// Decodes the movie's video with `decoder`, and returns the hashes of its pictures in presentation order, read on
// `device`.
Array<uint64_t> decode(PrMediaSampleDecoder* decoder, PrMediaMovie* movie, PrGpuDevice* device) {
    Array<Shown> shown;
    PrMediaSampleSink sink{
        .picture = [](void* PR_NULLABLE context, const PrTextureSource* picture, double presentation) {
            static_cast<Array<Shown>*>(context)->push(Shown{picture, presentation});
        },
        .context = &shown,
    };
    double decodeTime = kPrF64Nan;
    PrMediaBufferedFrame frame{};
    while (prMediaMovieNextFrame(movie, 0, decodeTime, -kPrF64Infinity, &frame)) {
        CHECK(decoder->decodeFn(decoder, &frame, &sink) == PrStatus_Ok);
        decodeTime = frame.decode;
        prMediaBufferedFrameReset(&frame);
    }
    if (decoder->drainFn != nullptr)
        decoder->drainFn(decoder, &sink);
    sortItems(shown.span(), [](const Shown& a, const Shown& b) { return a.presentation < b.presentation; });
    Array<uint64_t> hashes;
    for (const Shown& s : shown) {
        hashes.push(hashOf(device, s.picture));
        prTextureSourceRelease(s.picture);
    }
    return hashes;
}

// Decodes each format that the decoder `make` makes for its track decodes, and checks its pictures.
template <typename Make>
void checkFormats(PrGpuDevice* device, Make make) {
    for (const Format& format : kFormats) {
        CAPTURE(doctest::String(format.file));
        BlobRef file = BlobRef::adopt(prResourcesOpen(programResources(), format.file));
        REQUIRE(file != nullptr);
        const PrBlobSource* source = prBlobSourceCreateBlob(file);
        PrMediaMovie* movie = prMediaMovieCreate(source);
        prBlobSourceRelease(source);
        REQUIRE(prMediaMovieStatus(movie) == PrStatus_Ok);
        PrMediaTrackInfo track = prMediaMovieTrack(movie, 0);
        // A decoder that the hardware lacks is not supported, and any other failure is the decoder's.
        PrMediaSampleDecoder* decoder = nullptr;
        PrStatus status = make(&track, &decoder);
        CHECK((status == PrStatus_Ok || status == PrStatus_NotSupported));
        if (status == PrStatus_Ok) {
            Array<uint64_t> hashes = decode(decoder, movie, device);
            decoder->destroyFn(decoder);
            Array<uint64_t> expected;
            expected.append(format.hashes, format.count);
            CHECK(hashes == expected);
        }
        prMediaMovieDestroy(movie);
    }
}

// Returns the frame of the resource decoder `decoder` that shows at `seconds`, once it is decoded and the decoder knows
// when it ends. Fails the test if none comes within ten seconds.
PrMediaFrame frameAt(PrMediaDecoder* decoder, double seconds) {
    for (uint32_t tries = 0; tries < 10000; ++tries) {
        PrMediaFrame frame{};
        if (prMediaDecoderFrame(decoder, seconds, &frame)) {
            if (frame.current && !prF64IsNan(frame.end))
                return frame;
            prTextureSourceRelease(frame.picture);
        }
        prThreadSleep(1);
    }
    FAIL("no frame at " << seconds);
    return PrMediaFrame{};
}

// Decodes the video of each format's resource with the decoder of resources that `make` makes, and checks its pictures,
// which it steps through from the first to the end of each. A decoder that decodes no video, as the builtin codec's
// reads only what a resource holds, has none to check.
template <typename Make>
void checkResources(PrGpuDevice* device, Make make) {
    for (const Format& format : kFormats) {
        CAPTURE(doctest::String(format.file));
        BlobRef file = BlobRef::adopt(prResourcesOpen(programResources(), format.file));
        REQUIRE(file != nullptr);
        PrMediaDecoder* decoder = nullptr;
        PrMediaInfo info{};
        PrStatus status = make(file.get(), &decoder, &info);
        CHECK((status == PrStatus_Ok || status == PrStatus_NotSupported));
        if (status != PrStatus_Ok)
            continue;
        if (info.videoDecoder.size == 0) {
            prMediaDecoderDestroy(decoder);
            continue;
        }
        Array<uint64_t> hashes;
        double seconds = 0;
        while (hashes.count() < format.count + 1) {
            PrMediaFrame frame = frameAt(decoder, seconds);
            hashes.push(hashOf(device, frame.picture));
            prTextureSourceRelease(frame.picture);
            if (!prF64IsFinite(frame.end))
                break;
            seconds = frame.end;
        }
        prMediaDecoderDestroy(decoder);
        Array<uint64_t> expected;
        expected.append(format.hashes, format.count);
        CHECK(hashes == expected);
    }
}

} // namespace

} // namespace pr_impl

using namespace harness;
using namespace pr_impl;

TEST_CASE("each video format decodes on each GPU's video API that the machine has, as FFmpeg decodes it") {
    const PrGpuBackend backends[] = {PrGpuBackend_Vulkan, PrGpuBackend_D3d12};
    for (PrGpuBackend backend : backends) {
        if (!gpuTests())
            break;
        // The device validates the calls of the decoding, and reports no error.
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.validation = true;
        PrGpuDevice* device = nullptr;
        if (gpuDeviceCreate(backend, &options, &device) != PrStatus_Ok)
            continue;
        CAPTURE(prBackendName(prGpuSelectInterface(), backend));
        checkFormats(device, [&](const PrMediaTrackInfo* track, PrMediaSampleDecoder** out) {
            return prMediaSampleDecoderCreateGpu(track, device, out);
        });
        CHECK(prGpuDeviceValidationErrors(device) == 0);
        prGpuDeviceDestroy(device);
    }
}

TEST_CASE("each video format decodes on the platform codec's decoders, as FFmpeg decodes it") {
    if (!gpuTests())
        return;
    PrMediaCodec* codec = prMediaCodecCreate(PrMediaCodecBackend_Default);
    for (PrGpuBackend backend : kPlatformBackends) {
        // The device validates its reads of the pictures, and reports no error.
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.validation = true;
        PrGpuDevice* device = nullptr;
        if (codec == nullptr || codec->sampleDecoderCreateFn == nullptr ||
                gpuDeviceCreate(backend, &options, &device) != PrStatus_Ok)
            continue;
        CAPTURE(prBackendName(prGpuSelectInterface(), backend));
        checkFormats(device, [&](const PrMediaTrackInfo* track, PrMediaSampleDecoder** out) {
            return codec->sampleDecoderCreateFn(codec, track, 0, 0, device, out);
        });
        CHECK(prGpuDeviceValidationErrors(device) == 0);
        prGpuDeviceDestroy(device);
    }
    prMediaCodecDestroy(codec);
}

TEST_CASE("each video format decodes on the platform codec's decoder of resources, as FFmpeg decodes it") {
    if (!gpuTests())
        return;
    PrMediaCodec* codec = prMediaCodecCreate(PrMediaCodecBackend_Default);
    for (PrGpuBackend backend : kPlatformBackends) {
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.validation = true;
        PrGpuDevice* device = nullptr;
        if (codec == nullptr || gpuDeviceCreate(backend, &options, &device) != PrStatus_Ok)
            continue;
        CAPTURE(prBackendName(prGpuSelectInterface(), backend));
        checkResources(device, [&](const PrBlob* blob, PrMediaDecoder** out, PrMediaInfo* info) {
            return codec->decoderCreateFn(codec, blob, PrMediaDecodeFlag_Frames, device, out, info);
        });
        CHECK(prGpuDeviceValidationErrors(device) == 0);
        prGpuDeviceDestroy(device);
    }
    prMediaCodecDestroy(codec);
}
