// The tests of the decoder of coded frames (prMediaDecoderCreateFromFrames): how it hands its video from one decoder to
// another, with a codec whose decoders of samples follow a script, over a track of frames that the test makes.

#include "pr/alloc.h"
#include "pr/array.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/media.h"
#include "pr/media_backend.h"
#include "pr/media_frames.h"
#include "pr/memory.h"
#include "pr/texture.h"
#include "pr/thread.h"
#include "pr/time.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/wait.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

using namespace pr;

namespace {

// The track's frames: 16 at 24 a second, without reordering, of which the first and the ninth are random access points.
// The first 10 are of one sequence and the rest of another, which changes where no random access point is, so that a
// decoder that starts again at the frame's random access point starts before the change. A frame's one byte is its
// sequence, or kDamaged.
constexpr uint32_t kFrames = 16;
constexpr uint32_t kChange = 10;
constexpr double kRate = 24;
constexpr uint8_t kDamaged = 0xff;

double timeOf(uint32_t frame) {
    return frame / kRate;
}

struct Track {
    uint8_t bytes[kFrames];
};

uint32_t trackCount(const void*) {
    return 1;
}

PrMediaTrackInfo trackInfo(const void*, uint32_t) {
    return PrMediaTrackInfo{
        .id = 1,
        .kind = PrMediaTrackKind_Video,
        .codec = "test",
        .extent = PrUVec2{1, 1},
        .displayExtent = PrUVec2{1, 1},
    };
}

bool nextFrame(void* object, uint32_t, double decode, double presentation, PrMediaBufferedFrame* out) {
    Track& track = *static_cast<Track*>(object);
    *out = PrMediaBufferedFrame{};
    uint32_t at = kFrames;
    if (prF64IsNan(decode)) {
        // The random access point at or before the time, or the first.
        at = 0;
        for (uint32_t i = 0; i < kFrames; ++i) {
            if (i % 8 == 0 && timeOf(i) <= presentation + 1e-9)
                at = i;
        }
    } else {
        for (uint32_t i = 0; i < kFrames && at == kFrames; ++i) {
            if (timeOf(i) > decode + 1e-9)
                at = i;
        }
    }
    if (at == kFrames)
        return false;
    *out = PrMediaBufferedFrame{
        .presentation = timeOf(at),
        .decode = timeOf(at),
        .duration = 1 / kRate,
        .key = at % 8 == 0,
        .bytes = PrByteView{&track.bytes[at], 1},
    };
    return true;
}

// The script of the codec: the sequences that each decoder that it makes decodes, as a mask, in the order that it makes
// them, and what each decoded, by decoder and frame. Decoders that hold back give each picture with the frame after it,
// as a decoder that reorders pictures does, and the last once they are drained.
struct DecoderScript {
    uint32_t accepts[4];
    bool holdsBack;
    uint32_t made;
    Array<uint32_t> decodedBy[4];
};

constexpr const char* kNames[] = {"decoder 0", "decoder 1", "decoder 2", "decoder 3"};

struct ScriptedDecoder : PrMediaSampleDecoder {
    DecoderScript* script;
    uint32_t index;
    const PrTextureSource* PR_NULLABLE held;    // the picture held back, of the frame last decoded
    double heldAt;
};

void pictureRead(void* PR_NULLABLE, PrTextureRead* read) {
    prTextureReadComplete(read, PrStatus_NotSupported);
}

void decoderFlush(PrMediaSampleDecoder* decoder) {
    ScriptedDecoder& d = *static_cast<ScriptedDecoder*>(decoder);
    prTextureSourceRelease(d.held);
    d.held = nullptr;
}

void decoderDestroy(PrMediaSampleDecoder* decoder) {
    decoderFlush(decoder);
    prMemoryFree(decoder);
}

// Gives the picture held back, if any.
void decoderDrain(PrMediaSampleDecoder* decoder, const PrMediaSampleSink* sink) {
    ScriptedDecoder& d = *static_cast<ScriptedDecoder*>(decoder);
    if (d.held != nullptr)
        sink->picture(sink->context, d.held, d.heldAt);
    d.held = nullptr;
}

PrStatus decoderDecode(PrMediaSampleDecoder* decoder, const PrMediaBufferedFrame* frame, const PrMediaSampleSink* sink) {
    ScriptedDecoder& d = *static_cast<ScriptedDecoder*>(decoder);
    uint8_t sequence = frame->bytes.data[0];
    if (sequence == kDamaged)
        return PrStatus_InvalidData;
    if ((d.script->accepts[d.index] & (1u << sequence)) == 0)
        return PrStatus_NotSupported;
    d.script->decodedBy[d.index].push(uint32_t(frame->decode * kRate + 0.5));
    PrTextureSourceDesc desc{
        .texture = prTextureDesc2d(PrGpuFormat_Bgra8, PrUVec2{1, 1}, PrTextureAlpha_None),
        .read = pictureRead,
    };
    const PrTextureSource* picture = prTextureSourceCreate(&desc);
    if (!d.script->holdsBack) {
        sink->picture(sink->context, picture, frame->presentation);
        return PrStatus_Ok;
    }
    decoderDrain(decoder, sink);
    d.held = picture;
    d.heldAt = frame->presentation;
    return PrStatus_Ok;
}

struct ScriptedCodec : PrMediaCodec {
    DecoderScript* script;
};

PrMediaSupport supportsType(PrMediaCodec*, PrStringView) {
    return PrMediaSupport_No;
}

PrStatus resourceDecoderCreate(PrMediaCodec*, const PrBlob*, PrMediaDecodeFlags, PrGpuDevice* PR_NULLABLE,
        PrMediaDecoder* PR_NULLABLE* PR_NONNULL out, PrMediaInfo*) {
    *out = nullptr;
    return PrStatus_NotSupported;
}

PrStatus sampleDecoderCreate(PrMediaCodec* codec, const PrMediaTrackInfo*, uint32_t, uint32_t, PrGpuDevice* PR_NULLABLE,
        PrMediaSampleDecoder* PR_NULLABLE* PR_NONNULL out) {
    DecoderScript& script = *static_cast<ScriptedCodec*>(codec)->script;
    *out = nullptr;
    if (script.made == countOf(script.accepts))
        return PrStatus_NotSupported;
    ScriptedDecoder* d = allocZeroed<ScriptedDecoder>();
    d->index = script.made++;
    d->name = kNames[d->index];
    d->destroyFn = decoderDestroy;
    d->decodeFn = decoderDecode;
    d->flushFn = decoderFlush;
    if (script.holdsBack)
        d->drainFn = decoderDrain;
    d->script = &script;
    *out = d;
    return PrStatus_Ok;
}

// A decoder of the track's frames with the script's codec, and no device, so that the codec's decoders are its only
// route.
struct Decoding {
    Track track;
    DecoderScript script;
    ScriptedCodec codec;
    PrMediaDecoder* decoder;

    explicit Decoding(DecoderScript s) : script(static_cast<DecoderScript&&>(s)) {
        for (uint32_t i = 0; i < kFrames; ++i)
            track.bytes[i] = i < kChange ? 0 : 1;
        codec = ScriptedCodec{};
        codec.supportsTypeFn = supportsType;
        codec.decoderCreateFn = resourceDecoderCreate;
        codec.sampleDecoderCreateFn = sampleDecoderCreate;
        codec.script = &script;
    }

    void open() {
        PrMediaFrameSource source{
            .trackCountFn = trackCount,
            .trackFn = trackInfo,
            .nextFrameFn = nextFrame,
            .object = &track,
        };
        PrMediaInfo info{};
        decoder = nullptr;
        REQUIRE(prMediaDecoderCreateFromFrames(&codec, &source, 1, PrMediaDecodeFlag_Frames, nullptr, &decoder, &info) ==
            PrStatus_Ok);
        prMediaDecoderSetSourceEnded(decoder, true);
    }

    ~Decoding() {
        prMediaDecoderDestroy(decoder);
    }

    // Asks for the frame at frame `at`'s time until the decoder returns the current one, and returns it, or a frame
    // waiting for it (waitUntil).
    PrMediaFrame frameAt(uint32_t at) {
        PrMediaFrame shown{};
        waitUntil([&] {
            PrMediaFrame frame{};
            if (!prMediaDecoderFrame(decoder, timeOf(at), &frame))
                return false;
            if (frame.current && !prF64IsNan(frame.end)) {
                shown = frame;
                return true;
            }
            prTextureSourceRelease(frame.picture);
            return false;
        });
        return shown;
    }
};

// Returns the frame at frame `at`'s time, and the name of what decoded it.
struct Shown {
    uint32_t frame;
    PrStringView decoder;
};

Shown shownAt(Decoding& decoding, uint32_t at) {
    PrMediaFrame frame = decoding.frameAt(at);
    REQUIRE(frame.picture != nullptr);
    prTextureSourceRelease(frame.picture);
    return Shown{uint32_t(frame.time * kRate + 0.5), frame.decoder};
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a decoder that cannot go on gives way to a new one, which starts again at the frame's random access point") {
    DecoderScript script{};
    script.accepts[0] = 1;
    script.accepts[1] = 3;
    Decoding decoding(static_cast<DecoderScript&&>(script));
    decoding.open();
    for (uint32_t i = 0; i < kFrames; ++i) {
        CAPTURE(i);
        Shown shown = shownAt(decoding, i);
        CHECK(shown.frame == i);
        if (i < kChange - 2)
            CHECK(shown.decoder == "decoder 0");
        if (i >= kChange)
            CHECK(shown.decoder == "decoder 1");
    }
    CHECK(decoding.script.made == 2);
    // The new decoder decoded from the random access point before the change, and nothing before it.
    REQUIRE(!decoding.script.decodedBy[1].isEmpty());
    CHECK(decoding.script.decodedBy[1][0] == 8);
}

TEST_CASE("a frame that does not decode is passed over, and its decoder goes on") {
    DecoderScript script{};
    script.accepts[0] = 3;
    Decoding decoding(static_cast<DecoderScript&&>(script));
    decoding.track.bytes[3] = kDamaged;
    decoding.open();
    CHECK(shownAt(decoding, 2).frame == 2);
    // The frame before the damaged one shows in its place.
    CHECK(shownAt(decoding, 3).frame == 2);
    CHECK(shownAt(decoding, 4).frame == 4);
    CHECK(shownAt(decoding, 15).frame == 15);
    CHECK(decoding.script.made == 1);
}

TEST_CASE("a video that no decoder goes on with stops there, and a jump decodes it again from the first route") {
    DecoderScript script{};
    script.accepts[0] = 1;
    script.accepts[1] = 0;
    script.accepts[2] = 1;
    Decoding decoding(static_cast<DecoderScript&&>(script));
    decoding.open();
    // The second decoder fails at the random access point that it starts at, and no route is left. The last frame
    // decoded shows to the end.
    PrMediaFrame frame = decoding.frameAt(12);
    REQUIRE(frame.picture != nullptr);
    CHECK(uint32_t(frame.time * kRate + 0.5) == 9);
    CHECK(frame.end == kPrF64Infinity);
    prTextureSourceRelease(frame.picture);
    CHECK(decoding.script.made == 2);
    // A jump back decodes again, with a decoder of the first route.
    Shown shown = shownAt(decoding, 0);
    CHECK(shown.frame == 0);
    CHECK(shown.decoder == "decoder 2");
}

TEST_CASE("a decoder that holds back pictures gives the last once the track ends, which then shows to the end") {
    DecoderScript script{};
    script.accepts[0] = 3;
    script.holdsBack = true;
    Decoding decoding(static_cast<DecoderScript&&>(script));
    decoding.open();
    CHECK(shownAt(decoding, 7).frame == 7);
    PrMediaFrame frame = decoding.frameAt(kFrames - 1);
    REQUIRE(frame.picture != nullptr);
    CHECK(uint32_t(frame.time * kRate + 0.5) == kFrames - 1);
    CHECK(frame.end == kPrF64Infinity);
    prTextureSourceRelease(frame.picture);
    // After a jump, the decoder holds back again, and gives the frame before the end once it is drained again.
    CHECK(shownAt(decoding, 0).frame == 0);
    CHECK(shownAt(decoding, kFrames - 1).frame == kFrames - 1);
}
