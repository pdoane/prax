// The built-in media codec: the metadata of resources in the ISO base media file format (ISO/IEC 14496-12), WAVE, AIFF,
// MP3, FLAC, Ogg, WebM and Matroska, identified by their bytes (prMimeFormatFromBytes). It decodes nothing.

#include "pr/media_builtin.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/float.h"
#include "pr/media_backend.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/mime.h"
#include "pr/mime_format.h"
#include "pr/raw_string.h"
#include "pr/span.h"
#include "pr/string_ops.h"

namespace pr_impl {

namespace {

struct BuiltinDecoder : PrMediaDecoder {};

// Passes each box of [data, end) to `visit`, with its type, its payload, and the payload's size.
template <typename Visit>
void eachBox(const uint8_t* data, const uint8_t* end, Visit visit) {
    while (end - data >= 8) {
        uint64_t size = prMemReadBeU32(data);
        uint32_t header = 8;
        if (size == 1 && end - data >= 16) {
            size = prMemReadBeU64(data + 8);
            header = 16;
        } else if (size == 0) {
            size = uint64_t(end - data);
        }
        if (size < header || size > uint64_t(end - data))
            return;
        visit(prMemReadBeU32(data + 4), data + header, size_t(size - header));
        data += size;
    }
}

constexpr uint32_t fourCc(const char (&code)[5]) {
    return uint32_t(uint8_t(code[0])) << 24 | uint32_t(uint8_t(code[1])) << 16 | uint32_t(uint8_t(code[2])) << 8 |
        uint32_t(uint8_t(code[3]));
}

// Reads the duration of a movie (its mvhd box) and the extent of its first video track (a trak whose handler is vide,
// with the extent that its tkhd box gives), and whether it has an audio track (a handler of soun). Returns false for a
// resource that is not a movie.
bool readMovie(PrByteView resource, PrMediaInfo* out) {
    const uint8_t* data = resource.data;
    const uint8_t* end = data + resource.size;
    bool typed = false;
    bool timed = false;
    eachBox(data, end, [&](uint32_t type, const uint8_t* payload, size_t size) {
        if (type == fourCc("ftyp"))
            typed = true;
        if (type != fourCc("moov"))
            return;
        eachBox(payload, payload + size, [&](uint32_t child, const uint8_t* body, size_t length) {
            if (child == fourCc("mvhd") && length >= 32) {
                bool wide = body[0] == 1;
                uint32_t scale = prMemReadBeU32(body + (wide ? 20 : 12));
                uint64_t units = wide ? prMemReadBeU64(body + 24) : prMemReadBeU32(body + 16);
                if (scale != 0) {
                    out->duration = double(units) / scale;
                    timed = true;
                }
            } else if (child == fourCc("trak")) {
                PrUVec2 extent{};
                uint32_t handler = 0;
                eachBox(body, body + length, [&](uint32_t part, const uint8_t* bytes, size_t count) {
                    if (part == fourCc("tkhd")) {
                        size_t at = bytes[0] == 1 ? 88 : 76;
                        if (count >= at + 8)
                            extent = PrUVec2{prMemReadBeU32(bytes + at) >> 16, prMemReadBeU32(bytes + at + 4) >> 16};
                    } else if (part == fourCc("mdia")) {
                        eachBox(bytes, bytes + count, [&](uint32_t inner, const uint8_t* named, size_t n) {
                            if (inner == fourCc("hdlr") && n >= 12)
                                handler = prMemReadBeU32(named + 8);
                        });
                    }
                });
                if (handler == fourCc("vide") && !out->hasVideo) {
                    out->hasVideo = true;
                    out->videoExtent = extent;
                }
                out->hasAudio |= handler == fourCc("soun");
            }
        });
    });
    return typed && timed;
}

// The byte order of the chunk sizes of a form: little-endian in RIFF, and big-endian in IFF.
enum {
    ChunkOrder_LittleEndian,
    ChunkOrder_BigEndian,
};
typedef uint8_t ChunkOrder;

// Passes each chunk in [data, end), the body of a RIFF or IFF form, to `visit` with its type, its payload, and the size
// of the part of the payload that the bytes hold. A chunk of odd size is followed by a pad byte.
template <typename Visit>
void eachChunk(const uint8_t* data, const uint8_t* end, ChunkOrder order, Visit visit) {
    while (end - data >= 8) {
        uint64_t size = order == ChunkOrder_BigEndian ? prMemReadBeU32(data + 4) : prMemReadLeU32(data + 4);
        uint64_t held = uint64_t(end - data - 8);
        visit(prMemReadBeU32(data), data + 8, size_t(size < held ? size : held));
        if (size + (size & 1) >= held)
            return;
        data += 8 + size + (size & 1);
    }
}

// Reads the duration of a WAVE file: the size of the data chunk divided by the byte rate in the fmt chunk.
bool readWave(PrByteView resource, PrMediaInfo* out) {
    if (resource.size < 12)
        return false;
    uint32_t rate = 0;
    uint64_t bytes = 0;
    bool data = false;
    eachChunk(resource.data + 12, resource.data + resource.size, ChunkOrder_LittleEndian,
        [&](uint32_t type, const uint8_t* body, size_t size) {
            if (type == fourCc("fmt ") && size >= 16)
                rate = prMemReadLeU32(body + 8);
            if (type == fourCc("data")) {
                bytes = prMemReadLeU32(body - 4);
                data = true;
            }
        });
    if (rate == 0 || !data)
        return false;
    out->duration = double(bytes) / rate;
    out->hasAudio = true;
    return true;
}

// Reads the duration of an AIFF file: the sample frames in the COMM chunk divided by its sample rate, which is an
// 80-bit extended float.
bool readAiff(PrByteView resource, PrMediaInfo* out) {
    if (resource.size < 12)
        return false;
    bool read = false;
    eachChunk(resource.data + 12, resource.data + resource.size, ChunkOrder_BigEndian,
        [&](uint32_t type, const uint8_t* body, size_t size) {
            if (type != fourCc("COMM") || size < 18)
                return;
            uint32_t frames = prMemReadBeU32(body + 2);
        // The rate is the 64-bit mantissa, including its explicit integer bit, times 2^(unbiased exponent - 63).
            int exponent = (prMemReadBeU16(body + 8) & 0x7fff) - 16383 - 63;
            double rate = double(prMemReadBeU64(body + 10));
            for (; exponent > 0 && rate < kPrF64Infinity; --exponent)
                rate *= 2;
            for (; exponent < 0 && rate > 0; ++exponent)
                rate /= 2;
            if (rate > 0) {
                out->duration = frames / rate;
                read = true;
            }
        });
    out->hasAudio = read;
    return read;
}

// Returns the size of the MPEG audio frame whose header starts at `header`, and writes its sample count and sample
// rate. Returns 0 if the bytes are not a frame header (ISO/IEC 11172-3, 13818-3).
uint32_t mpegFrame(const uint8_t* header, uint32_t* samples, uint32_t* rate) {
    static const uint16_t kBitrates[2][3][15] = {
        {
            {0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448},
            {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384},
            {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320},
        },
        {
            {0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256},
            {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160},
            {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160},
        },
    };
    static const uint32_t kRates[3] = {44100, 48000, 32000};
    if (header[0] != 0xff || (header[1] & 0xe0) != 0xe0)
        return 0;
    uint32_t version = (header[1] >> 3) & 3;     // 0: MPEG 2.5, 2: MPEG 2, 3: MPEG 1
    uint32_t layer = 4 - ((header[1] >> 1) & 3); // 1, 2 or 3
    uint32_t bitrate = header[2] >> 4;
    uint32_t sampling = (header[2] >> 2) & 3;
    if (version == 1 || layer == 4 || bitrate == 0 || bitrate == 15 || sampling == 3)
        return 0;
    bool mpeg1 = version == 3;
    *rate = kRates[sampling] >> (mpeg1 ? 0 : version == 2 ? 1 : 2);
    uint32_t kbps = kBitrates[mpeg1 ? 0 : 1][layer - 1][bitrate];
    uint32_t padding = (header[2] >> 1) & 1;
    if (layer == 1) {
        *samples = 384;
        return (12000 * kbps / *rate + padding) * 4;
    }
    *samples = layer == 3 && !mpeg1 ? 576 : 1152;
    return *samples / 8 * 1000 * kbps / *rate + padding;
}

// Returns the number of frames that the Xing, Info or VBRI header in the first MPEG audio frame, of `size` bytes at
// `frame`, gives, or 0 if the frame holds no such header. An encoder writes one of them into the first frame of a
// variable bitrate stream, so that a reader need not walk every frame.
uint32_t mpegFrameCount(const uint8_t* frame, uint32_t size) {
    bool mpeg1 = ((frame[1] >> 3) & 3) == 3;
    bool mono = (frame[3] >> 6) == 3;
    // The Xing or Info header follows the side information, whose size depends on the version and the channels.
    uint32_t xing = 4 + (mpeg1 ? (mono ? 17 : 32) : (mono ? 9 : 17));
    if (size >= xing + 12 && (prMemEquals(frame + xing, "Xing", 4) || prMemEquals(frame + xing, "Info", 4)) &&
            (prMemReadBeU32(frame + xing + 4) & 1) != 0)
        return prMemReadBeU32(frame + xing + 8);
    // The VBRI header is at a fixed offset, with the frame count after its version, delay, quality and byte count.
    constexpr uint32_t kVbri = 4 + 32;
    if (size >= kVbri + 18 && prMemEquals(frame + kVbri, "VBRI", 4))
        return prMemReadBeU32(frame + kVbri + 14);
    return 0;
}

// Reads an MP3 file's duration, after an ID3v2 tag if it begins with one. The frame count comes from the header of a
// variable bitrate stream if the first frame holds one, and from a walk of the frames otherwise.
bool readMp3(PrByteView resource, PrMediaInfo* out) {
    const uint8_t* data = resource.data;
    const uint8_t* end = data + resource.size;
    if (end - data >= 10 && prMemEquals(data, "ID3", 3)) {
        uint32_t tag = uint32_t(data[6] & 0x7f) << 21 | uint32_t(data[7] & 0x7f) << 14 | uint32_t(data[8] & 0x7f) << 7 |
            uint32_t(data[9] & 0x7f);
        if (uint64_t(tag) + 10 > uint64_t(end - data))
            return false;
        data += 10 + tag;
    }
    if (end - data >= 4) {
        uint32_t frameSamples = 0;
        uint32_t frameRate = 0;
        uint32_t size = mpegFrame(data, &frameSamples, &frameRate);
        uint32_t frames = size != 0 && size <= uint64_t(end - data) ? mpegFrameCount(data, size) : 0;
        if (frames != 0) {
            out->duration = double(frames) * frameSamples / frameRate;
            out->hasAudio = true;
            return true;
        }
    }
    uint64_t samples = 0;
    uint32_t rate = 0;
    while (end - data >= 4) {
        uint32_t frameSamples = 0;
        uint32_t frameRate = 0;
        uint32_t size = mpegFrame(data, &frameSamples, &frameRate);
        if (size == 0)
            break;
        samples += frameSamples;
        rate = frameRate;
        data += size;
    }
    if (rate == 0)
        return false;
    out->duration = double(samples) / rate;
    out->hasAudio = true;
    return true;
}

// Reads the duration of a FLAC stream from its STREAMINFO block, which comes first: the total samples divided by the
// sample rate. The duration is infinite if the total is unknown (zero).
bool readFlac(PrByteView resource, PrMediaInfo* out) {
    if (resource.size < 8 + 34 || (resource.data[4] & 0x7f) != 0)
        return false;
    const uint8_t* info = resource.data + 8;
    uint32_t rate = prMemReadBeU32(info + 10) >> 12;
    uint64_t samples = uint64_t(info[13] & 0x0f) << 32 | prMemReadBeU32(info + 14);
    if (rate == 0)
        return false;
    out->duration = samples != 0 ? double(samples) / rate : kPrF64Infinity;
    out->hasAudio = true;
    return true;
}

// Reads the duration of an Ogg stream: the granule position of the last page of the first logical stream, in the
// codec's units (RFC 3533). Vorbis counts samples at its own rate, and Opus counts 48 kHz samples after its pre-skip
// (RFC 7845). A Theora stream has video and no duration here.
bool readOgg(PrByteView resource, PrMediaInfo* out) {
    const uint8_t* data = resource.data;
    size_t size = resource.size;
    if (size < 27 || size < 27 + size_t(data[26]))
        return false;
    const uint8_t* packet = data + 27 + data[26];
    size_t held = size_t(data + size - packet);
    double rate = 0;
    uint64_t skip = 0;
    if (held >= 16 && prMemEquals(packet, "\x01vorbis", 7)) {
        rate = prMemReadLeU32(packet + 12);
        out->hasAudio = true;
    } else if (held >= 12 && prMemEquals(packet, "OpusHead", 8)) {
        rate = 48000;
        skip = prMemReadLeU16(packet + 10);
        out->hasAudio = true;
    } else if (held >= 7 && prMemEquals(packet, "\x80theora", 7)) {
        out->hasVideo = true;
    } else {
        return false;
    }
    if (rate == 0) {
        out->duration = kPrF64Nan;
        return true;
    }
    // A multiplexed file interleaves the pages of several logical streams, each with its own serial number.
    uint32_t serial = prMemReadLeU32(data + 14);
    for (size_t at = size - 27 + 1; at-- > 0;) {
        if (!prMemEquals(data + at, "OggS", 4) || prMemReadLeU32(data + at + 14) != serial)
            continue;
        uint64_t granule = prMemReadLeU64(data + at + 6);
        if (granule == UINT64_MAX)
            continue;
        out->duration = double(granule > skip ? granule - skip : 0) / rate;
        return true;
    }
    out->duration = kPrF64Infinity;
    return true;
}

// Returns the length in bytes of the EBML variable-length integer at `data`, before `end`, or 0 if the bytes do not
// hold a complete integer. The leading zeros of the first byte, plus one, are the length.
uint32_t ebmlLength(const uint8_t* data, const uint8_t* end) {
    if (data >= end || data[0] == 0)
        return 0;
    uint32_t length = 1;
    while ((data[0] & (0x80u >> (length - 1))) == 0)
        ++length;
    return uint64_t(end - data) < length ? 0 : length;
}

// Reads the element ID at `data`, before `end`, which keeps its length marker. Returns its length in bytes, or 0 if the
// bytes do not hold a complete ID.
uint32_t ebmlId(const uint8_t* data, const uint8_t* end, uint64_t* out) {
    uint32_t length = ebmlLength(data, end);
    uint64_t value = 0;
    for (uint32_t i = 0; i < length; ++i)
        value = value << 8 | data[i];
    *out = value;
    return length;
}

// Reads the element size at `data`, before `end`, without its length marker. Returns its length in bytes, or 0 if the
// bytes do not hold a complete size. A size whose value bits are all ones means unknown and is read as UINT64_MAX.
uint32_t ebmlSize(const uint8_t* data, const uint8_t* end, uint64_t* out) {
    uint32_t length = ebmlLength(data, end);
    if (length == 0)
        return 0;
    uint64_t value = data[0] & (0xffu >> length);
    bool ones = value == (0xffu >> length);
    for (uint32_t i = 1; i < length; ++i) {
        value = value << 8 | data[i];
        ones = ones && data[i] == 0xff;
    }
    *out = ones ? UINT64_MAX : value;
    return length;
}

// Passes each EBML element of [data, end) to `visit`, with its ID, its payload, and the payload's size as far as the
// bytes hold it. An element of unknown size runs to the end.
template <typename Visit>
void eachElement(const uint8_t* data, const uint8_t* end, Visit visit) {
    while (data < end) {
        uint64_t id = 0;
        uint64_t size = 0;
        uint32_t idLength = ebmlId(data, end, &id);
        uint32_t sizeLength = idLength != 0 ? ebmlSize(data + idLength, end, &size) : 0;
        if (sizeLength == 0)
            return;
        const uint8_t* body = data + idLength + sizeLength;
        uint64_t held = uint64_t(end - body);
        visit(id, body, size_t(size < held ? size : held));
        if (size >= held)
            return;
        data = body + size;
    }
}

// Reads an EBML element's payload as an unsigned integer, or as a float.
uint64_t ebmlUnsigned(const uint8_t* body, size_t size) {
    uint64_t value = 0;
    for (size_t i = 0; i < size && i < 8; ++i)
        value = value << 8 | body[i];
    return value;
}
double ebmlFloat(const uint8_t* body, size_t size) {
    if (size == 4) {
        uint32_t bits = prMemReadBeU32(body);
        float value;
        prMemCopy(&value, &bits, 4);
        return double(value);
    }
    if (size == 8) {
        uint64_t bits = prMemReadBeU64(body);
        double value;
        prMemCopy(&value, &bits, 8);
        return value;
    }
    return kPrF64Nan;
}

// Reads the duration of a WebM or Matroska file from the segment's Info element, where it is in units of the timestamp
// scale in nanoseconds. Reads from Tracks the pixel extent of the first video track and whether any track is audio.
bool readMatroska(PrByteView resource, PrMediaInfo* out) {
    constexpr uint64_t kSegment = 0x18538067;
    constexpr uint64_t kInfo = 0x1549a966;
    constexpr uint64_t kScale = 0x2ad7b1;
    constexpr uint64_t kDuration = 0x4489;
    constexpr uint64_t kTracks = 0x1654ae6b;
    constexpr uint64_t kEntry = 0xae;
    constexpr uint64_t kType = 0x83;
    constexpr uint64_t kVideo = 0xe0;
    constexpr uint64_t kWidth = 0xb0;
    constexpr uint64_t kHeight = 0xba;
    bool segment = false;
    double duration = kPrF64Nan;
    uint64_t scale = 1000000;
    eachElement(resource.data, resource.data + resource.size, [&](uint64_t id, const uint8_t* body, size_t size) {
        if (id != kSegment)
            return;
        segment = true;
        eachElement(body, body + size, [&](uint64_t child, const uint8_t* part, size_t length) {
            if (child == kInfo) {
                eachElement(part, part + length, [&](uint64_t field, const uint8_t* value, size_t n) {
                    if (field == kScale)
                        scale = ebmlUnsigned(value, n);
                    else if (field == kDuration)
                        duration = ebmlFloat(value, n);
                });
            } else if (child == kTracks) {
                eachElement(part, part + length, [&](uint64_t entry, const uint8_t* track, size_t n) {
                    if (entry != kEntry)
                        return;
                    uint64_t type = 0;
                    PrUVec2 extent{};
                    eachElement(track, track + n, [&](uint64_t field, const uint8_t* value, size_t m) {
                        if (field == kType) {
                            type = ebmlUnsigned(value, m);
                        } else if (field == kVideo) {
                            eachElement(value, value + m, [&](uint64_t pixel, const uint8_t* v, size_t k) {
                                if (pixel == kWidth)
                                    extent.x = uint32_t(ebmlUnsigned(v, k));
                                else if (pixel == kHeight)
                                    extent.y = uint32_t(ebmlUnsigned(v, k));
                            });
                        }
                    });
                    if (type == 1 && !out->hasVideo) {
                        out->hasVideo = true;
                        out->videoExtent = extent;
                    }
                    out->hasAudio |= type == 2;
                });
            }
        });
    });
    out->duration = !prF64IsNan(duration) ? duration * double(scale) / 1e9 : kPrF64Infinity;
    return segment;
}

// The MIME types of a container, and the codecs that a codecs parameter (RFC 6381) may name for it. A codec matches a
// name exactly, or as the part before a dot and a profile.
struct ContainerTypes {
    Span<const PrStringView> types;
    Span<const PrStringView> codecs;
};

constexpr PrStringView kMp4Types[] = {"video/mp4", "audio/mp4", "video/quicktime"};
constexpr PrStringView kMp4Codecs[] = {"mp4a", "avc1", "avc3", "hev1", "hvc1", "av01", "vp09", "opus", "flac"};
constexpr PrStringView kWaveTypes[] = {"audio/wav", "audio/wave", "audio/x-wav"};
constexpr PrStringView kWaveCodecs[] = {"1"};
constexpr PrStringView kOggTypes[] = {"audio/ogg", "video/ogg"};
constexpr PrStringView kOggCodecs[] = {"opus", "vorbis", "flac", "theora"};
constexpr PrStringView kWebmTypes[] = {"audio/webm", "video/webm"};
constexpr PrStringView kWebmCodecs[] = {"opus", "vorbis", "vp8", "vp9", "vp09", "av01"};
constexpr PrStringView kMpegTypes[] = {"audio/mpeg"};
constexpr PrStringView kMpegCodecs[] = {"mp3"};
constexpr PrStringView kFlacTypes[] = {"audio/flac"};
constexpr PrStringView kFlacCodecs[] = {"flac"};
constexpr PrStringView kAiffTypes[] = {"audio/aiff", "audio/x-aiff"};

constexpr ContainerTypes kContainers[] = {
    {kMp4Types, kMp4Codecs},
    {kWaveTypes, kWaveCodecs},
    {kOggTypes, kOggCodecs},
    {kWebmTypes, kWebmCodecs},
    {kMpegTypes, kMpegCodecs},
    {kFlacTypes, kFlacCodecs},
    {kAiffTypes, {}},
};

// Returns true if `codec` is one of the container's codecs.
bool holdsCodec(const ContainerTypes& container, PrStringView codec) {
    for (PrStringView name : container.codecs) {
        if (prAsciiEqualsFold(codec, name) ||
                (prAsciiStartsWithFold(codec, name) && codec.size > name.size && codec.data[name.size] == '.'))
            return true;
    }
    return false;
}

// Returns how well the codec plays a resource of `type` (html/#dom-navigator-canplaytype): Maybe for the type of a
// container that it reads, Probably if the type also names codecs and the container holds each of them, and No for any
// other type.
PrMediaSupport supportsType(PrMediaCodec*, PrStringView type) {
    PrMimeType* parsed = nullptr;
    if (!prMimeTypeCreate(type, &parsed))
        return PrMediaSupport_No;
    PrStringView essence = prMimeTypeEssence(parsed);
    PrMediaSupport support = PrMediaSupport_No;
    for (const ContainerTypes& container : kContainers) {
        bool named = false;
        for (PrStringView known : container.types)
            named = named || essence == known;
        if (!named)
            continue;
        support = PrMediaSupport_Maybe;
        PrStringView codecs{nullptr, 0};
        if (!prMimeTypeParameter(parsed, "codecs", &codecs))
            break;
        support = PrMediaSupport_Probably;
        for (size_t start = 0; start <= codecs.size && support != PrMediaSupport_No;) {
            size_t comma = start;
            while (comma < codecs.size && codecs.data[comma] != ',')
                ++comma;
            if (!holdsCodec(container, prStringTrim(prStringSlice(codecs, start, comma - start))))
                support = PrMediaSupport_No;
            start = comma + 1;
        }
        break;
    }
    prMimeTypeDestroy(parsed);
    return support;
}

void decoderDestroy(PrMediaDecoder* decoder) {
    prMemoryFree(static_cast<BuiltinDecoder*>(decoder));
}

// The codec reads what a resource holds, and decodes nothing of it, whatever the caller asks to decode.
PrStatus decoderCreate(PrMediaCodec*, PrBlob* blob, PrMediaDecodeFlags, PrGpuDevice* PR_NULLABLE,
        PrMediaDecoder* PR_NULLABLE* PR_NONNULL out, PrMediaInfo* info) {
    info->duration = kPrF64Nan;
    // The bytes say what the resource is, whatever type it was served as
    // (mimesniff/#sniffing-in-an-audio-or-video-context).
    PrByteView bytes = prBlobBytes(blob);
    bool read = false;
    switch (prMimeFormatFromBytes(bytes, PrStringView{})) {
        case PrMimeFormat_Mp4:
        case PrMimeFormat_M4a:
        case PrMimeFormat_QuickTime:
            read = readMovie(bytes, info);
            break;
        case PrMimeFormat_Wav:
            read = readWave(bytes, info);
            break;
        case PrMimeFormat_Aiff:
            read = readAiff(bytes, info);
            break;
        case PrMimeFormat_Mp3:
            read = readMp3(bytes, info);
            break;
        case PrMimeFormat_Flac:
            read = readFlac(bytes, info);
            break;
        case PrMimeFormat_Ogg:
            read = readOgg(bytes, info);
            break;
        case PrMimeFormat_Webm:
        case PrMimeFormat_Matroska:
            read = readMatroska(bytes, info);
            break;
        default:
            break;
    }
    if (!read)
        return PrStatus_NotSupported;
    BuiltinDecoder* d = allocZeroed<BuiltinDecoder>();
    d->destroyFn = decoderDestroy;
    *out = d;
    return PrStatus_Ok;
}

constexpr PrMediaCodec kBuiltin = {.supportsTypeFn = supportsType, .decoderCreateFn = decoderCreate};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrMediaCodec* prMediaBuiltinCreate(void) {
    // The codec holds no state, so every caller shares one table.
    return const_cast<PrMediaCodec*>(&kBuiltin);
}
