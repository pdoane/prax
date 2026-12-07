#include "pr/array.h"
#include "pr/blob_ref.h"
#include "pr/media_builtin.h"
#include "pr/mem.h"
#include "pr/span.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

void appendU32(Array<uint8_t>* out, uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8)
        out->push(uint8_t(value >> shift));
}

// Returns a box of `type` around `payload`.
Array<uint8_t> box(const char* type, const Array<uint8_t>& payload) {
    Array<uint8_t> out;
    appendU32(&out, 8 + payload.count());
    out.append(reinterpret_cast<const uint8_t*>(type), 4);
    out.append(payload.span());
    return out;
}

// Returns the parts one after another.
Array<uint8_t> join(Span<const Array<uint8_t>> parts) {
    Array<uint8_t> out;
    for (const Array<uint8_t>& part : parts)
        out.append(part.span());
    return out;
}

// Returns track `id`, whose handler is `handler`, of `width` by `height` as its tkhd box declares, with one sample
// entry and no samples.
Array<uint8_t> track(uint32_t id, const char* handler, uint32_t width, uint32_t height) {
    Array<uint8_t> header(12);
    appendU32(&header, id);
    header.resize(76);
    appendU32(&header, width << 16);
    appendU32(&header, height << 16);
    Array<uint8_t> media(12);
    appendU32(&media, 1000);
    media.resize(24);
    Array<uint8_t> named(8);
    named.append(reinterpret_cast<const uint8_t*>(handler), 4);
    named.resize(named.count() + 12);
    Array<uint8_t> descriptions(4);
    appendU32(&descriptions, 1);
    descriptions.append(box("mp4v", Array<uint8_t>(78)).span());
    const Array<uint8_t> mdia[] = {
        box("mdhd", media),
        box("hdlr", named),
        box("minf", box("stbl", box("stsd", descriptions))),
    };
    const Array<uint8_t> parts[] = {box("tkhd", header), box("mdia", join(mdia))};
    return box("trak", join(parts));
}

// Returns a movie of `milliseconds` with the tracks.
Array<uint8_t> movie(uint32_t milliseconds, const Array<uint8_t>& tracks) {
    Array<uint8_t> header(12);
    appendU32(&header, 1000);
    appendU32(&header, milliseconds);
    header.resize(header.count() + 80);
    Array<uint8_t> brand({'i', 's', 'o', 'm', 0, 0, 0, 0});
    const Array<uint8_t> moov[] = {box("mvhd", header), tracks};
    const Array<uint8_t> parts[] = {box("ftyp", brand), box("moov", join(moov))};
    return join(parts);
}

// Appends `value` in `count` little-endian bytes.
void appendLe(Array<uint8_t>* out, uint64_t value, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        out->push(uint8_t(value >> (8 * i)));
}

// Appends `value` in `count` big-endian bytes.
void appendBe(Array<uint8_t>* out, uint64_t value, uint32_t count) {
    for (uint32_t i = count; i-- > 0;)
        out->push(uint8_t(value >> (8 * i)));
}

void appendText(Array<uint8_t>* out, const char* text, uint32_t count) {
    out->append(reinterpret_cast<const uint8_t*>(text), count);
}

// Returns an EBML element of the ID `id`, `idLength` bytes long, around `payload`, which is under 127 bytes.
Array<uint8_t> element(uint32_t id, uint32_t idLength, const Array<uint8_t>& payload) {
    Array<uint8_t> out;
    appendBe(&out, id, idLength);
    out.push(uint8_t(0x80 | payload.count()));
    out.append(payload.span());
    return out;
}

// Reads `bytes` with `codec`, into `info`. Returns the status.
PrStatus readInfo(PrMediaCodec* codec, const Array<uint8_t>& bytes, PrMediaInfo* info) {
    PrMediaDecoder* decoder = nullptr;
    PrStatus status = prMediaDecoderCreate(codec, BlobRef::adopt(prBlobCopy(bytes)), 0, nullptr, &decoder, info);
    prMediaDecoderDestroy(decoder);
    return status;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the built-in codec reads a movie's duration and its first video track's extent, and decodes no frames") {
    PrMediaCodec* codec = prMediaBuiltinCreate();
    const Array<uint8_t> tracks[] = {track(1, "soun", 0, 0), track(2, "vide", 320, 240), track(3, "vide", 8, 8)};
    Array<uint8_t> bytes = movie(2500, join(tracks));
    PrMediaDecoder* decoder = nullptr;
    PrMediaInfo info{};
    REQUIRE(prMediaDecoderCreate(codec, BlobRef::adopt(prBlobCopy(bytes)), PrMediaDecodeFlag_All, nullptr, &decoder, &info) ==
        PrStatus_Ok);
    CHECK(info.duration == 2.5);
    CHECK(info.hasVideo);
    CHECK(info.hasAudio);
    CHECK(info.videoExtent.x == 320);
    CHECK(info.videoExtent.y == 240);
    CHECK(!prMediaDecoderHasFrames(decoder));
    PrMediaFrame frame{};
    CHECK(!prMediaDecoderFrame(decoder, 0, &frame));
    prMediaDecoderDestroy(decoder);

    Array<uint8_t> audio = movie(1000, track(1, "soun", 0, 0));
    REQUIRE(prMediaDecoderCreate(codec, BlobRef::adopt(prBlobCopy(audio)), PrMediaDecodeFlag_All, nullptr, &decoder,
        &info) == PrStatus_Ok);
    CHECK(!info.hasVideo);
    CHECK(info.videoExtent.x == 0);
    prMediaDecoderDestroy(decoder);

    // A resource without a movie header, or without a file type box, is not a movie.
    Array<uint8_t> untimed = box("ftyp", Array<uint8_t>(8));
    CHECK(prMediaDecoderCreate(codec, BlobRef::adopt(prBlobCopy(untimed)), PrMediaDecodeFlag_All, nullptr, &decoder, &info) ==
        PrStatus_NotSupported);
    CHECK(decoder == nullptr);
    Array<uint8_t> noise(64);
    prMemFill(noise.data(), 0x5a, noise.count());
    CHECK(prMediaDecoderCreate(codec, BlobRef::adopt(prBlobCopy(noise)), PrMediaDecodeFlag_All, nullptr, &decoder, &info) ==
        PrStatus_NotSupported);
    prMediaCodecDestroy(codec);
}

TEST_CASE("the built-in codec answers maybe for a container that it reads, and probably for codecs that it holds") {
    PrMediaCodec* codec = prMediaBuiltinCreate();
    CHECK(prMediaCodecSupportsType(codec, "video/mp4") == PrMediaSupport_Maybe);
    CHECK(prMediaCodecSupportsType(codec, "video/webm") == PrMediaSupport_Maybe);
    CHECK(prMediaCodecSupportsType(codec, "audio/mpeg") == PrMediaSupport_Maybe);
    CHECK(prMediaCodecSupportsType(codec, " Audio/MP4 ; codecs=\"mp4a.40.2\"") == PrMediaSupport_Probably);
    CHECK(prMediaCodecSupportsType(codec, "video/webm; codecs=\"vp8, vorbis\"") == PrMediaSupport_Probably);
    CHECK(prMediaCodecSupportsType(codec, "audio/wav; codecs=1") == PrMediaSupport_Probably);
    // A codec that the container does not hold, or any codec of a container without codecs, is not read.
    CHECK(prMediaCodecSupportsType(codec, "video/webm; codecs=\"vp8, bogus\"") == PrMediaSupport_No);
    CHECK(prMediaCodecSupportsType(codec, "audio/ogg; codecs=mp4a.40.2") == PrMediaSupport_No);
    CHECK(prMediaCodecSupportsType(codec, "audio/midi") == PrMediaSupport_No);
    CHECK(prMediaCodecSupportsType(codec, "audio/mpeg; codecs=mp3") == PrMediaSupport_Probably);
    CHECK(prMediaCodecSupportsType(codec, "audio/flac; codecs=flac") == PrMediaSupport_Probably);
    CHECK(prMediaCodecSupportsType(codec, "audio/aiff; codecs=flac") == PrMediaSupport_No);
    CHECK(prMediaCodecSupportsType(codec, "") == PrMediaSupport_No);
    prMediaCodecDestroy(codec);
}

TEST_CASE("the built-in codec reads the duration of each audio and video container that it identifies by its bytes") {
    PrMediaCodec* codec = prMediaBuiltinCreate();
    PrMediaInfo info{};

    SUBCASE("WAVE: the data chunk's bytes over the byte rate, though the bytes end before the data does") {
        Array<uint8_t> bytes;
        appendText(&bytes, "RIFF", 4);
        appendLe(&bytes, 36 + 16000, 4);
        appendText(&bytes, "WAVEfmt ", 8);
        appendLe(&bytes, 16, 4);
        appendLe(&bytes, 1, 2);
        appendLe(&bytes, 1, 2);
        appendLe(&bytes, 8000, 4);
        appendLe(&bytes, 16000, 4);
        appendLe(&bytes, 2, 2);
        appendLe(&bytes, 16, 2);
        appendText(&bytes, "data", 4);
        appendLe(&bytes, 16000, 4);
        appendLe(&bytes, 0, 4);
        REQUIRE(readInfo(codec, bytes, &info) == PrStatus_Ok);
        CHECK(info.duration == 1.0);
        CHECK(info.hasAudio);
        CHECK(!info.hasVideo);
    }
    SUBCASE("AIFF: the sample frames over the extended-precision sample rate") {
        Array<uint8_t> bytes;
        appendText(&bytes, "FORM", 4);
        appendBe(&bytes, 4 + 8 + 18, 4);
        appendText(&bytes, "AIFFCOMM", 8);
        appendBe(&bytes, 18, 4);
        appendBe(&bytes, 1, 2);
        appendBe(&bytes, 22050, 4);
        appendBe(&bytes, 16, 2);
        appendBe(&bytes, 0x400e, 2);                    // 44100 as an 80-bit extended float
        appendBe(&bytes, 0xac44000000000000, 8);
        REQUIRE(readInfo(codec, bytes, &info) == PrStatus_Ok);
        CHECK(info.duration == 0.5);
        CHECK(info.hasAudio);
    }
    SUBCASE("MP3: the samples of its frames after an ID3 tag") {
        Array<uint8_t> bytes;
        appendText(&bytes, "ID3", 3);
        appendBe(&bytes, 0x0400, 2);
        bytes.push(0);
        appendBe(&bytes, 0, 4);
        // Two MPEG-1 layer III frames at 128 kb/s and 44.1 kHz, 417 bytes each.
        for (int i = 0; i < 2; ++i) {
            appendBe(&bytes, 0xfffb9064, 4);
            bytes.resize(bytes.count() + 413);
        }
        REQUIRE(readInfo(codec, bytes, &info) == PrStatus_Ok);
        CHECK(info.duration == 2 * 1152 / 44100.0);
        CHECK(info.hasAudio);
    }
    SUBCASE("FLAC: STREAMINFO's total samples over its sample rate") {
        Array<uint8_t> bytes;
        appendText(&bytes, "fLaC", 4);
        appendBe(&bytes, 0x80000022, 4);
        appendBe(&bytes, 4096, 2);
        appendBe(&bytes, 4096, 2);
        appendBe(&bytes, 0, 6);
        appendBe(&bytes, uint64_t(16000) << 44 | uint64_t(15) << 36 | 8000, 8);
        bytes.resize(bytes.count() + 16);
        REQUIRE(readInfo(codec, bytes, &info) == PrStatus_Ok);
        CHECK(info.duration == 0.5);
        CHECK(info.hasAudio);
    }
    SUBCASE("Ogg Vorbis: the last page's granule position over the identification header's sample rate") {
        Array<uint8_t> bytes;
        auto page = [&](uint64_t granule, const Array<uint8_t>& packet, uint32_t serial = 1) {
            appendText(&bytes, "OggS", 4);
            bytes.push(0);
            bytes.push(granule == 0 ? 2 : 4);
            appendLe(&bytes, granule, 8);
            appendLe(&bytes, serial, 4);
            appendLe(&bytes, 0, 4);
            appendLe(&bytes, 0, 4);
            bytes.push(packet.count() != 0 ? 1 : 0);
            if (packet.count() != 0)
                bytes.push(uint8_t(packet.count()));
            bytes.append(packet.span());
        };
        Array<uint8_t> identification;
        appendText(&identification, "\x01vorbis", 7);
        appendLe(&identification, 0, 4);
        identification.push(2);
        appendLe(&identification, 48000, 4);
        identification.resize(30);
        page(0, identification);
        page(24000, Array<uint8_t>());
        // The last page of another logical stream, as a multiplexed file interleaves, does not count.
        page(99999, Array<uint8_t>(), 2);
        REQUIRE(readInfo(codec, bytes, &info) == PrStatus_Ok);
        CHECK(info.duration == 0.5);
        CHECK(info.hasAudio);
    }
    SUBCASE("MP3: the frame count of a Xing header in the first frame") {
        Array<uint8_t> bytes;
        // An MPEG-1 layer III frame at 128 kb/s and 44.1 kHz, in stereo, whose Xing header follows 32 bytes of side
        // information and counts 100 frames.
        appendBe(&bytes, 0xfffb9064, 4);
        bytes.resize(bytes.count() + 32);
        appendText(&bytes, "Xing", 4);
        appendBe(&bytes, 1, 4);
        appendBe(&bytes, 100, 4);
        bytes.resize(417);
        REQUIRE(readInfo(codec, bytes, &info) == PrStatus_Ok);
        CHECK(info.duration == 100 * 1152 / 44100.0);
        CHECK(info.hasAudio);
    }
    SUBCASE("WebM: the segment's duration in its timestamp scale, and its tracks") {
        Array<uint8_t> docType;
        appendText(&docType, "webm", 4);
        Array<uint8_t> scale;
        appendBe(&scale, 1000000, 3);
        Array<uint8_t> duration;
        appendBe(&duration, 0x44bb8000, 4);             // 1500.0 as a float
        const Array<uint8_t> infoFields[] = {element(0x2ad7b1, 3, scale), element(0x4489, 2, duration)};
        Array<uint8_t> video({1});
        Array<uint8_t> audio({2});
        Array<uint8_t> width;
        appendBe(&width, 320, 2);
        Array<uint8_t> height({240});
        const Array<uint8_t> extent[] = {element(0xb0, 1, width), element(0xba, 1, height)};
        const Array<uint8_t> videoTrack[] = {element(0x83, 1, video), element(0xe0, 1, join(extent))};
        const Array<uint8_t> tracks[] = {element(0xae, 1, element(0x83, 1, audio)), element(0xae, 1, join(videoTrack))};
        const Array<uint8_t> segment[] =
            {element(0x1549a966, 4, join(infoFields)), element(0x1654ae6b, 4, join(tracks))};
        const Array<uint8_t> file[] = {
            element(0x1a45dfa3, 4, element(0x4282, 2, docType)), element(0x18538067, 4, join(segment)),
        };
        REQUIRE(readInfo(codec, join(file), &info) == PrStatus_Ok);
        CHECK(info.duration == 1.5);
        CHECK(info.hasAudio);
        CHECK(info.hasVideo);
        CHECK(info.videoExtent.x == 320);
        CHECK(info.videoExtent.y == 240);
    }
    prMediaCodecDestroy(codec);
}
