// The tests of movies read whole, on MP4 files that FFmpeg wrote (data/mp4): 12 frames of 64 x 48 H.264 at 10 frames a
// second, with two B frames, IDR pictures every 8 frames, and 1.2 seconds of mono AAC at 44.1 kHz.
//
// - progressive.mp4: one movie box before the media, whose sample tables hold the samples. Its video decodes from
//   -0.2 seconds, as its composition offsets reorder it, and an edit list starts its presentation at zero.
// - fragmented.mp4: an empty movie box, and a movie fragment from each IDR picture. With no edit list, its video
//   presents from 0.2 seconds.

#include "pr/array.h"
#include "pr/blob.h"
#include "pr/blob_ref.h"
#include "pr/float.h"
#include "pr/media_h264.h"
#include "pr/media_movie.h"
#include "pr/media_nal.h"
#include "pr/media_source.h"
#include "pr/resource.h"
#include "pr/sort.h"

#include "tools/harness/harness_resources.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;
using namespace pr;

namespace {

// A frame as a test compares it: its times, whether it is a random access point, and its bytes.
struct Frame {
    double presentation;
    double decode;
    bool key;
    Array<uint8_t> bytes;
};

// Returns the frames of track `index` of `source`, in decode order, from its first random access point.
Array<Frame> framesOf(const PrMediaFrameSource& source, uint32_t index) {
    Array<Frame> out;
    double decode = kPrF64Nan;
    PrMediaBufferedFrame frame{};
    while (source.nextFrameFn(source.object, index, decode, -kPrF64Infinity, &frame)) {
        Frame& f = out.emplace();
        f.presentation = frame.presentation;
        f.decode = frame.decode;
        f.key = frame.key;
        f.bytes.append(frame.bytes);
        decode = frame.decode;
        prMediaBufferedFrameReset(&frame);
    }
    return out;
}

// Returns the presentation times of frames, in order.
Array<double> presented(const Array<Frame>& frames) {
    Array<double> times;
    for (const Frame& f : frames)
        times.push(f.presentation);
    sortItems(times.span(), [](double a, double b) { return a < b; });
    return times;
}

const PrBlob* resource(const char* name) {
    const PrBlob* blob = prResourcesOpen(programResources(), name);
    REQUIRE(blob != nullptr);
    return blob;
}

// Opens the movie of bytes that are all there.
PrMediaMovie* openMovie(const PrBlob* bytes) {
    const PrBlobSource* source = prBlobSourceCreateBlob(bytes);
    PrMediaMovie* movie = prMediaMovieCreate(source);
    prBlobSourceRelease(source);
    return movie;
}

// Returns the number of frames of track `index` whose bytes have arrived.
size_t arrivedFrames(PrMediaMovie* movie, uint32_t index) {
    return framesOf(prMediaMovieFrames(movie), index).count();
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a progressive movie describes its tracks as an initialization segment does") {
    BlobRef file = BlobRef::adopt(resource("mp4/progressive.mp4"));
    PrMediaMovie* movie = openMovie(file);
    REQUIRE(prMediaMovieStatus(movie) == PrStatus_Ok);
    CHECK(prMediaMovieIsComplete(movie));
    CHECK(prMediaMovieDuration(movie) == doctest::Approx(1.2));
    REQUIRE(prMediaMovieTrackCount(movie) == 2);
    PrMediaTrackInfo video = prMediaMovieTrack(movie, 0);
    CHECK(video.kind == PrMediaTrackKind_Video);
    CHECK(video.codec == "avc1.64000A");
    CHECK(video.extent == PrUVec2{64, 48});
    PrMediaH264Config config{};
    CHECK(prMediaH264ConfigParse(video.config, &config));
    CHECK(config.lengthSize == 4);
    PrMediaTrackInfo audio = prMediaMovieTrack(movie, 1);
    CHECK(audio.kind == PrMediaTrackKind_Audio);
    CHECK(audio.codec == "mp4a.40.2");
    CHECK(audio.sampleRate == 44100);
    CHECK(audio.channels == 1);
    prMediaMovieDestroy(movie);
}

TEST_CASE("a progressive movie's frames decode in order and present where its edit list puts them") {
    BlobRef file = BlobRef::adopt(resource("mp4/progressive.mp4"));
    PrMediaMovie* movie = openMovie(file);
    REQUIRE(prMediaMovieStatus(movie) == PrStatus_Ok);
    CHECK(prMediaMovieIsComplete(movie));
    PrMediaFrameSource source = prMediaMovieFrames(movie);
    Array<Frame> frames = framesOf(source, 0);
    REQUIRE(frames.count() == 12);
    Array<double> times = presented(frames);
    for (uint32_t i = 0; i < 12; ++i)
        CHECK(times[i] == doctest::Approx(0.1 * i));
    CHECK(frames[0].decode == doctest::Approx(-0.2));
    for (uint32_t i = 0; i < 12; ++i)
        CHECK(frames[i].key == (i == 0 || i == 8));
    // Each frame's bytes are NAL units after lengths of four bytes, and the first holds an IDR picture's slice.
    PrByteView first{frames[0].bytes.data(), frames[0].bytes.count()};
    size_t offset = 0;
    PrByteView nal{};
    bool idr = false;
    while (prMediaNalNext(first, 4, &offset, &nal))
        idr = idr || prMediaH264NalType(nal) == PrMediaH264Nal_Idr;
    CHECK(idr);

    // A time between random access points starts at the one before it, and a time before every one at the first.
    PrMediaBufferedFrame frame{};
    REQUIRE(prMediaMovieNextFrame(movie, 0, kPrF64Nan, 0.85, &frame));
    CHECK(frame.key);
    CHECK(frame.presentation == doctest::Approx(0.8));
    prMediaBufferedFrameReset(&frame);
    REQUIRE(prMediaMovieNextFrame(movie, 0, kPrF64Nan, -5, &frame));
    CHECK(frame.presentation == doctest::Approx(0));
    prMediaBufferedFrameReset(&frame);

    // Every audio frame is a random access point. The edit list skips the encoder's priming, so the first presents just
    // before zero.
    Array<Frame> audio = framesOf(source, 1);
    CHECK(audio.count() == 53);
    for (const Frame& f : audio)
        CHECK(f.key);
    prMediaMovieDestroy(movie);
}

TEST_CASE("a movie's frames stay valid after the movie goes") {
    BlobRef file = BlobRef::adopt(resource("mp4/progressive.mp4"));
    PrMediaMovie* movie = openMovie(file);
    REQUIRE(prMediaMovieStatus(movie) == PrStatus_Ok);
    CHECK(prMediaMovieIsComplete(movie));
    PrMediaBufferedFrame frame{};
    REQUIRE(prMediaMovieNextFrame(movie, 0, kPrF64Nan, 0, &frame));
    Array<uint8_t> copy;
    copy.append(frame.bytes);
    prMediaMovieDestroy(movie);
    CHECK(PrByteView{copy.data(), copy.count()} == frame.bytes);
    prMediaBufferedFrameReset(&frame);
}

TEST_CASE("a fragmented file is a movie of its fragments' samples, as a media source holds them") {
    BlobRef file = BlobRef::adopt(resource("mp4/fragmented.mp4"));
    PrMediaMovie* movie = openMovie(file);
    REQUIRE(prMediaMovieStatus(movie) == PrStatus_Ok);
    CHECK(prMediaMovieIsComplete(movie));
    REQUIRE(prMediaMovieTrackCount(movie) == 2);
    Array<Frame> frames = framesOf(prMediaMovieFrames(movie), 0);
    REQUIRE(frames.count() == 12);
    Array<double> times = presented(frames);
    for (uint32_t i = 0; i < 12; ++i)
        CHECK(times[i] == doctest::Approx(0.2 + 0.1 * i));

    // The same file appended to a media source's buffer holds the same frames.
    PrMediaSourceBuffer* buffer = prMediaSourceBufferCreate(PrMediaByteStream_Mp4, 1 << 24);
    PrMediaSourceInitFn init = [](void*, const PrMediaInitSegment*, bool) { return true; };
    REQUIRE(prMediaSourceBufferAppend(buffer, prBlobBytes(file), init, nullptr) == PrStatus_Ok);
    for (uint32_t track = 0; track < 2; ++track) {
        CAPTURE(track);
        Array<Frame> movieFrames = framesOf(prMediaMovieFrames(movie), track);
        Array<Frame> bufferFrames = framesOf(prMediaSourceBufferFrames(buffer), track);
        REQUIRE(movieFrames.count() == bufferFrames.count());
        for (uint32_t i = 0; i < movieFrames.count(); ++i) {
            CAPTURE(i);
            CHECK(movieFrames[i].presentation == doctest::Approx(bufferFrames[i].presentation));
            CHECK(movieFrames[i].decode == doctest::Approx(bufferFrames[i].decode));
            CHECK(movieFrames[i].key == bufferFrames[i].key);
            CHECK(movieFrames[i].bytes == bufferFrames[i].bytes);
        }
    }
    prMediaSourceBufferDestroy(buffer);
    prMediaMovieDestroy(movie);
}

TEST_CASE("a movie cut short has the frames before its end, and bytes of another format are no movie") {
    BlobRef file = BlobRef::adopt(resource("mp4/progressive.mp4"));
    PrByteView bytes = prBlobBytes(file);
    BlobRef cut = BlobRef::adopt(prBlobSlice(file, 0, bytes.size * 3 / 4));
    PrMediaMovie* movie = openMovie(cut);
    REQUIRE(prMediaMovieStatus(movie) == PrStatus_Ok);
    CHECK(prMediaMovieIsComplete(movie));
    size_t video = framesOf(prMediaMovieFrames(movie), 0).count();
    size_t audio = framesOf(prMediaMovieFrames(movie), 1).count();
    CHECK((video + audio > 0 && video + audio < 12 + 53));
    prMediaMovieDestroy(movie);

    const uint8_t wave[] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E'};
    BlobRef other = BlobRef::adopt(prBlobCopy(PrByteView{wave, sizeof(wave)}));
    movie = openMovie(other);
    CHECK(prMediaMovieStatus(movie) == PrStatus_NotSupported);
    CHECK(prMediaMovieTrackCount(movie) == 0);
    prMediaMovieDestroy(movie);
}

TEST_CASE("a movie whose bytes arrive has its tracks once its movie box arrives, and each frame once its bytes do") {
    const char* names[] = {"mp4/progressive.mp4", "mp4/fragmented.mp4"};
    for (const char* name : names) {
        CAPTURE(name);
        BlobRef file = BlobRef::adopt(resource(name));
        PrByteView bytes = prBlobBytes(file);
        PrBlobFeed* feed = prBlobFeedCreate(bytes.size);
        PrMediaMovie* movie = prMediaMovieCreate(prBlobFeedSource(feed));
        // The file type box alone is not yet a movie.
        prBlobFeedAppend(feed, PrByteView{bytes.data, 16});
        CHECK(prMediaMovieStatus(movie) == PrStatus_Truncated);
        CHECK(prMediaMovieTrackCount(movie) == 0);
        // Pieces of 500 bytes: the tracks come with the movie box, and the frames grow as their bytes come.
        size_t frames = 0;
        bool grew = false;
        for (size_t at = 16; at < bytes.size; at += 500) {
            size_t size = bytes.size - at < 500 ? bytes.size - at : 500;
            prBlobFeedAppend(feed, PrByteView{bytes.data + at, size});
            if (prMediaMovieStatus(movie) != PrStatus_Ok)
                continue;
            size_t now = arrivedFrames(movie, 0) + arrivedFrames(movie, 1);
            CHECK(now >= frames);
            grew = grew || (now > frames && frames != 0);
            frames = now;
            CHECK_FALSE(prMediaMovieIsComplete(movie));
        }
        CHECK(grew);
        // What has arrived plays to before the movie's end until the last bytes arrive. A fragmented movie that gives
        // no duration has one only once its last bytes arrive.
        double buffered = prMediaMovieBufferedEnd(movie);
        CHECK(buffered > 0);
        double duration = prMediaMovieDuration(movie);
        CHECK((prF64IsNan(duration) || buffered <= duration + 1e-6));
        prBlobFeedEnd(feed);
        CHECK(prMediaMovieBufferedEnd(movie) == prMediaMovieDuration(movie));
        CHECK(prMediaMovieIsComplete(movie));
        CHECK(arrivedFrames(movie, 0) == 12);
        CHECK(arrivedFrames(movie, 1) == 53);
        prMediaMovieDestroy(movie);
        prBlobFeedDestroy(feed);
    }
}

TEST_CASE("a movie names each video format as a codecs parameter does, with its bit depth and configuration record") {
    struct Format {
        const char* file;
        const char* codec;
        uint32_t bitDepth;
    };
    const Format formats[] = {
        {"mp4/hevc.mp4", "hvc1.1.6.L30.90", 8},
        {"mp4/hevc10.mp4", "hvc1.2.4.L30.90", 10},
        {"mp4/av1.mp4", "av01.0.00M.08", 8},
        {"mp4/av110.mp4", "av01.0.00M.10", 10},
        {"mp4/vp9.mp4", "vp09.00.10.08", 8},
        {"mp4/vp910.mp4", "vp09.02.10.10", 10},
    };
    for (const Format& format : formats) {
        CAPTURE(doctest::String(format.file));
        BlobRef file = BlobRef::adopt(resource(format.file));
        PrMediaMovie* movie = openMovie(file);
        REQUIRE(prMediaMovieStatus(movie) == PrStatus_Ok);
        PrMediaTrackInfo video = prMediaMovieTrack(movie, 0);
        CHECK(video.kind == PrMediaTrackKind_Video);
        CHECK(video.codec == PrStringView(format.codec));
        CHECK(video.config.size != 0);
        CHECK(video.bitDepth == format.bitDepth);
        CHECK(video.extent == PrUVec2{128, 128});
        CHECK(framesOf(prMediaMovieFrames(movie), 0).count() == 12);
        prMediaMovieDestroy(movie);
    }
}
