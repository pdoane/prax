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

namespace pr_impl {

namespace {

constexpr uint32_t type(const char (&code)[5]) {
    return PR_ISOBMFF_TYPE(code);
}

// The longest box that the parser keeps whole, in bytes. A longer box is taken as a corrupt stream.
constexpr uint64_t kMaxBoxBytes = uint64_t(1) << 30;

// What the parser derives from a track of the movie to describe it as MSE does.
struct MediaSegmentTrack {
    PrMediaTrackKind kind;
    uint32_t codecAt;               // the codecs parameter in the parser's text, as an offset and a length
    uint32_t codecSize;
    PrByteView config;              // in the movie's bytes
    double timeOffset;              // in seconds, which the track's edit list moves its timestamps by
};

struct MediaSegmentParser {
    PrMediaByteStream format;
    RawArray<uint8_t> pending;      // bytes that the parser has not consumed
    uint64_t pendingAt;             // the position of the pending bytes in the stream
    PrIsobmffMovie* movie;          // the movie of the last initialization segment, or null before one
    PrIsobmffFragmentReader* fragments;
    RawArray<MediaSegmentTrack> tracks;     // by track of the movie
    RawArray<char> text;
    RawArray<PrMediaTrackInfo> infos;
    RawArray<PrMediaCodedFrame> frames;
};

// Appends `text` to the parser's text and returns its offset.
uint32_t addText(MediaSegmentParser* p, PrStringView text) {
    uint32_t at = p->text.count;
    p->text.append(text.data, uint32_t(text.size));
    return at;
}

void addHex(MediaSegmentParser* p, uint8_t value, bool upper) {
    const char* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    p->text.push(digits[value >> 4]);
    p->text.push(digits[value & 15]);
}

void addDecimal(MediaSegmentParser* p, uint32_t value) {
    char digits[kPrU64TextMaxBytes];
    p->text.append(digits, uint32_t(prU64Format(value, digits, 10)));
}

// Reads the length of an MPEG-4 descriptor (ISO/IEC 14496-1, 8.3.3), in up to four bytes of seven bits each. Returns
// false if `bytes` end first.
bool descriptorLength(PrByteView bytes, size_t* at, uint32_t* length) {
    *length = 0;
    for (int i = 0; i < 4; ++i) {
        if (*at >= bytes.size)
            return false;
        uint8_t byte = bytes.data[(*at)++];
        *length = *length << 7 | (byte & 0x7f);
        if ((byte & 0x80) == 0)
            break;
    }
    return true;
}

// Reads an esds box's ES descriptor: the object type of its decoder and its decoder specific info, which for AAC is an
// AudioSpecificConfig. Names the codec as the codecs parameter does (mp4a.40.2), and sets the track's config.
void readEsds(MediaSegmentParser* p, PrByteView esds, MediaSegmentTrack* track) {
    PrIsobmffFullBox box{};
    if (!prIsobmffFullBoxRead(esds, &box))
        return;
    PrByteView d = box.fields;
    size_t at = 0;
    uint32_t length = 0;
    if (d.size < 1 || d.data[at++] != 3 || !descriptorLength(d, &at, &length) || d.size - at < 3)
        return;
    at += 2;
    uint8_t flags = d.data[at++];
    at += (flags & 0x80) != 0 ? 2 : 0;
    if ((flags & 0x40) != 0 && at < d.size)
        at += 1 + d.data[at];
    at += (flags & 0x20) != 0 ? 2 : 0;
    if (at >= d.size || d.data[at++] != 4 || !descriptorLength(d, &at, &length) || at >= d.size)
        return;
    uint8_t objectType = d.data[at++];
    at += 12;
    track->codecAt = addText(p, "mp4a.");
    addHex(p, objectType, false);
    if (at < d.size && d.data[at++] == 5 && descriptorLength(d, &at, &length) && length != 0 && length <= d.size - at) {
        track->config = PrByteView{d.data + at, length};
        // The audio object type, five bits, or six more past 31 (ISO/IEC 14496-3, 1.6.2.1).
        uint32_t audioType = d.data[at] >> 3;
        if (audioType == 31 && length >= 2)
            audioType = 32 + ((uint32_t(d.data[at] & 7) << 3) | (d.data[at + 1] >> 5));
        if (objectType == 0x40) {
            p->text.push('.');
            addDecimal(p, audioType);
        }
    }
    track->codecSize = p->text.count - track->codecAt;
}

// Describes a track by its first sample entry: the codecs parameter that names it and its configuration record.
void describeEntry(MediaSegmentParser* p, const PrIsobmffSampleEntry& entry, MediaSegmentTrack* track) {
    char name[4] = {char(entry.format >> 24), char(entry.format >> 16), char(entry.format >> 8), char(entry.format)};
    PrIsobmffBox child{};
    if ((entry.format == type("avc1") || entry.format == type("avc3")) &&
            prIsobmffBoxFind(entry.children, type("avcC"), &child) && child.payload.size >= 4) {
        track->codecAt = addText(p, PrStringView{name, 4});
        p->text.push('.');
        for (int i = 1; i <= 3; ++i)
            addHex(p, child.payload.data[i], true);
        track->codecSize = p->text.count - track->codecAt;
        track->config = child.payload;
        return;
    }
    if (entry.format == type("mp4a") && prIsobmffBoxFind(entry.children, type("esds"), &child)) {
        readEsds(p, child.payload, track);
        if (track->codecSize != 0)
            return;
    }
    // Any other codec is named by its sample entry's type, in lowercase.
    track->codecAt = p->text.count;
    for (char c : name)
        p->text.push(prAsciiLower(c));
    track->codecSize = 4;
}

// Returns the seconds by which a track's edit list moves its timestamps (ISO/IEC 14496-12, 8.6.6): the empty edits
// before its first edit of media delay it, and that edit's media time advances it.
double timeOffsetOf(const PrIsobmffTrack& track, uint32_t movieTimescale) {
    uint64_t empty = 0;
    for (uint32_t i = 0; i < track.editCount; ++i) {
        const PrIsobmffEdit& edit = track.edits[i];
        if (edit.mediaTime == -1) {
            empty += edit.duration;
            continue;
        }
        return double(empty) / movieTimescale - double(edit.mediaTime) / track.timescale;
    }
    return double(empty) / movieTimescale;
}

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
    p->tracks.clear();
    p->text.clear();
    p->infos.clear();
    const PrIsobmffMovieInfo* info = prIsobmffMovieInfo(movie);
    for (uint32_t i = 0; i < prIsobmffMovieTrackCount(movie); ++i) {
        const PrIsobmffTrack* track = prIsobmffMovieTrack(movie, i);
        MediaSegmentTrack& described = p->tracks.emplace();
        described = MediaSegmentTrack{.timeOffset = timeOffsetOf(*track, info->timescale)};
        if (track->handler == type("vide"))
            described.kind = PrMediaTrackKind_Video;
        else if (track->handler == type("soun"))
            described.kind = PrMediaTrackKind_Audio;
        describeEntry(p, track->entries[0], &described);
    }
    for (uint32_t i = 0; i < p->tracks.count; ++i) {
        const PrIsobmffTrack* track = prIsobmffMovieTrack(movie, i);
        const MediaSegmentTrack& described = p->tracks.data[i];
        const PrIsobmffSampleEntry& entry = track->entries[0];
        // und, for undetermined, is no language.
        PrStringView language{track->language, 3};
        bool undetermined = language == "und" || track->language[0] == 0x60;
        p->infos.push(PrMediaTrackInfo{
            .id = track->id,
            .kind = described.kind,
            .codec = PrStringView{p->text.data + described.codecAt, described.codecSize},
            .language = undetermined ? PrStringView{} : language,
            .config = described.config,
            .extent = described.kind == PrMediaTrackKind_Video ? entry.extent : PrUVec2{},
            .sampleRate = described.kind == PrMediaTrackKind_Audio ? uint32_t(entry.sampleRate) : 0,
            .channels = described.kind == PrMediaTrackKind_Audio ? entry.channels : 0,
        });
    }
    uint64_t duration = info->fragmentDuration != 0 ? info->fragmentDuration : info->duration;
    PrMediaInitSegment segment{
        .duration = duration != 0 ? double(duration) / info->timescale : kPrF64Nan,
        .trackCount = p->infos.count,
        .tracks = p->infos.data,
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
        const MediaSegmentTrack& described = p->tracks.data[fragment->track];
        double timescale = track->timescale;
        for (uint32_t k = 0; k < fragment->sampleCount; ++k) {
            const PrIsobmffSample& sample = fragment->samples[k];
            if (sample.offset < start || sample.offset - start > end - at || sample.size > end - at - (sample.offset - start))
                return false;
            double decode = double(sample.decodeTime) / timescale + described.timeOffset;
            p->frames.push(PrMediaCodedFrame{
                .track = track->id,
                .presentation = decode + double(sample.compositionOffset) / timescale,
                .decode = decode,
                .duration = double(sample.duration) / timescale,
                // Every audio frame decodes on its own.
                .key = described.kind == PrMediaTrackKind_Audio || prIsobmffSampleIsSync(&sample),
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
    parser->tracks.reset();
    parser->text.reset();
    parser->infos.reset();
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
