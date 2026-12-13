// lib/lzfse's stress test (./dev.sh stress lzfse): each stream of the fixtures, tests/fixtures, with each byte flipped
// and each proper prefix, which the decoder fails or decodes to something, and never reads or writes past what it was
// given (tools/harness/stream_damage.h). The streams are small on purpose, since a case decodes every change of every
// byte, and each reaches a part of the decoder that the others do not: LZFSE streams of LZVN, of both header versions,
// and with the farthest match that LZFSE codes, from Apple's encoder. What the cases cannot see, a read or a write out
// of bounds, the sanitizer build sees: `./dev.sh stress asan lzfse`.

#include "pr/blob.h"
#include "pr/blob_ref.h"
#include "pr/file.h"
#include "pr/lzfse.h"

#include "tools/harness/harness_files.h"
#include "tools/harness/stream_damage.h"
#include "tools/harness/stress.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// The LZFSE decoder, as stream_damage.h takes a codec.
struct Lzfse {
    using Decoder = PrLzfseDecoder;
    static PrLzfseDecoder* create() { return prLzfseDecoderCreate(); }
    static void destroy(PrLzfseDecoder* d) { prLzfseDecoderDestroy(d); }
    static PrStatus read(PrLzfseDecoder* d, PrByteView in, bool final, uint8_t* out, size_t capacity, size_t* consumed,
            size_t* written, uint8_t* progress) {
        PrLzfseRead r{};
        PrStatus status = prLzfseDecoderRead(d, in, final, out, capacity, &r);
        *consumed = r.consumed;
        *written = r.written;
        *progress = r.progress;
        return status;
    }
    static constexpr uint8_t kInput = PrLzfseProgress_Input;
    static constexpr uint8_t kOutput = PrLzfseProgress_Output;
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("lzfse: a stream with any byte flipped decodes or fails, and never past what it was given") {
    for (const String& path : stressFixtures(PR_FIXTURES_DIR)) {
        CAPTURE(path);
        BlobRef file = BlobRef::adopt(prFileOpen(systemFiles(), path));
        REQUIRE(file.get() != nullptr);
        PrByteView bytes = prBlobBytes(file.get());
        CHECK(streamFlips<Lzfse>(bytes, false) == "");
    }
}

TEST_CASE("lzfse: no proper prefix of a stream decodes whole, and none is read past its end") {
    for (const String& path : stressFixtures(PR_FIXTURES_DIR)) {
        CAPTURE(path);
        BlobRef file = BlobRef::adopt(prFileOpen(systemFiles(), path));
        REQUIRE(file.get() != nullptr);
        CHECK(streamCut<Lzfse>(prBlobBytes(file.get())) == "");
    }
}
