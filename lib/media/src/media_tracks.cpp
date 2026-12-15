// The tracks of a movie as lib/media describes them, as MSE describes the tracks of an initialization segment.

#include "media/src/media_tracks.h"

#include "pr/ascii.h"
#include "pr/integer.h"
#include "pr/media_h264.h"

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
    uint32_t bitDepth;              // of a video track's samples, or zero if its record does not give it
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

// Appends a number of two decimal digits, as the codecs parameters of AV1 and VP9 write their levels and bit depths.
void addTwoDigits(MediaTracks* t, uint32_t value) {
    t->text.push(char('0' + value / 10 % 10));
    t->text.push(char('0' + value % 10));
}

// Appends a number in hexadecimal without leading zeros, as HEVC's codecs parameter writes its flags.
void addHexNumber(MediaTracks* t, uint32_t value) {
    const char* digits = "0123456789ABCDEF";
    char out[8];
    uint32_t count = 0;
    do {
        out[count++] = digits[value & 15];
        value >>= 4;
    } while (value != 0);
    while (count != 0)
        t->text.push(out[--count]);
}

// Describes an HEVC track by its HEVCDecoderConfigurationRecord (iso-14496-15 8.3.3.1): the codecs parameter of
// iso-14496-15 E.3, such as hvc1.1.6.L93.B0, of its profile space and profile, its compatibility flags in reverse bit
// order, its tier and level, and the bytes of its constraint flags but the zeros that end them.
void describeHevc(MediaTracks* t, PrStringView entry, PrByteView record, Described* track) {
    const uint8_t* b = record.data;
    uint32_t space = b[1] >> 6;
    bool high = (b[1] & 0x20) != 0;
    uint32_t profile = b[1] & 0x1f;
    uint32_t compatibility = uint32_t(b[2]) << 24 | uint32_t(b[3]) << 16 | uint32_t(b[4]) << 8 | b[5];
    uint32_t reversed = 0;
    for (uint32_t i = 0; i < 32; ++i)
        reversed |= ((compatibility >> i) & 1) << (31 - i);
    track->codecAt = addText(t, entry);
    t->text.push('.');
    if (space != 0)
        t->text.push(char('A' + space - 1));
    addDecimal(t, profile);
    t->text.push('.');
    addHexNumber(t, reversed);
    t->text.push('.');
    t->text.push(high ? 'H' : 'L');
    addDecimal(t, b[12]);
    uint32_t constraints = 6;
    while (constraints != 0 && b[6 + constraints - 1] == 0)
        --constraints;
    for (uint32_t i = 0; i < constraints; ++i) {
        t->text.push('.');
        addHexNumber(t, b[6 + i]);
    }
    track->codecSize = t->text.count - track->codecAt;
    track->config = record;
    track->bitDepth = (b[17] & 7) + 8u;
}

// Describes an AV1 track by its AV1CodecConfigurationRecord (av1-isobmff/#av1codecconfigurationbox-syntax): the codecs
// parameter av01.P.LLT.DD (av1-isobmff/#codecsparam) of its profile, the level and tier of its first operating point,
// and its bit depth.
void describeAv1(MediaTracks* t, PrByteView record, Described* track) {
    const uint8_t* b = record.data;
    uint32_t profile = b[1] >> 5;
    uint32_t level = b[1] & 0x1f;
    bool high = (b[2] & 0x80) != 0;
    uint32_t depth = (b[2] & 0x20) != 0 ? 12 : (b[2] & 0x40) != 0 ? 10 : 8;
    track->codecAt = addText(t, "av01.");
    addDecimal(t, profile);
    t->text.push('.');
    addTwoDigits(t, level);
    t->text.push(high ? 'H' : 'M');
    t->text.push('.');
    addTwoDigits(t, depth);
    track->codecSize = t->text.count - track->codecAt;
    track->config = record;
    track->bitDepth = depth;
}

// Describes a VP9 track by its VPCodecConfigurationRecord (vp-isobmff 2.2), whose box is a full box: the codecs
// parameter vp09.PP.LL.DD of its profile, level and bit depth.
void describeVp9(MediaTracks* t, PrByteView record, Described* track) {
    const uint8_t* b = record.data + 4;
    track->codecAt = addText(t, "vp09.");
    addTwoDigits(t, b[0]);
    t->text.push('.');
    addTwoDigits(t, b[1]);
    t->text.push('.');
    addTwoDigits(t, b[2] >> 4);
    track->codecSize = t->text.count - track->codecAt;
    track->config = record;
    track->bitDepth = b[2] >> 4u;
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
        PrByteView sets[1];
        PrGpuH264Sps sps{};
        if (prMediaH264ConfigParameterSets(child.payload, sets, 1) != 0 &&
                prMediaH264SpsParse(sets[0], &sps) == PrStatus_Ok)
            track->bitDepth = sps.bitDepthLuma;
        return;
    }
    if ((entry.format == type("hvc1") || entry.format == type("hev1")) &&
            prIsobmffBoxFind(entry.children, type("hvcC"), &child) && child.payload.size >= 23) {
        describeHevc(t, PrStringView{name, 4}, child.payload, track);
        return;
    }
    if (entry.format == type("av01") && prIsobmffBoxFind(entry.children, type("av1C"), &child) && child.payload.size >= 4) {
        describeAv1(t, child.payload, track);
        return;
    }
    if (entry.format == type("vp09") && prIsobmffBoxFind(entry.children, type("vpcC"), &child) && child.payload.size >= 8) {
        describeVp9(t, child.payload, track);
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
            .bitDepth = kind == PrMediaTrackKind_Video ? d.bitDepth : 0,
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
