// lib/zstd's stress test (./dev.sh stress zstd): each stream of the fixtures, tests/fixtures, with each byte flipped
// and each proper prefix, which the decoder fails or decodes to something, and never reads or writes past what it was
// given (tools/harness/stream_damage.h). The streams are small on purpose, since a case decodes every change of every
// byte, and each reaches a part of the decoder that the others do not: Zstandard frames with checksums and content
// sizes at levels 1 to 19 and small windows, from zstd 1.5. What the cases cannot see, a read or a write out of bounds,
// the sanitizer build sees: `./dev.sh stress asan zstd`.

#include "pr/blob.h"
#include "pr/blob_ref.h"
#include "pr/file.h"
#include "pr/zstd.h"

#include "tools/harness/harness_files.h"
#include "tools/harness/stream_damage.h"
#include "tools/harness/stress.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// The Zstandard decoder, as stream_damage.h takes a codec.
struct Zstd {
    using Decoder = PrZstdDecoder;
    static PrZstdDecoder* create() { return prZstdDecoderCreate(kPrZstdDefaultWindowLimit); }
    static void destroy(PrZstdDecoder* d) { prZstdDecoderDestroy(d); }
    static PrStatus read(PrZstdDecoder* d, PrByteView in, bool final, uint8_t* out, size_t capacity, size_t* consumed,
            size_t* written, uint8_t* progress) {
        PrZstdRead r{};
        PrStatus status = prZstdDecoderRead(d, in, final, out, capacity, &r);
        *consumed = r.consumed;
        *written = r.written;
        *progress = r.progress;
        return status;
    }
    static constexpr uint8_t kInput = PrZstdProgress_Input;
    static constexpr uint8_t kOutput = PrZstdProgress_Output;
};

// Returns true if the first frame of a Zstandard file ends with a checksum of its content: the frame header's
// descriptor, after the magic number, sets the Content_Checksum_flag.
bool zstdChecksummed(PrByteView file) {
    return file.size > 4 && (file.data[4] & 0x04) != 0;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("zstd: a stream with any byte flipped decodes or fails, and never past what it was given") {
    for (const String& path : stressFixtures(PR_FIXTURES_DIR)) {
        CAPTURE(path);
        BlobRef file = BlobRef::adopt(prFileOpen(systemFiles(), path));
        REQUIRE(file.get() != nullptr);
        PrByteView bytes = prBlobBytes(file.get());
        CHECK(streamFlips<Zstd>(bytes, zstdChecksummed(bytes)) == "");
    }
}

TEST_CASE("zstd: no proper prefix of a stream decodes whole, and none is read past its end") {
    for (const String& path : stressFixtures(PR_FIXTURES_DIR)) {
        CAPTURE(path);
        BlobRef file = BlobRef::adopt(prFileOpen(systemFiles(), path));
        REQUIRE(file.get() != nullptr);
        CHECK(streamCut<Zstd>(prBlobBytes(file.get())) == "");
    }
}
