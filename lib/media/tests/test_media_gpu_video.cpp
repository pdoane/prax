// The tests of the decoders of the GPUs' own video APIs (prMediaSampleDecoderCreateGpu), on each GPU backend that the
// build has: each decodes the H.264 test streams (test_media_h264.cpp), and its pictures hold, bit for bit, what
// FFmpeg's decoder makes of them. A device without a video API, or without the codec, skips.

#include "pr/array.h"
#include "pr/blob.h"
#include "pr/count_of.h"
#include "pr/gpu_select.h"
#include "pr/media_backend.h"
#include "pr/media_gpu_video.h"
#include "pr/media_h264.h"
#include "pr/media_nal.h"
#include "pr/media_source.h"
#include "pr/resource.h"
#include "pr/sort.h"
#include "pr/texture.h"

#include "media/src/media_gpu_picture.h"
#include "tools/harness/harness_gpu.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;
using namespace pr;

namespace {

// The FNV-1a hashes of each frame of FFmpeg's decode, in presentation order: its luma, and then its interleaved chroma,
// as NV12 lays them out.
constexpr uint64_t kBHashes[] = {
    0x96a90d2573afbee7ull, 0x222cb7a9733ae7f2ull, 0xa0a346e660faf1ddull, 0x4820f57fddc9b299ull,
    0x9938312b7d5675b6ull, 0x3fe56615dd9c36baull, 0x9c4de27a5f6f906eull, 0xf582564d409da391ull,
    0x2b4a07d6536305d9ull, 0xf09abc442268aa11ull, 0xe0ce60206ee88f00ull, 0x21b5ef6867761fdcull,
};
constexpr uint64_t kPHashes[] = {
    0x6c0f9a4484bab25bull, 0xd0c70428a87dbe94ull, 0x0cc2ccf6632bb7b9ull, 0x72d4a756a83b907cull,
    0x5c19ca608a29f3a5ull, 0x8f96921e323813a5ull,
};
constexpr uint64_t kLongHashes[] = {
    0xc84646a9a2d5bc38ull, 0xe60202fd56c8df48ull, 0x94d74ff567051f10ull, 0x68599fa211e6ada6ull,
    0x985652e580a7f4b4ull, 0x15c7e585a1e2c6eaull, 0x6b4638b66502fb89ull, 0x9c4782d5493826cdull,
    0x8168ba0aff8113aaull, 0x441f9dd0dde3a4a7ull, 0x5f73bc998f0ab623ull, 0x56bf29a7f3091636ull,
    0x8a4893787e1a6d88ull, 0x5fcae3472e53864cull, 0x32b95f8d06060fd0ull, 0xd9cdfd9d3d3b2d64ull,
    0xf4e926189e870ad3ull, 0x625b1fe5d7ebc5d4ull, 0x0e091308f51c32a0ull, 0xd32985fb5eb865f4ull,
    0xcca8a91e2d2e61d5ull, 0xcfd14ca257fab701ull, 0x61e8b6a3500e985full, 0x6928fe95afe45d95ull,
    0x287b8080f1191229ull, 0x7f376d47da9ba7dbull, 0x270a7bcd2a29d7c8ull, 0x783f4a65a293c1f3ull,
    0x865bdcf39c03157eull, 0x600b154134c8bc91ull, 0xb5f4a6db5e368002ull, 0x50a21c5140b077d0ull,
    0x52281ea854a81effull, 0x9dbc543ca4fa9599ull, 0xcf70834734640783ull, 0xaf02178fd61466a2ull,
    0x5e3d063f1a21c02dull, 0x79a1b08ed3d62474ull, 0x1fc5d67851ffeb88ull, 0xc831925e503b28e3ull,
    0x2f7224ea600aba42ull, 0xdbe1201689a2267eull, 0x03663f690b64b395ull, 0x36b3024cc40cacbaull,
    0x2f9ffe951110a038ull, 0x676fa3621faefba0ull, 0x2abd6f8d7e542591ull, 0x0188ea082bba6125ull,
};

uint64_t fnv(const uint8_t* bytes, size_t size, uint64_t hash) {
    for (size_t i = 0; i < size; ++i)
        hash = (hash ^ bytes[i]) * 0x100000001b3ull;
    return hash;
}

constexpr uint64_t kFnvBasis = 0xcbf29ce484222325ull;

// A byte stream of the test data, as the track of an ISO base media file holds it: its parameter sets in a decoder
// configuration record, and its access units as samples whose NAL units follow lengths of four bytes. Each sample
// presents at the order of its picture, its IDR period and then its picture order count.
struct Track {
    Array<uint8_t> config;
    Array<Array<uint8_t>> samples;
    Array<double> presentations;

    explicit Track(const char* name) {
        PrBlob* blob = prResourceOpen(name);
        REQUIRE(blob != nullptr);
        Array<uint8_t> bytes;
        bytes.append(prBlobBytes(blob));
        prBlobRelease(blob);
        PrByteView stream{bytes.data(), bytes.count()};
        size_t offset = 0;
        PrByteView nal{};
        Array<uint8_t> sps;
        Array<uint8_t> pps;
        Array<uint8_t> sample;
        while (prMediaNalNext(stream, 0, &offset, &nal)) {
            uint8_t type = prMediaH264NalType(nal);
            bool slice = type == PrMediaH264Nal_Slice || type == PrMediaH264Nal_Idr;
            if (type == PrMediaH264Nal_Sps && sps.isEmpty())
                sps.append(nal.data, uint32_t(nal.size));
            if (type == PrMediaH264Nal_Pps && pps.isEmpty())
                pps.append(nal.data, uint32_t(nal.size));
            if (!slice)
                continue;
            // A slice whose first_mb_in_slice is 0 begins a picture.
            if ((nal.data[1] & 0x80) != 0 && !sample.isEmpty())
                samples.push(static_cast<Array<uint8_t>&&>(sample));
            for (int shift = 24; shift >= 0; shift -= 8)
                sample.push(uint8_t(nal.size >> shift));
            sample.append(nal.data, uint32_t(nal.size));
        }
        if (!sample.isEmpty())
            samples.push(static_cast<Array<uint8_t>&&>(sample));
        REQUIRE((!sps.isEmpty() && !pps.isEmpty()));
        const uint8_t head[] = {1, sps[1], sps[2], sps[3], 0xff, 0xe1, uint8_t(sps.count() >> 8), uint8_t(sps.count())};
        config.append(head, 8);
        config.append(sps.span());
        const uint8_t pictures[] = {1, uint8_t(pps.count() >> 8), uint8_t(pps.count())};
        config.append(pictures, 3);
        config.append(pps.span());

        PrMediaH264Decoder* decoder = prMediaH264DecoderCreate();
        REQUIRE(prMediaH264DecoderConfigure(decoder, PrByteView{config.data(), config.count()}) == PrStatus_Ok);
        double period = -1;
        for (const Array<uint8_t>& s : samples) {
            PrMediaH264Picture picture{};
            REQUIRE(prMediaH264DecoderDecode(decoder, PrByteView{s.data(), s.count()}, 4, &picture) == PrStatus_Ok);
            if (picture.decode.idr)
                period += 1;
            presentations.push(period * 1e6 + picture.picOrderCnt);
        }
        prMediaH264DecoderDestroy(decoder);
    }

    PrMediaTrackInfo info() const {
        return PrMediaTrackInfo{
            .id = 1,
            .kind = PrMediaTrackKind_Video,
            .codec = "avc1.64000A",
            .config = PrByteView{config.data(), config.count()},
            .extent = PrUVec2{64, 48},
        };
    }
};

// A picture that a decoder gave, and when it presents.
struct Shown {
    const PrTextureSource* picture;
    double presentation;
};

// Returns the hash of a picture's planes, which it reads on `device`.
uint64_t hashOf(PrGpuDevice* device, const PrTextureSource* picture) {
    const PrTextureDesc& desc = *prTextureSourceDesc(picture);
    PrTextureReadDesc read = prTextureReadDescAll(&desc);
    read.device = device;
    PrTextureRead* reading = prTextureReadCreate(picture, &read);
    REQUIRE(prTextureReadIsDone(reading));
    REQUIRE(prTextureReadStatus(reading) == PrStatus_Ok);
    PrGpuTexture texture = prTextureReadTakeTexture(reading);
    prTextureReadDestroy(reading);
    REQUIRE(texture.id != 0);
    CHECK(desc.format == PrGpuFormat_Gbr8Biplanar420);
    uint64_t hash = kFnvBasis;
    for (uint32_t plane = 0; plane < 2; ++plane) {
        PrUVec2 extent = plane == 0 ? desc.extent : PrUVec2{desc.extent.x / 2, desc.extent.y / 2};
        uint32_t row = extent.x * (plane == 0 ? 1 : 2);
        Array<uint8_t> texels(row * extent.y);
        gpuTextureRead(device, prGpuTexturePlane(device, texture, plane), PrGpuAccessFlag_ShaderRead,
            PrIVec2{0, 0}, PrPixels{texels.data(), row, extent});
        hash = fnv(texels.data(), texels.count(), hash);
    }
    prGpuTextureRelease(device, texture);
    return hash;
}

// Decodes the track on `device`, and returns the hashes of its pictures in presentation order, or none if the device
// does not decode it.
Array<uint64_t> decode(PrGpuDevice* device, const Track& track) {
    PrMediaTrackInfo info = track.info();
    PrMediaSampleDecoder* decoder = nullptr;
    PrStatus status = prMediaSampleDecoderCreateGpu(&info, device, &decoder);
    if (status == PrStatus_NotSupported)
        return {};
    REQUIRE(status == PrStatus_Ok);
    Array<Shown> shown;
    PrMediaSampleSink sink{
        .picture = [](void* PR_NULLABLE context, const PrTextureSource* picture, double presentation) {
            static_cast<Array<Shown>*>(context)->push(Shown{picture, presentation});
        },
        .context = &shown,
    };
    for (uint32_t i = 0; i < track.samples.count(); ++i) {
        const Array<uint8_t>& s = track.samples[i];
        PrMediaBufferedFrame frame{
            .presentation = track.presentations[i],
            .decode = double(i),
            .key = i == 0,
            .bytes = PrByteView{s.data(), s.count()},
        };
        CAPTURE(i);
        REQUIRE(decoder->decodeFn(decoder, &frame, &sink));
    }
    decoder->destroyFn(decoder);
    sortItems(shown.span(), [](const Shown& a, const Shown& b) { return a.presentation < b.presentation; });
    Array<uint64_t> hashes;
    for (const Shown& s : shown) {
        hashes.push(hashOf(device, s.picture));
        prTextureSourceRelease(s.picture);
    }
    return hashes;
}

// A picture that a decoder gave and that was released as it came: its hash, when it presents, and the native object of
// its texture.
struct Released {
    uint64_t hash;
    double presentation;
    uint64_t native;
};

// Returns the native object of the texture that a picture provides on its own device.
uint64_t nativeOf(PrGpuDevice* device, const PrTextureSource* picture) {
    PrTextureReadDesc read = prTextureReadDescAll(prTextureSourceDesc(picture));
    read.device = device;
    PrTextureRead* reading = prTextureReadCreate(picture, &read);
    REQUIRE(prTextureReadStatus(reading) == PrStatus_Ok);
    PrGpuTexture texture = prTextureReadTakeTexture(reading);
    prTextureReadDestroy(reading);
    PrGpuNativeTextureKind kind = PrGpuNativeTextureKind_D3d12;
    if (prGpuDeviceAdoptsTexture(device, PrGpuNativeTextureKind_Vulkan))
        kind = PrGpuNativeTextureKind_Vulkan;
    PrGpuNativeTexture native{};
    REQUIRE(prGpuTextureNative(device, texture, kind, &native));
    prGpuTextureRelease(device, texture);
    return kind == PrGpuNativeTextureKind_Vulkan ? native.vulkan : uint64_t(uintptr_t(native.d3d12));
}

// Decodes the track on `device`, releasing each picture as it comes once it has read it, and returns what it read of
// each in presentation order, or nothing if the device does not decode the track.
Array<Released> decodeReleasing(PrGpuDevice* device, const Track& track) {
    PrMediaTrackInfo info = track.info();
    PrMediaSampleDecoder* decoder = nullptr;
    PrStatus status = prMediaSampleDecoderCreateGpu(&info, device, &decoder);
    if (status == PrStatus_NotSupported)
        return {};
    REQUIRE(status == PrStatus_Ok);
    struct Context {
        PrGpuDevice* device;
        Array<Released> released;
    } context{device, {}};
    PrMediaSampleSink sink{
        .picture = [](void* PR_NULLABLE c, const PrTextureSource* picture, double presentation) {
            Context* context = static_cast<Context*>(c);
            uint64_t native = nativeOf(context->device, picture);
            context->released.push(Released{hashOf(context->device, picture), presentation, native});
            prTextureSourceRelease(picture);
        },
        .context = &context,
    };
    for (uint32_t i = 0; i < track.samples.count(); ++i) {
        const Array<uint8_t>& s = track.samples[i];
        PrMediaBufferedFrame frame{
            .presentation = track.presentations[i],
            .decode = double(i),
            .key = i == 0,
            .bytes = PrByteView{s.data(), s.count()},
        };
        CAPTURE(i);
        REQUIRE(decoder->decodeFn(decoder, &frame, &sink));
    }
    decoder->destroyFn(decoder);
    sortItems(context.released.span(),
        [](const Released& a, const Released& b) { return a.presentation < b.presentation; });
    return static_cast<Array<Released>&&>(context.released);
}

// Runs `test` with a device of each backend that has a video API, which validates the calls of the decoding and reports
// no error.
template <typename Test>
void onEachVideoDevice(Test test) {
    const PrGpuBackend backends[] = {PrGpuBackend_Vulkan, PrGpuBackend_D3d12};
    bool any = false;
    for (PrGpuBackend backend : backends) {
        if (!gpuTests())
            break;
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.validation = true;
        PrGpuDevice* device = nullptr;
        if (gpuDeviceCreate(backend, &options, &device) != PrStatus_Ok)
            continue;
        CAPTURE(prBackendName(prGpuSelectInterface(), backend));
        any = test(device) || any;
        CHECK(prGpuDeviceValidationErrors(device) == 0);
        prGpuDeviceDestroy(device);
    }
    if (!any)
        MESSAGE("no device decodes H.264 with its own video API");
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a GPU's video API decodes each picture as FFmpeg does, with B frames and adaptive reference marking") {
    Track track("h264/b.h264");
    onEachVideoDevice([&](PrGpuDevice* device) {
        Array<uint64_t> hashes = decode(device, track);
        if (hashes.isEmpty())
            return false;
        CHECK(hashes == Array<uint64_t>(kBHashes));
        return true;
    });
}

TEST_CASE("a GPU's video API decodes a baseline stream, whose sliding window keeps two reference frames") {
    Track track("h264/p.h264");
    onEachVideoDevice([&](PrGpuDevice* device) {
        Array<uint64_t> hashes = decode(device, track);
        if (hashes.isEmpty())
            return false;
        CHECK(hashes == Array<uint64_t>(kPHashes));
        return true;
    });
}

TEST_CASE("a GPU's video API decodes a stream whose frame numbers and picture order counts wrap") {
    Track track("h264/long.h264");
    onEachVideoDevice([&](PrGpuDevice* device) {
        Array<uint64_t> hashes = decode(device, track);
        if (hashes.isEmpty())
            return false;
        CHECK(hashes == Array<uint64_t>(kLongHashes));
        return true;
    });
}

TEST_CASE("a GPU's video API decodes into the textures of pictures that were released, rather than new ones") {
    Track track("h264/long.h264");
    onEachVideoDevice([&](PrGpuDevice* device) {
        Array<Released> released = decodeReleasing(device, track);
        if (released.isEmpty())
            return false;
        REQUIRE(released.count() == countOf(kLongHashes));
        Array<uint64_t> natives;
        for (uint32_t i = 0; i < released.count(); ++i) {
            CAPTURE(i);
            CHECK(released[i].hash == kLongHashes[i]);
            if (!natives.contains(released[i].native))
                natives.push(released[i].native);
        }
        // The decoder holds back a picture or two for their order, and a texture returns once lib/gpu is done with it.
        CHECK(natives.count() < released.count() / 4);
        return true;
    });
}

TEST_CASE("a decoded picture provides its texture to its device, a copy to another, and BGRA to a need of RGB") {
    if (!gpuTests())
        return;
    // A picture of 4 x 2 on the platform's device: luma 10 x + y, and the chroma pairs (100, 101) and (102, 103).
    PrGpuDevice* device = nullptr;
    if (gpuDeviceCreate(PrGpuBackend_Default, nullptr, &device) != PrStatus_Ok)
        return;
    const PrGpuFormat format = PrGpuFormat_Gbr8Biplanar420;
    if (!prGpuDeviceSupportsFormat(device, format, PrGpuTextureUsageFlag_Sampled)) {
        prGpuDeviceDestroy(device);
        return;
    }
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, PrUVec2{4, 2}, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureCreate(device, &desc, &texture) == PrStatus_Ok);
    const uint8_t luma[8] = {0, 10, 20, 30, 1, 11, 21, 31};
    const uint8_t chroma[4] = {100, 101, 102, 103};
    PrGpuTextureRegion lumaRegion = prGpuTextureRegion2d(PrUVec2{0, 0}, PrUVec2{4, 2});
    prGpuTextureUpload(device, texture, &lumaRegion, luma, 4, 0);
    PrGpuTextureRegion chromaRegion = prGpuTextureRegion2d(PrUVec2{0, 0}, PrUVec2{2, 1});
    chromaRegion.plane = 1;
    prGpuTextureUpload(device, texture, &chromaRegion, chroma, 4, 0);
    PrColorYcbcr ycbcr{.bitDepth = 8, .subsamplingX = 1, .subsamplingY = 1};
    REQUIRE(prColorYcbcrFromCicp(1, 1, true, &ycbcr));
    const PrTextureSource* picture = mediaGpuPictureCreate(device, texture, PrUVec2{4, 2}, ycbcr);

    // Its own device takes its texture.
    PrTextureReadDesc read = prTextureReadDescAll(prTextureSourceDesc(picture));
    read.device = device;
    PrTextureRead* reading = prTextureReadCreate(picture, &read);
    REQUIRE(prTextureReadStatus(reading) == PrStatus_Ok);
    PrGpuTexture provided = prTextureReadTakeTexture(reading);
    prTextureReadDestroy(reading);
    CHECK(provided.id == texture.id);
    prGpuTextureRelease(device, provided);

    // A device that holds planar textures takes a copy of the planes, and a device that holds none takes nothing.
    PrGpuBackend others[] = {PrGpuBackend_Metal4, PrGpuBackend_Vulkan, PrGpuBackend_Memory};
    for (PrGpuBackend backend : others) {
        PrGpuDevice* other = nullptr;
        if (gpuDeviceCreate(backend, nullptr, &other) != PrStatus_Ok)
            continue;
        CAPTURE(int(backend));
        read.device = other;
        reading = prTextureReadCreate(picture, &read);
        REQUIRE(prTextureReadIsDone(reading));
        if (!prGpuDeviceSupportsFormat(other, format, PrGpuTextureUsageFlag_Sampled)) {
            CHECK(prTextureReadStatus(reading) == PrStatus_NotSupported);
            prTextureReadDestroy(reading);
            prGpuDeviceDestroy(other);
            continue;
        }
        REQUIRE(prTextureReadStatus(reading) == PrStatus_Ok);
        PrGpuTexture copy = prTextureReadTakeTexture(reading);
        prTextureReadDestroy(reading);
        uint8_t texels[8]{};
        gpuTextureRead(other, prGpuTexturePlane(other, copy, 0), PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0},
            PrPixels{texels, 4, PrUVec2{4, 2}});
        CHECK(texels[3] == 30);
        CHECK(texels[4 + 2] == 21);
        gpuTextureRead(other, prGpuTexturePlane(other, copy, 1), PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0},
            PrPixels{texels, 4, PrUVec2{2, 1}});
        CHECK(texels[3] == 103);
        prGpuTextureRelease(other, copy);
        prGpuDeviceDestroy(other);
    }

    // A need that samples no planar format is answered in BGRA, converted from full-range BT.709: luma 30 with Cb 100
    // and Cr 101 is a dark green.
    PrTextureNeed need{
        .samples = [](void* PR_NULLABLE, PrGpuFormat sampled, PrUVec2) { return sampled == PrGpuFormat_Bgra8; },
        .values = PrTextureValues_Encoded,
        .alpha = PrTextureAlpha_Straight,
    };
    const PrTextureSource* bgra = nullptr;
    REQUIRE(prTextureSourceAnswer(picture, &need, &bgra) == PrStatus_Ok);
    REQUIRE(prTextureSourceDesc(bgra)->format == PrGpuFormat_Bgra8);
    read = prTextureReadDescAll(prTextureSourceDesc(bgra));
    reading = prTextureReadCreate(bgra, &read);
    REQUIRE(prTextureReadIsDone(reading));
    REQUIRE(prTextureReadStatus(reading) == PrStatus_Ok);
    const uint8_t* pixels = prTextureReadStorage(reading);
    // R' = Y' + 1.5748 Cr', G' = Y' - 0.1873 Cb' - 0.4681 Cr', B' = Y' + 1.8556 Cb', in eighths of 255.
    float y = 30.0f / 255;
    float cb = 100.0f / 255 - 128.0f / 255;
    float cr = 101.0f / 255 - 128.0f / 255;
    auto expect = [](float value) { return int(value < 0 ? 0 : value > 1 ? 255 : value * 255 + 0.5f); };
    const uint8_t* texel = pixels + 3 * 4;
    auto near = [](uint8_t got, int wanted) { return got + 1 >= wanted && got <= wanted + 1; };
    CHECK(near(texel[2], expect(y + 1.5748f * cr)));
    CHECK(near(texel[1], expect(y - 0.1873f * cb - 0.4681f * cr)));
    CHECK(near(texel[0], expect(y + 1.8556f * cb)));
    CHECK(texel[3] == 255);
    prTextureReadDestroy(reading);
    prTextureSourceRelease(bgra);
    prTextureSourceRelease(picture);
    prGpuDeviceDestroy(device);
}
