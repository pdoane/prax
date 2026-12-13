// The sweeps of damaged streams that the stress tests of the codecs share (./dev.sh stress zstd, brotli and lzfse): a
// stream with each byte flipped, and each proper prefix of it, decoded by a codec's streaming decoder, which fails or
// decodes to something, and never reads or writes past what it was given.
//
// A codec is a type with a decoder's type, Decoder; static create, destroy and read functions, read taking the input,
// whether it is the last, the room for output, and returning what it consumed and wrote and its progress; and kInput
// and kOutput, the progress of a decoder that waits for more input or more room.

#pragma once

#include "pr/array.h"
#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/format.h"
#include "pr/min_max.h"
#include "pr/status.h"
#include "pr/string.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

using namespace pr;

// The flips of each byte.
constexpr uint8_t kStreamFlips[] = {0x01, 0x80, 0xff};

// How a decode ended: Done, Truncated, Failed, or Broken if the decoder broke its contract, by reading or writing past
// what it was given or by making no progress.
enum {
    Ended_Done,
    Ended_Truncated,
    Ended_Failed,
    Ended_Broken,
};
typedef uint8_t Ended;

// How a decode ended, and what it decoded.
struct Decoded {
    Ended ended = Ended_Failed;
    String text;
};

// Decodes `input` in pieces of `inputChunk` bytes into an output of `outputChunk` bytes.
template <typename Codec>
Decoded decode(PrByteView input, size_t inputChunk, size_t outputChunk) {
    typename Codec::Decoder* decoder = Codec::create();
    Decoded decoded;
    Array<uint8_t> output(outputChunk);
    size_t at = 0;
    for (;;) {
        const size_t size = min(inputChunk, input.size - at);
        size_t consumed = 0;
        size_t written = 0;
        uint8_t progress = 0;
        PrStatus status = Codec::read(decoder, PrByteView{input.data + at, size}, at + size == input.size,
            output.data(), output.count(), &consumed, &written, &progress);
        if (consumed > size || written > output.count()) {
            decoded.ended = Ended_Broken;
            break;
        }
        decoded.text.append(PrStringView{reinterpret_cast<const char*>(output.data()), written});
        at += consumed;
        if (status != PrStatus_Ok) {
            decoded.ended = status == PrStatus_Truncated ? Ended_Truncated : Ended_Failed;
            break;
        }
        if (progress != Codec::kInput && progress != Codec::kOutput) {
            decoded.ended = Ended_Done;
            break;
        }
        if (consumed == 0 && written == 0 && progress != Codec::kInput) {
            decoded.ended = Ended_Broken;
            break;
        }
    }
    Codec::destroy(decoder);
    return decoded;
}

// A copy of exactly `bytes`, so that a read past them is a read past the allocation.
inline Array<uint8_t> copyOf(PrByteView bytes) {
    Array<uint8_t> out;
    out.append(bytes.data, uint32_t(bytes.size));
    return out;
}

// Returns what went wrong with `file` with each byte flipped, decoded in pieces and whole, or an empty string. A
// decoder keeps its contract, and if `checksummed`, a stream that still decodes decodes to what the file does.
template <typename Codec>
String streamFlips(PrByteView file, bool checksummed) {
    Decoded expected = decode<Codec>(file, file.size, 1u << 20);
    if (expected.ended != Ended_Done)
        return "the file does not decode";
    Array<uint8_t> bytes = copyOf(file);
    for (uint32_t at = 0; at < bytes.count(); ++at) {
        for (uint8_t flip : kStreamFlips) {
            bytes[at] ^= flip;
            PrByteView changed{bytes.data(), bytes.count()};
            const Decoded tries[] = {decode<Codec>(changed, 37, 1000), decode<Codec>(changed, changed.size, 1u << 20)};
            for (const Decoded& got : tries) {
                if (got.ended == Ended_Broken)
                    return format("byte {} flipped by {:#04x}: the decoder broke its contract", at, flip);
                if (checksummed && got.ended == Ended_Done && got.text != expected.text)
                    return format("byte {} flipped by {:#04x}: decodes to other content past its checksum", at, flip);
            }
            bytes[at] ^= flip;
        }
    }
    return {};
}

// Returns what went wrong with any proper prefix of `file`, decoded in pieces and whole, which does not decode whole,
// or an empty string.
template <typename Codec>
String streamCut(PrByteView file) {
    for (size_t size = 0; size < file.size; ++size) {
        Array<uint8_t> prefix = copyOf(PrByteView{file.data, size});
        PrByteView cut{prefix.data(), prefix.count()};
        const Decoded tries[] = {decode<Codec>(cut, size + 1, 4096), decode<Codec>(cut, 3, 100)};
        for (const Decoded& got : tries) {
            if (got.ended == Ended_Broken)
                return format("the prefix of {} bytes: the decoder broke its contract", size);
            if (got.ended == Ended_Done)
                return format("the prefix of {} bytes decodes whole", size);
        }
    }
    return {};
}

} // namespace harness

PR_ASSUME_NONNULL_END
