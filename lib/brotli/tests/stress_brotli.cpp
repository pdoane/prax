// lib/brotli's stress test (./dev.sh stress brotli): each stream of the fixtures, tests/fixtures, with each byte
// flipped and each proper prefix, which the decoder fails or decodes to something, and never reads or writes past what
// it was given (tools/harness/stream_damage.h). The streams are small on purpose, since a case decodes every change of
// every byte, and each reaches a part of the decoder that the others do not: Brotli streams at qualities 0 to 11, with
// small windows, of text that the encoder codes with dictionary words, from the reference encoder. What the cases
// cannot see, a read or a write out of bounds, the sanitizer build sees: `./dev.sh stress asan brotli`.

#include "pr/blob.h"
#include "pr/blob_ref.h"
#include "pr/brotli.h"
#include "pr/file.h"

#include "tools/harness/harness_files.h"
#include "tools/harness/stream_damage.h"
#include "tools/harness/stress.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// The Brotli decoder, as stream_damage.h takes a codec.
struct Brotli {
    using Decoder = PrBrotliDecoder;
    static PrBrotliDecoder* create() { return prBrotliDecoderCreate(); }
    static void destroy(PrBrotliDecoder* d) { prBrotliDecoderDestroy(d); }
    static PrStatus read(PrBrotliDecoder* d, PrByteView in, bool final, uint8_t* out, size_t capacity, size_t* consumed,
            size_t* written, uint8_t* progress) {
        PrBrotliRead r{};
        PrStatus status = prBrotliDecoderRead(d, in, final, out, capacity, &r);
        *consumed = r.consumed;
        *written = r.written;
        *progress = r.progress;
        return status;
    }
    static constexpr uint8_t kInput = PrBrotliProgress_Input;
    static constexpr uint8_t kOutput = PrBrotliProgress_Output;
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("brotli: a stream with any byte flipped decodes or fails, and never past what it was given") {
    for (const String& path : stressFixtures(PR_FIXTURES_DIR)) {
        CAPTURE(path);
        BlobRef file = BlobRef::adopt(prFileOpen(systemFiles(), path));
        REQUIRE(file.get() != nullptr);
        PrByteView bytes = prBlobBytes(file.get());
        CHECK(streamFlips<Brotli>(bytes, false) == "");
    }
}

TEST_CASE("brotli: no proper prefix of a stream decodes whole, and none is read past its end") {
    for (const String& path : stressFixtures(PR_FIXTURES_DIR)) {
        CAPTURE(path);
        BlobRef file = BlobRef::adopt(prFileOpen(systemFiles(), path));
        REQUIRE(file.get() != nullptr);
        CHECK(streamCut<Brotli>(prBlobBytes(file.get())) == "");
    }
}
