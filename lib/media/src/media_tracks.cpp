// The tracks of a movie as lib/media describes them, as MSE describes the tracks of an initialization segment.

#include "media/src/media_tracks.h"

#include "pr/ascii.h"
#include "pr/integer.h"

namespace pr_impl {

namespace {

constexpr uint32_t type(const char (&code)[5]) {
    return PR_ISOBMFF_TYPE(code);
}

// What a track's sample entry says of it, before its codecs parameter is a view of the text.
struct Described {
    uint32_t codecAt;               // the codecs parameter in the text, as an offset and a length
    uint32_t codecSize;
    PrByteView config;              // in the movie's bytes
};

// Appends `text` to the tracks' text and returns its offset.
uint32_t addText(MediaTracks* t, PrStringView text) {
    uint32_t at = t->text.count;
    t->text.append(text.data, uint32_t(text.size));
    return at;
}

void addHex(MediaTracks* t, uint8_t value, bool upper) {
    const char* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    t->text.push(digits[value >> 4]);
    t->text.push(digits[value & 15]);
}

void addDecimal(MediaTracks* t, uint32_t value) {
    char digits[kPrU64TextMaxBytes];
    t->text.append(digits, uint32_t(prU64Format(value, digits, 10)));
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
void readEsds(MediaTracks* t, PrByteView esds, Described* track) {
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
    track->codecAt = addText(t, "mp4a.");
    addHex(t, objectType, false);
    if (at < d.size && d.data[at++] == 5 && descriptorLength(d, &at, &length) && length != 0 && length <= d.size - at) {
        track->config = PrByteView{d.data + at, length};
        // The audio object type, five bits, or six more past 31 (ISO/IEC 14496-3, 1.6.2.1).
        uint32_t audioType = d.data[at] >> 3;
        if (audioType == 31 && length >= 2)
            audioType = 32 + ((uint32_t(d.data[at] & 7) << 3) | (d.data[at + 1] >> 5));
        if (objectType == 0x40) {
            t->text.push('.');
            addDecimal(t, audioType);
        }
    }
    track->codecSize = t->text.count - track->codecAt;
}

// Describes a track by its first sample entry: the codecs parameter that names it and its configuration record.
void describeEntry(MediaTracks* t, const PrIsobmffSampleEntry& entry, Described* track) {
    char name[4] = {char(entry.format >> 24), char(entry.format >> 16), char(entry.format >> 8), char(entry.format)};
    PrIsobmffBox child{};
    if ((entry.format == type("avc1") || entry.format == type("avc3")) &&
            prIsobmffBoxFind(entry.children, type("avcC"), &child) && child.payload.size >= 4) {
        track->codecAt = addText(t, PrStringView{name, 4});
        t->text.push('.');
        for (int i = 1; i <= 3; ++i)
            addHex(t, child.payload.data[i], true);
        track->codecSize = t->text.count - track->codecAt;
        track->config = child.payload;
        return;
    }
    if (entry.format == type("mp4a") && prIsobmffBoxFind(entry.children, type("esds"), &child)) {
        readEsds(t, child.payload, track);
        if (track->codecSize != 0)
            return;
    }
    // Any other codec is named by its sample entry's type, in lowercase.
    track->codecAt = t->text.count;
    for (char c : name)
        t->text.push(prAsciiLower(c));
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

// Returns how a track's frames display by its matrix (iso-14496-12 6.2.2): transposed if the matrix swaps the axes,
// then mirrored along each axis that it flips. A quarter turn clockwise, as a phone's portrait video has, is a
// transpose mirrored left to right, as EXIF's orientation 6 is.
PrTextureOrientationFlags orientationOf(const int32_t (&matrix)[9]) {
    int64_t a = matrix[0];
    int64_t b = matrix[1];
    int64_t c = matrix[3];
    int64_t d = matrix[4];
    PrTextureOrientationFlags flags = 0;
    if ((b < 0 ? -b : b) > (a < 0 ? -a : a)) {
        flags |= PrTextureOrientationFlag_Transpose;
        if (c < 0)
            flags |= PrTextureOrientationFlag_FlipX;
        if (b < 0)
            flags |= PrTextureOrientationFlag_FlipY;
    } else {
        if (a < 0)
            flags |= PrTextureOrientationFlag_FlipX;
        if (d < 0)
            flags |= PrTextureOrientationFlag_FlipY;
    }
    return flags;
}

// Returns the extent that a video track displays at: the presentation size of its header, which has the aspect of its
// pixels, or else the extent of its frames, with the axes swapped by an orientation that transposes.
PrUVec2 displayExtentOf(const PrIsobmffTrack& track, const PrIsobmffSampleEntry& entry) {
    PrUVec2 extent{uint32_t(track.extent.x + 0.5f), uint32_t(track.extent.y + 0.5f)};
    if (extent.x == 0 || extent.y == 0)
        extent = entry.extent;
    if ((orientationOf(track.matrix) & PrTextureOrientationFlag_Transpose) != 0)
        extent = PrUVec2{extent.y, extent.x};
    return extent;
}

} // namespace

void mediaTracksDescribe(MediaTracks* tracks, const PrIsobmffMovie* movie) {
    MediaTracks* t = tracks;
    mediaTracksReset(t);
    const PrIsobmffMovieInfo* info = prIsobmffMovieInfo(movie);
    RawArray<Described> described;
    for (uint32_t i = 0; i < prIsobmffMovieTrackCount(movie); ++i) {
        const PrIsobmffTrack* track = prIsobmffMovieTrack(movie, i);
        Described& d = described.emplace();
        d = Described{};
        describeEntry(t, track->entries[0], &d);
        t->timeOffsets.push(timeOffsetOf(*track, info->timescale));
    }
    // The views of the text are made once it is whole, as it may move while it grows.
    for (uint32_t i = 0; i < described.count; ++i) {
        const PrIsobmffTrack* track = prIsobmffMovieTrack(movie, i);
        const Described& d = described.data[i];
        const PrIsobmffSampleEntry& entry = track->entries[0];
        PrMediaTrackKind kind = PrMediaTrackKind_Other;
        if (track->handler == type("vide"))
            kind = PrMediaTrackKind_Video;
        else if (track->handler == type("soun"))
            kind = PrMediaTrackKind_Audio;
        // und, for undetermined, is no language.
        PrStringView language{track->language, 3};
        bool undetermined = language == "und" || track->language[0] == 0x60;
        t->infos.push(PrMediaTrackInfo{
            .id = track->id,
            .kind = kind,
            .codec = PrStringView{t->text.data + d.codecAt, d.codecSize},
            .language = undetermined ? PrStringView{} : language,
            .config = d.config,
            .extent = kind == PrMediaTrackKind_Video ? entry.extent : PrUVec2{},
            .orientation = kind == PrMediaTrackKind_Video ? orientationOf(track->matrix) : PrTextureOrientationFlags(0),
            .displayExtent = kind == PrMediaTrackKind_Video ? displayExtentOf(*track, entry) : PrUVec2{},
            .sampleRate = kind == PrMediaTrackKind_Audio ? uint32_t(entry.sampleRate) : 0,
            .channels = kind == PrMediaTrackKind_Audio ? entry.channels : 0,
        });
    }
    described.reset();
}

void mediaTracksReset(MediaTracks* tracks) {
    tracks->text.reset();
    tracks->infos.reset();
    tracks->timeOffsets.reset();
}

MediaSampleTimes mediaTracksSampleTimes(const MediaTracks* tracks, const PrIsobmffMovie* movie, uint32_t index,
        const PrIsobmffSample& sample) {
    double timescale = prIsobmffMovieTrack(movie, index)->timescale;
    double decode = double(sample.decodeTime) / timescale + tracks->timeOffsets.data[index];
    return MediaSampleTimes{
        .presentation = decode + double(sample.compositionOffset) / timescale,
        .decode = decode,
        .duration = double(sample.duration) / timescale,
        // Every audio frame decodes on its own.
        .key = tracks->infos.data[index].kind == PrMediaTrackKind_Audio || prIsobmffSampleIsSync(&sample),
    };
}

} // namespace pr_impl
