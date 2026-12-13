// lib/webp's stress test (./dev.sh stress webp): each file of the fixtures, tests/fixtures, with each byte flipped and
// each proper prefix, which the decoder fails or decodes to something, and never reads or writes past what it was
// given. The files, lossless, lossy, alpha, animated and extended, one for each feature, are from libwebp 1.6.0's
// tools. What the cases cannot see, a read or a write out of bounds, the sanitizer build sees: `./dev.sh stress asan
// webp`.

#include "pr/array.h"
#include "pr/blob.h"
#include "pr/blob_ref.h"
#include "pr/file.h"
#include "pr/string.h"
#include "pr/webp.h"

#include "tools/harness/harness_files.h"
#include "tools/harness/stress.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

constexpr uint8_t kFlips[] = {0x01, 0x80, 0xff};

// A copy of exactly `bytes`, so that a read past them is a read past the allocation.
Array<uint8_t> copyOf(PrByteView bytes) {
    Array<uint8_t> out;
    out.append(bytes.data, uint32_t(bytes.size));
    return out;
}

// Opens `bytes` and reads every frame. A changed byte can claim a far larger image than the file's own: past a million
// pixels, the image is refused.
PrStatus webpRead(PrByteView bytes) {
    PrWebpLimits limits = prWebpLimitsDefault();
    limits.pixels = 1u << 20;
    PrWebpDecoder* decoder = nullptr;
    const PrStatus opened = prWebpDecoderCreate(bytes, &limits, bytes.size, &decoder);
    if (decoder == nullptr)
        return opened;
    const PrWebpInfo& info = *prWebpDecoderInfo(decoder);
    const uint32_t size = info.alpha ? 4 : 3;
    Array<uint8_t> native(size_t(info.extent.x) * info.extent.y * size);
    PrStatus status = PrStatus_Ok;
    for (uint32_t frame = 0; frame < info.frameCount && status == PrStatus_Ok; ++frame)
        status = prWebpDecoderRead(decoder, frame, PrPixels{native.data(), info.extent.x * size, info.extent});
    prWebpDecoderDestroy(decoder);
    return status == PrStatus_Ok ? opened : status;
}

String webpFlips(PrByteView file) {
    if (webpRead(file) != PrStatus_Ok)
        return "the file does not decode";
    for (uint32_t at = 0; at < file.size; ++at) {
        for (uint8_t flip : kFlips) {
            Array<uint8_t> bytes = copyOf(file);
            bytes[at] ^= flip;
            webpRead(PrByteView{bytes.data(), bytes.count()});
        }
    }
    return {};
}

String webpCut(PrByteView file) {
    for (size_t size = 0; size < file.size; ++size) {
        Array<uint8_t> bytes = copyOf(PrByteView{file.data, size});
        if (webpRead(PrByteView{bytes.data(), bytes.count()}) == PrStatus_Ok)
            return format("the prefix of {} bytes reads whole", size);
    }
    return {};
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("webp: a file with any byte flipped decodes or fails, and never past what it was given") {
    for (const String& path : stressFixtures(PR_FIXTURES_DIR)) {
        CAPTURE(path);
        BlobRef file = BlobRef::adopt(prFileOpen(systemFiles(), path));
        REQUIRE(file.get() != nullptr);
        CHECK(webpFlips(prBlobBytes(file.get())) == "");
    }
}

TEST_CASE("webp: no proper prefix of a file reads whole, and none is read past its end") {
    for (const String& path : stressFixtures(PR_FIXTURES_DIR)) {
        CAPTURE(path);
        BlobRef file = BlobRef::adopt(prFileOpen(systemFiles(), path));
        REQUIRE(file.get() != nullptr);
        CHECK(webpCut(prBlobBytes(file.get())) == "");
    }
}
