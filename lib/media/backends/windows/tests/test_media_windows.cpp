#include "pr/array.h"
#include "pr/blob_ref.h"
#include "pr/media_windows.h"
#include "pr/mem.h"
#include "pr/thread.h"

#include "media/tests/media_test_movie.h"

#include "tools/harness/test.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>

namespace pr_impl {

namespace {

// A frame that releases its picture.
struct HeldFrame : PrMediaFrame {
    HeldFrame() : PrMediaFrame{} {}
    HeldFrame(const HeldFrame&) = delete;
    ~HeldFrame() { prTextureSourceRelease(picture); }
};

// Asks for the frame at `seconds` until the decoder answers the frame that shows there, for up to five seconds. A
// decoder answers the last frame that it decoded until it catches up. Each answer replaces the frame in `*out`.
bool waitForFrame(PrMediaDecoder* decoder, double seconds, HeldFrame* out) {
    for (int i = 0; i < 5000; ++i) {
        prTextureSourceRelease(out->picture);
        *static_cast<PrMediaFrame*>(out) = PrMediaFrame{};
        if (prMediaDecoderFrame(decoder, seconds, out) && out->current)
            return true;
        prThreadSleep(1);
    }
    return false;
}

bool samplesNothing(void* PR_NULLABLE, PrGpuFormat, PrUVec2) {
    return false;
}

// The BGRA texels of a frame's picture in memory, as a consumer that does not sample Y'CbCr reads it.
struct FrameTexels {
    Array<uint8_t> texels;
    PrUVec2 extent{};

    explicit FrameTexels(const PrMediaFrame& frame) {
        PrTextureNeed need{
            .samples = samplesNothing,
            .values = PrTextureValues_Encoded,
            .alpha = PrTextureAlpha_Straight,
        };
        const PrTextureSource* answer = nullptr;
        REQUIRE(prTextureSourceAnswer(frame.picture, &need, &answer) == PrStatus_Ok);
        const PrTextureDesc& desc = *prTextureSourceDesc(answer);
        REQUIRE(desc.format == PrGpuFormat_Bgra8);
        PrTextureReadDesc readDesc = prTextureReadDescAll(&desc);
        PrTextureRead* read = prTextureReadCreate(answer, &readDesc);
        REQUIRE(prTextureReadIsDone(read));
        REQUIRE(prTextureReadStatus(read) == PrStatus_Ok);
        texels.append(PrByteView{prTextureReadStorage(read), prTextureLevelSize(&desc, 0)});
        extent = desc.extent;
        prTextureReadDestroy(read);
        prTextureSourceRelease(answer);
    }
};

// Returns byte `channel` of the center pixel of a frame's picture.
uint8_t centerChannel(const PrMediaFrame& frame, uint32_t channel) {
    FrameTexels texels(frame);
    PrUVec2 extent = texels.extent;
    return texels.texels[((extent.y / 2) * extent.x + extent.x / 2) * 4 + channel];
}

// Returns the extent of a frame's picture.
PrUVec2 extentOf(const PrMediaFrame& frame) {
    return prTextureSourceDesc(frame.picture)->extent;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the Media Foundation codec reads a movie from memory and decodes the frame that shows at each time") {
    PrMediaCodec* codec = prMediaWindowsCreate();
    REQUIRE(codec != nullptr);
    const Array<uint8_t>& bytes = movie();
    REQUIRE(!bytes.isEmpty());
    PrMediaDecoder* decoder = nullptr;
    PrMediaInfo info{};
    REQUIRE(prMediaDecoderCreate(codec, BlobRef::adopt(prBlobCopy(bytes)), PrMediaDecodeFlag_All, nullptr, &decoder, &info) ==
        PrStatus_Ok);
    CHECK(info.hasVideo);
    CHECK(!info.hasAudio);
    CHECK(info.videoExtent.x == kWidth);
    CHECK(info.videoExtent.y == kHeight);
    CHECK(info.duration == doctest::Approx(1.0).epsilon(0.05));
    CHECK(prMediaDecoderHasFrames(decoder));

    HeldFrame frame;
    REQUIRE(waitForFrame(decoder, 0, &frame));
    CHECK(frame.time == 0);
    CHECK(extentOf(frame) == PrUVec2{kWidth, kHeight});
    CHECK(centerChannel(frame, 2) <= redOf(0) + 16);
    CHECK(centerChannel(frame, 3) == 255);
    uint64_t first = frame.serial;
    // The same time answers the same frame, and its same picture.
    HeldFrame again;
    REQUIRE(prMediaDecoderFrame(decoder, 0.01, &again));
    CHECK(again.serial == first);
    CHECK(again.picture == frame.picture);

    // Playing forward reaches each frame in turn, and a time between frames answers the earlier one.
    REQUIRE(waitForFrame(decoder, 10.5 / kFramesPerSecond, &frame));
    CHECK(frame.time == doctest::Approx(10.0 / kFramesPerSecond));
    CHECK(int(centerChannel(frame, 2)) == doctest::Approx(redOf(10)).epsilon(0.15));

    // A time before what the decoder kept seeks back.
    REQUIRE(waitForFrame(decoder, 2.5 / kFramesPerSecond, &frame));
    CHECK(frame.time == doctest::Approx(2.0 / kFramesPerSecond));
    CHECK(frame.serial != first);

    // A time far past what the decoder reached seeks ahead, and the frames from the key frame up to it are dropped.
    REQUIRE(waitForFrame(decoder, 27.5 / kFramesPerSecond, &frame));
    CHECK(frame.time == doctest::Approx(27.0 / kFramesPerSecond));
    CHECK(int(centerChannel(frame, 2)) == doctest::Approx(redOf(27)).epsilon(0.15));

    // The last frame shows from its time on.
    REQUIRE(waitForFrame(decoder, 0.99, &frame));
    CHECK(frame.time == doctest::Approx(29.0 / kFramesPerSecond));
    prMediaDecoderDestroy(decoder);

    // Bytes that are no container that Media Foundation reads are not supported, and a container's start is corrupt.
    Array<uint8_t> noise(256);
    prMemFill(noise.data(), 0x5a, noise.count());
    CHECK(prMediaDecoderCreate(codec, BlobRef::adopt(prBlobCopy(noise)), PrMediaDecodeFlag_All, nullptr, &decoder, &info) ==
        PrStatus_NotSupported);
    CHECK(decoder == nullptr);
    Array<uint8_t> truncated;
    truncated.append(bytes.data(), 16);
    CHECK(prMediaDecoderCreate(codec, BlobRef::adopt(prBlobCopy(truncated)), PrMediaDecodeFlag_All, nullptr, &decoder, &info) !=
        PrStatus_Ok);
    CHECK(decoder == nullptr);
    prMediaCodecDestroy(codec);
}

TEST_CASE("the Media Foundation codec decodes for a thread in a single-threaded apartment, as a window's thread is") {
    PrThread thread{};
    bool decoded = false;
    prThreadStart(&thread, [](void* context) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        PrMediaCodec* codec = prMediaWindowsCreate();
        const Array<uint8_t>& bytes = movie();
        PrMediaDecoder* decoder = nullptr;
        PrMediaInfo info{};
        if (prMediaDecoderCreate(codec, BlobRef::adopt(prBlobCopy(bytes)), PrMediaDecodeFlag_All, nullptr, &decoder, &info) ==
                PrStatus_Ok) {
            HeldFrame frame;
            *static_cast<bool*>(context) = waitForFrame(decoder, 5.5 / kFramesPerSecond, &frame);
            prMediaDecoderDestroy(decoder);
        }
        prMediaCodecDestroy(codec);
        CoUninitialize();
    }, &decoded);
    prThreadJoin(&thread);
    CHECK(decoded);
}

TEST_CASE("the Media Foundation codec answers a type by its container and the decoders that the system has") {
    PrMediaCodec* codec = prMediaWindowsCreate();
    REQUIRE(codec != nullptr);
    CHECK(prMediaCodecSupportsType(codec, "video/mp4") == PrMediaSupport_Maybe);
    CHECK(prMediaCodecSupportsType(codec, " Video/MP4 ; codecs=\"avc1.42E01E, mp4a.40.2\"") == PrMediaSupport_Probably);
    CHECK(prMediaCodecSupportsType(codec, "video/mp4; codecs=\"nope\"") == PrMediaSupport_No);
    CHECK(prMediaCodecSupportsType(codec, "text/plain") == PrMediaSupport_No);
    CHECK(prMediaCodecSupportsType(codec, "") == PrMediaSupport_No);
    prMediaCodecDestroy(codec);
}
