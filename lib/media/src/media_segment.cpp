// Media segments: the byte streams that Media Source Extensions append, parsed into initialization segments and coded
// frames.
//
// mse-byte-stream-format-isobmff: an initialization segment is an ftyp box and a moov box, and a media segment is a
// moof box with the mdat box that holds its samples. The parser keeps the bytes of a box until the box is whole, and of
// a moof until its mdat is whole, and reports a fragment's samples once both are. The byte stream is the file that the
// ISO base media file format's offsets are in: a sample's offset is its position in the bytes appended since the parser
// was created.

#include "pr/media_segment.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/float.h"
#include "pr/integer.h"
#include "pr/isobmff.h"
#include "pr/memory.h"
#include "pr/mime.h"
#include "pr/raw_array.h"

#include "media/src/media_tracks.h"

namespace pr_impl {

namespace {

constexpr uint32_t type(const char (&code)[5]) {
    return PR_ISOBMFF_TYPE(code);
}

// The longest box that the parser keeps whole, in bytes. A longer box is taken as a corrupt stream.
constexpr uint64_t kMaxBoxBytes = uint64_t(1) << 30;

struct MediaSegmentParser {
    PrMediaByteStream format;
    RawArray<uint8_t> pending;      // bytes that the parser has not consumed
    uint64_t pendingAt;             // the position of the pending bytes in the stream
    PrIsobmffMovie* movie;          // the movie of the last initialization segment, or null before one
    PrIsobmffFragmentReader* fragments;
    MediaTracks tracks;             // of the movie
    RawArray<PrMediaCodedFrame> frames;
};

// Reads a moov box into the parser's movie and reports its tracks as an initialization segment. Returns false if the
// box is not a movie.
bool readMovie(MediaSegmentParser* p, PrByteView payload, const PrMediaSegmentHandlers* handlers) {
    // The pending bytes change as the stream is appended, so the movie keeps a copy of its box.
    const PrBlob* copy = prBlobCopy(payload);
    PrIsobmffMovie* movie = nullptr;
    PrStatus status = prIsobmffMovieCreate(copy, nullptr, &movie);
    prBlobRelease(copy);
    if (status != PrStatus_Ok)
        return false;
    prIsobmffFragmentReaderDestroy(p->fragments);
    prIsobmffMovieDestroy(p->movie);
    p->movie = movie;
    p->fragments = prIsobmffFragmentReaderCreate(movie, nullptr);
    mediaTracksDescribe(&p->tracks, movie);
    const PrIsobmffMovieInfo* info = prIsobmffMovieInfo(movie);
    uint64_t duration = info->fragmentDuration != 0 ? info->fragmentDuration : info->duration;
    PrMediaInitSegment segment{
        .duration = duration != 0 ? double(duration) / info->timescale : kPrF64Nan,
        .trackCount = p->tracks.infos.count,
        .tracks = p->tracks.infos.data,
    };
    handlers->initSegment(handlers->context, &segment);
    return true;
}

// Reads a moof box at `at` in the pending bytes, whose samples are in the pending bytes up to `end`, and reports them.
// Returns false if the fragment is corrupt or its samples lie outside it.
bool readFragment(MediaSegmentParser* p, size_t at, size_t end, PrByteView payload,
        const PrMediaSegmentHandlers* handlers) {
    uint64_t start = p->pendingAt + at;
    if (prIsobmffFragmentReaderRead(p->fragments, payload, start) != PrStatus_Ok)
        return false;
    p->frames.clear();
    for (uint32_t i = 0; i < prIsobmffFragmentReaderTrackCount(p->fragments); ++i) {
        const PrIsobmffFragmentTrack* fragment = prIsobmffFragmentReaderTrack(p->fragments, i);
        const PrIsobmffTrack* track = prIsobmffMovieTrack(p->movie, fragment->track);
        for (uint32_t k = 0; k < fragment->sampleCount; ++k) {
            const PrIsobmffSample& sample = fragment->samples[k];
            if (sample.offset < start || sample.offset - start > end - at || sample.size > end - at - (sample.offset - start))
                return false;
            MediaSampleTimes times = mediaTracksSampleTimes(&p->tracks, p->movie, fragment->track, sample);
            p->frames.push(PrMediaCodedFrame{
                .track = track->id,
                .presentation = times.presentation,
                .decode = times.decode,
                .duration = times.duration,
                .key = times.key,
                .bytes = PrByteView{p->pending.data + at + (sample.offset - start), sample.size},
            });
        }
    }
    if (p->frames.count != 0)
        handlers->codedFrames(handlers->context, p->frames.data, p->frames.count);
    return true;
}

// Reads the header of the box at `at` in the pending bytes. Returns 0 if the header is incomplete, -1 if it is invalid,
// and otherwise writes the box's whole size.
int boxAt(const MediaSegmentParser* p, size_t at, PrIsobmffBoxHeader* header) {
    PrStatus status = prIsobmffBoxHeaderRead(PrByteView{p->pending.data + at, p->pending.count - at}, header);
    if (status == PrStatus_Truncated)
        return 0;
    // A box that runs to the end of the file has no end in a stream.
    if (status != PrStatus_Ok || header->size == 0 || header->size > kMaxBoxBytes)
        return -1;
    return 1;
}

// Parses the whole boxes at the start of the pending bytes, and removes them. Returns false if the stream is corrupt.
bool parseMp4(MediaSegmentParser* p, const PrMediaSegmentHandlers* handlers) {
    size_t at = 0;
    bool ok = true;
    for (;;) {
        size_t size = p->pending.count - at;
        PrIsobmffBoxHeader header{};
        int found = boxAt(p, at, &header);
        if (found < 0) {
            ok = false;
            break;
        }
        if (found == 0 || header.size > size)
            break;
        PrByteView payload{p->pending.data + at + header.headerBytes, size_t(header.size) - header.headerBytes};
        size_t total = size_t(header.size);
        if (header.type == type("moov")) {
            if (!readMovie(p, payload, handlers)) {
                ok = false;
                break;
            }
        } else if (header.type == type("moof")) {
            // A media segment before an initialization segment is an error
            // (media-source-2/#sourcebuffer-segment-parser-loop). The moof's samples are in the mdat that follows,
            // which must be whole too.
            if (p->movie == nullptr) {
                ok = false;
                break;
            }
            size_t end = total;
            bool whole = false;
            for (;;) {
                PrIsobmffBoxHeader next{};
                int nextFound = boxAt(p, at + end, &next);
                if (nextFound < 0) {
                    ok = false;
                    break;
                }
                if (nextFound == 0 || next.size > size - end)
                    break;
                end += size_t(next.size);
                if (next.type == type("mdat")) {
                    whole = true;
                    break;
                }
            }
            if (!ok || !whole)
                break;
            if (!readFragment(p, at, at + end, payload, handlers)) {
                ok = false;
                break;
            }
            total = end;
        }
        // Any other box, such as ftyp, styp, sidx, emsg, free or an mdat with no moof before it, carries nothing that
        // the parser reports.
        at += total;
    }
    p->pending.erase(0, uint32_t(at));
    p->pendingAt += at;
    return ok;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrMediaSegmentParser : MediaSegmentParser {};

PrMediaByteStream prMediaByteStreamFromType(PrStringView type) {
    PrStringView essence = prMimeTypeEssenceFromString(type);
    if (prAsciiEqualsFold(essence, "video/mp4") || prAsciiEqualsFold(essence, "audio/mp4"))
        return PrMediaByteStream_Mp4;
    return PrMediaByteStream_None;
}

PrMediaSegmentParser* prMediaSegmentParserCreate(PrMediaByteStream format) {
    PR_ASSERT(format == PrMediaByteStream_Mp4);
    PrMediaSegmentParser* parser = allocZeroed<PrMediaSegmentParser>();
    parser->format = format;
    return parser;
}

void prMediaSegmentParserDestroy(PrMediaSegmentParser* PR_NULLABLE parser) {
    if (parser == nullptr)
        return;
    prIsobmffFragmentReaderDestroy(parser->fragments);
    prIsobmffMovieDestroy(parser->movie);
    parser->pending.reset();
    mediaTracksReset(&parser->tracks);
    parser->frames.reset();
    prMemoryFree(parser);
}

PrStatus prMediaSegmentParserAppend(PrMediaSegmentParser* parser, PrByteView bytes,
        const PrMediaSegmentHandlers* handlers) {
    if (bytes.size != 0)
        parser->pending.append(bytes.data, uint32_t(bytes.size));
    return parseMp4(parser, handlers) ? PrStatus_Ok : PrStatus_InvalidData;
}

bool prMediaSegmentParserIsParsingMedia(const PrMediaSegmentParser* parser) {
    // The pending bytes hold a moof whose mdat has not arrived, or part of a box. An initialization segment's bytes in
    // flight are not part of a media segment, but a parser of a stream that has begun one cannot tell yet.
    return parser->movie != nullptr && parser->pending.count != 0;
}

void prMediaSegmentParserReset(PrMediaSegmentParser* parser) {
    parser->pendingAt += parser->pending.count;
    parser->pending.clear();
}
