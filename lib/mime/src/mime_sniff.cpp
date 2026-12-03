// MIME type sniffing (mimesniff): the computed MIME type of a resource, determined from its supplied type and its first
// bytes.

#include "pr/mime_sniff.h"
#include "mime/src/mime_sniff.h"

#include "pr/ascii.h"
#include "pr/mem.h"
#include "pr/mime.h"
#include "pr/span.h"

namespace pr_impl {

namespace {

// How a row of a pattern table matches, beyond its pattern and mask.
enum {
    SniffPatternFlag_IgnoreWhitespace = 1u << 0,    // whitespace bytes before the pattern are ignored
    SniffPatternFlag_TagTerminated = 1u << 1,       // a tag-terminating byte (0xTT) follows the pattern
    SniffPatternFlag_Html = SniffPatternFlag_IgnoreWhitespace | SniffPatternFlag_TagTerminated,
};
typedef uint8_t SniffPatternFlags;

// The longest pattern of the tables, without a tag-terminating byte.
constexpr uint32_t kMaxPatternBytes = 14;

// A row of a table of byte patterns (mimesniff/#matching-a-mime-type-pattern). The pattern and the mask are written as
// the standard's tables write them, with a tag-terminating byte as a flag.
struct SniffPattern {
    uint8_t pattern[kMaxPatternBytes];
    uint8_t mask[kMaxPatternBytes];
    uint8_t size;
    SniffPatternFlags flags;
    PrStringView type;
};

// The HTML rows of the scriptable table of mimesniff/#rules-for-identifying-an-unknown-mime-type.
constexpr SniffPattern kHtmlPatterns[] = {
    {
        {0x3C, 0x21, 0x44, 0x4F, 0x43, 0x54, 0x59, 0x50, 0x45, 0x20, 0x48, 0x54, 0x4D, 0x4C},
        {0xFF, 0xFF, 0xDF, 0xDF, 0xDF, 0xDF, 0xDF, 0xDF, 0xDF, 0xFF, 0xDF, 0xDF, 0xDF, 0xDF}, 14, SniffPatternFlag_Html,
        "text/html",
    },
    {{0x3C, 0x48, 0x54, 0x4D, 0x4C}, {0xFF, 0xDF, 0xDF, 0xDF, 0xDF}, 5, SniffPatternFlag_Html, "text/html"},
    {{0x3C, 0x48, 0x45, 0x41, 0x44}, {0xFF, 0xDF, 0xDF, 0xDF, 0xDF}, 5, SniffPatternFlag_Html, "text/html"},
    {{0x3C, 0x53, 0x43, 0x52, 0x49, 0x50, 0x54}, {0xFF, 0xDF, 0xDF, 0xDF, 0xDF, 0xDF, 0xDF}, 7, SniffPatternFlag_Html, "text/html"},
    {{0x3C, 0x49, 0x46, 0x52, 0x41, 0x4D, 0x45}, {0xFF, 0xDF, 0xDF, 0xDF, 0xDF, 0xDF, 0xDF}, 7, SniffPatternFlag_Html, "text/html"},
    {{0x3C, 0x48, 0x31}, {0xFF, 0xDF, 0xFF}, 3, SniffPatternFlag_Html, "text/html"},
    {{0x3C, 0x44, 0x49, 0x56}, {0xFF, 0xDF, 0xDF, 0xDF}, 4, SniffPatternFlag_Html, "text/html"},
    {{0x3C, 0x46, 0x4F, 0x4E, 0x54}, {0xFF, 0xDF, 0xDF, 0xDF, 0xDF}, 5, SniffPatternFlag_Html, "text/html"},
    {{0x3C, 0x54, 0x41, 0x42, 0x4C, 0x45}, {0xFF, 0xDF, 0xDF, 0xDF, 0xDF, 0xDF}, 6, SniffPatternFlag_Html, "text/html"},
    {{0x3C, 0x41}, {0xFF, 0xDF}, 2, SniffPatternFlag_Html, "text/html"},
    {{0x3C, 0x53, 0x54, 0x59, 0x4C, 0x45}, {0xFF, 0xDF, 0xDF, 0xDF, 0xDF, 0xDF}, 6, SniffPatternFlag_Html, "text/html"},
    {{0x3C, 0x54, 0x49, 0x54, 0x4C, 0x45}, {0xFF, 0xDF, 0xDF, 0xDF, 0xDF, 0xDF}, 6, SniffPatternFlag_Html, "text/html"},
    {{0x3C, 0x42}, {0xFF, 0xDF}, 2, SniffPatternFlag_Html, "text/html"},
    {{0x3C, 0x42, 0x4F, 0x44, 0x59}, {0xFF, 0xDF, 0xDF, 0xDF, 0xDF}, 5, SniffPatternFlag_Html, "text/html"},
    {{0x3C, 0x42, 0x52}, {0xFF, 0xDF, 0xDF}, 3, SniffPatternFlag_Html, "text/html"},
    {{0x3C, 0x50}, {0xFF, 0xDF}, 2, SniffPatternFlag_Html, "text/html"},
    {{0x3C, 0x21, 0x2D, 0x2D}, {0xFF, 0xFF, 0xFF, 0xFF}, 4, SniffPatternFlag_Html, "text/html"},
};

// The rows of the scriptable table that follow its HTML rows.
constexpr SniffPattern kScriptablePatterns[] = {
    {{0x3C, 0x3F, 0x78, 0x6D, 0x6C}, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 5, SniffPatternFlag_IgnoreWhitespace, "text/xml"},
    {{0x25, 0x50, 0x44, 0x46, 0x2D}, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 5, 0, "application/pdf"},
};

// The table of mimesniff/#rules-for-identifying-an-unknown-mime-type that applies whether or not scriptable types are
// sniffed.
constexpr SniffPattern kUnscriptablePatterns[] = {
    {
        {0x25, 0x21, 0x50, 0x53, 0x2D, 0x41, 0x64, 0x6F, 0x62, 0x65, 0x2D},
        {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 11, 0, "application/postscript",
    },
    {{0xFE, 0xFF, 0x00, 0x00}, {0xFF, 0xFF, 0x00, 0x00}, 4, 0, "text/plain"},
    {{0xFF, 0xFE, 0x00, 0x00}, {0xFF, 0xFF, 0x00, 0x00}, 4, 0, "text/plain"},
    {{0xEF, 0xBB, 0xBF, 0x00}, {0xFF, 0xFF, 0xFF, 0x00}, 4, 0, "text/plain"},
};

// mimesniff/#matching-an-image-type-pattern
constexpr SniffPattern kImagePatterns[] = {
    {{0x00, 0x00, 0x01, 0x00}, {0xFF, 0xFF, 0xFF, 0xFF}, 4, 0, "image/x-icon"},
    {{0x00, 0x00, 0x02, 0x00}, {0xFF, 0xFF, 0xFF, 0xFF}, 4, 0, "image/x-icon"},
    {{0x42, 0x4D}, {0xFF, 0xFF}, 2, 0, "image/bmp"},
    {{0x47, 0x49, 0x46, 0x38, 0x37, 0x61}, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 6, 0, "image/gif"},
    {{0x47, 0x49, 0x46, 0x38, 0x39, 0x61}, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 6, 0, "image/gif"},
    {
        {0x52, 0x49, 0x46, 0x46, 0x00, 0x00, 0x00, 0x00, 0x57, 0x45, 0x42, 0x50, 0x56, 0x50},
        {0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 14, 0, "image/webp",
    },
    {
        {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A}, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 8, 0,
        "image/png",
    },
    {{0xFF, 0xD8, 0xFF}, {0xFF, 0xFF, 0xFF}, 3, 0, "image/jpeg"},
};

// The table of mimesniff/#matching-an-audio-or-video-type-pattern.
constexpr SniffPattern kAudioVideoPatterns[] = {
    {
        {0x46, 0x4F, 0x52, 0x4D, 0x00, 0x00, 0x00, 0x00, 0x41, 0x49, 0x46, 0x46},
        {0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}, 12, 0, "audio/aiff",
    },
    {{0x49, 0x44, 0x33}, {0xFF, 0xFF, 0xFF}, 3, 0, "audio/mpeg"},
    {{0x4F, 0x67, 0x67, 0x53, 0x00}, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 5, 0, "application/ogg"},
    {
        {0x4D, 0x54, 0x68, 0x64, 0x00, 0x00, 0x00, 0x06}, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 8, 0,
        "audio/midi",
    },
    {
        {0x52, 0x49, 0x46, 0x46, 0x00, 0x00, 0x00, 0x00, 0x41, 0x56, 0x49, 0x20},
        {0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}, 12, 0, "video/avi",
    },
    {
        {0x52, 0x49, 0x46, 0x46, 0x00, 0x00, 0x00, 0x00, 0x57, 0x41, 0x56, 0x45},
        {0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}, 12, 0, "audio/wave",
    },
};

// mimesniff/#matching-an-archive-type-pattern
constexpr SniffPattern kArchivePatterns[] = {
    {{0x1F, 0x8B, 0x08}, {0xFF, 0xFF, 0xFF}, 3, 0, "application/x-gzip"},
    {{0x50, 0x4B, 0x03, 0x04}, {0xFF, 0xFF, 0xFF, 0xFF}, 4, 0, "application/zip"},
    {
        {0x52, 0x61, 0x72, 0x21, 0x1A, 0x07, 0x00}, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 7, 0,
        "application/x-rar-compressed",
    },
};

// mimesniff/#whitespace-byte
bool isWhitespaceByte(uint8_t byte) {
    return byte == 0x09 || byte == 0x0A || byte == 0x0C || byte == 0x0D || byte == 0x20;
}

// mimesniff/#binary-data-byte
bool isBinaryDataByte(uint8_t byte) {
    return byte <= 0x08 || byte == 0x0B || (byte >= 0x0E && byte <= 0x1A) || (byte >= 0x1C && byte <= 0x1F);
}

// mimesniff/#pattern-matching-algorithm
bool matchesPattern(PrByteView input, const SniffPattern& row) {
    bool terminated = (row.flags & SniffPatternFlag_TagTerminated) != 0;
    if (input.size < size_t(row.size) + (terminated ? 1 : 0))
        return false;
    size_t s = 0;
    if ((row.flags & SniffPatternFlag_IgnoreWhitespace) != 0) {
        while (s < input.size && isWhitespaceByte(input.data[s]))
            ++s;
    }
    for (uint32_t p = 0; p < row.size; ++p, ++s) {
        if (s == input.size || (input.data[s] & row.mask[p]) != row.pattern[p])
            return false;
    }
    // mimesniff/#tag-terminating-byte
    return !terminated || (s < input.size && (input.data[s] == 0x20 || input.data[s] == 0x3E));
}

// Returns the type of the first row of `table` that `input` matches, or the null view if it matches none.
PrStringView matchTable(PrByteView input, Span<const SniffPattern> table) {
    for (const SniffPattern& row : table) {
        if (matchesPattern(input, row))
            return row.type;
    }
    return PrStringView{nullptr, 0};
}

// mimesniff/#signature-for-mp4
bool matchesMp4(PrByteView sequence) {
    size_t length = sequence.size;
    if (length < 12)
        return false;
    uint32_t boxSize = prMemReadBeU32(sequence.data);
    if (length < boxSize || boxSize % 4 != 0)
        return false;
    if (!prMemEquals(sequence.data + 4, "ftyp", 4))
        return false;
    if (prMemEquals(sequence.data + 8, "mp4", 3))
        return true;
    for (size_t bytesRead = 16; bytesRead < boxSize; bytesRead += 4) {
        if (prMemEquals(sequence.data + bytesRead, "mp4", 3))
            return true;
    }
    return false;
}

// Returns the number size of the vint at `sequence[iter]` (mimesniff/#parse-a-vint): one more than the number of
// leading zero bits of its first byte, at most 8.
size_t vintSize(PrByteView sequence, size_t iter) {
    constexpr size_t kMaxVintLength = 8;
    uint8_t mask = 128;
    size_t numberSize = 1;
    while (numberSize < kMaxVintLength && numberSize < sequence.size && (sequence.data[iter] & mask) == 0) {
        mask >>= 1;
        ++numberSize;
    }
    return numberSize;
}

// Returns true if `pattern` begins at `sequence[offset]` after any 0x00 bytes (mimesniff/#matching-a-padded-sequence).
bool matchesPaddedSequence(PrByteView sequence, PrStringView pattern, size_t offset) {
    size_t s = offset;
    while (s < sequence.size && sequence.data[s] == 0x00)
        ++s;
    return sequence.size - s >= pattern.size && prMemEquals(sequence.data + s, pattern.data, pattern.size);
}

// mimesniff/#signature-for-webm. When the steps abort inside the loop, the search goes on at the next byte.
bool matchesWebm(PrByteView sequence) {
    size_t length = sequence.size;
    if (length < 4 || !prMemEquals(sequence.data, "\x1A\x45\xDF\xA3", 4))
        return false;
    for (size_t iter = 4; iter < length && iter < 38; ++iter) {
        if (iter + 1 >= length || sequence.data[iter] != 0x42 || sequence.data[iter + 1] != 0x82)
            continue;
        size_t at = iter + 2;
        if (at >= length)
            continue;
        at += vintSize(sequence, at);
        if (at >= length - 4)
            continue;
        if (matchesPaddedSequence(sequence, "webm", at))
            return true;
    }
    return false;
}

// The fields of an MP3 frame header that mimesniff/#parse-an-mp3-frame reads.
struct Mp3Frame {
    uint32_t version;
    uint32_t bitrate;
    uint32_t samplerate;
    bool padded;
};

// mimesniff/#match-an-mp3-header, for the header at `s`.
bool matchesMp3Header(PrByteView sequence, size_t s) {
    if (sequence.size < s + 4)
        return false;
    const uint8_t* header = sequence.data + s;
    if (header[0] != 0xFF || (header[1] & 0xE0) != 0xE0)
        return false;
    uint32_t layer = (header[1] & 0x06) >> 1;
    uint32_t bitRate = (header[2] & 0xF0) >> 4;
    uint32_t sampleRate = (header[2] & 0x0C) >> 2;
    return layer != 0 && bitRate != 15 && sampleRate != 3 && 4 - layer == 3;
}

// mimesniff/#parse-an-mp3-frame, for the header at `s`.
//
// The standard chooses the bitrate table, and the scale of the frame size, by version bits that swap MPEG-1 with MPEG-2
// and 2.5. The tables hold the Layer III bitrates of ISO/IEC 11172-3 and 13818-3, and this follows those standards:
// MPEG-1 (version 3) has the mp3-rates and a scale of 144, and MPEG-2 and 2.5 have the mp2.5-rates and a scale of 72.
Mp3Frame parseMp3Frame(PrByteView sequence, size_t s) {
    constexpr uint32_t kMp3Rates[] = {
        0, 32000, 40000, 48000, 56000, 64000, 80000, 96000, 112000, 128000, 160000, 192000, 224000, 256000, 320000,
    };
    constexpr uint32_t kMp25Rates[] = {
        0, 8000, 16000, 24000, 32000, 40000, 48000, 56000, 64000, 80000, 96000, 112000, 128000, 144000, 160000,
    };
    constexpr uint32_t kSampleRates[] = {44100, 48000, 32000};
    const uint8_t* header = sequence.data + s;
    Mp3Frame frame{.version = uint32_t(header[1] & 0x18) >> 3};
    uint32_t bitrateIndex = (header[2] & 0xF0) >> 4;
    frame.bitrate = frame.version == 3 ? kMp3Rates[bitrateIndex] : kMp25Rates[bitrateIndex];
    frame.samplerate = kSampleRates[(header[2] & 0x0C) >> 2];
    if (frame.version == 2)
        frame.samplerate /= 2;
    if (frame.version == 0)
        frame.samplerate /= 4;
    frame.padded = (header[2] & 0x02) != 0;
    return frame;
}

// mimesniff/#compute-an-mp3-frame-size
size_t mp3FrameSize(const Mp3Frame& frame) {
    uint32_t scale = frame.version == 3 ? 144 : 72;
    size_t size = size_t(frame.bitrate) * scale / frame.samplerate;
    return frame.padded ? size + 1 : size;
}

// mimesniff/#signature-for-mp3-without-id3. The standard bounds the frame size by "s - length", which is read as the
// bytes that remain after `s`.
bool matchesMp3WithoutId3(PrByteView sequence) {
    size_t s = 0;
    if (!matchesMp3Header(sequence, s))
        return false;
    size_t skippedBytes = mp3FrameSize(parseMp3Frame(sequence, s));
    if (skippedBytes < 4 || skippedBytes > sequence.size - s)
        return false;
    s += skippedBytes;
    return matchesMp3Header(sequence, s);
}

// mimesniff/#image-type-pattern-matching-algorithm
PrStringView imageType(PrByteView header) {
    return matchTable(header, kImagePatterns);
}

// mimesniff/#audio-or-video-type-pattern-matching-algorithm
PrStringView audioOrVideoType(PrByteView header) {
    PrStringView type = matchTable(header, kAudioVideoPatterns);
    if (type.data != nullptr)
        return type;
    if (matchesMp4(header))
        return "video/mp4";
    if (matchesWebm(header))
        return "video/webm";
    if (matchesMp3WithoutId3(header))
        return "audio/mpeg";
    return PrStringView{nullptr, 0};
}

// mimesniff/#rules-for-text-or-binary
PrStringView textOrBinaryType(PrByteView header) {
    return mimeSniffIsText(header) ? "text/plain" : "application/octet-stream";
}

// Returns the computed type of a resource with an unknown MIME type whose resource header is `header`
// (mimesniff/#rules-for-identifying-an-unknown-mime-type). HTML, XML and PDF are identified only if `scriptable` is
// true.
PrStringView unknownType(PrByteView header, bool scriptable) {
    if (scriptable) {
        if (mimeSniffMatchesHtml(header))
            return "text/html";
        PrStringView type = matchTable(header, kScriptablePatterns);
        if (type.data != nullptr)
            return type;
    }
    PrStringView type = matchTable(header, kUnscriptablePatterns);
    if (type.data == nullptr)
        type = imageType(header);
    if (type.data == nullptr)
        type = audioOrVideoType(header);
    if (type.data == nullptr)
        type = matchTable(header, kArchivePatterns);
    if (type.data != nullptr)
        return type;
    for (size_t i = 0; i < header.size; ++i) {
        if (isBinaryDataByte(header.data[i]))
            return "application/octet-stream";
    }
    return "text/plain";
}

// Returns true if there is no supplied type, or its essence is one that mimesniff counts as unknown.
bool isUnknownType(PrStringView supplied) {
    PrStringView essence = prMimeTypeEssenceFromString(supplied);
    return supplied.data == nullptr || prAsciiEqualsFold(essence, "unknown/unknown") ||
        prAsciiEqualsFold(essence, "application/unknown") || essence == "*/*";
}

// Returns true if the supplied type is an XML MIME type or an HTML MIME type, which is never sniffed.
bool isXmlOrHtmlType(PrStringView supplied) {
    return supplied.data != nullptr &&
        (prMimeTypeIsXml(supplied) || prAsciiEqualsFold(prMimeTypeEssenceFromString(supplied), "text/html"));
}

bool isImageType(PrStringView supplied) {
    return prAsciiStartsWithFold(prMimeTypeEssenceFromString(supplied), "image/");
}

bool isAudioOrVideoType(PrStringView supplied) {
    PrStringView essence = prMimeTypeEssenceFromString(supplied);
    return prAsciiStartsWithFold(essence, "audio/") || prAsciiStartsWithFold(essence, "video/") ||
        prAsciiEqualsFold(essence, "application/ogg");
}

} // namespace

bool mimeSniffMatchesHtml(PrByteView header) {
    return matchTable(header, kHtmlPatterns).data != nullptr;
}

bool mimeSniffIsText(PrByteView header) {
    if (header.size >= 2 && ((header.data[0] == 0xFE && header.data[1] == 0xFF) ||
            (header.data[0] == 0xFF && header.data[1] == 0xFE)))
        return true;
    if (header.size >= 3 && header.data[0] == 0xEF && header.data[1] == 0xBB && header.data[2] == 0xBF)
        return true;
    for (size_t i = 0; i < header.size; ++i) {
        if (isBinaryDataByte(header.data[i]))
            return false;
    }
    return true;
}

} // namespace pr_impl

using namespace pr_impl;

bool prMimeSniffIsApacheBugType(PrStringView contentType) {
    return contentType == "text/plain" || contentType == "text/plain; charset=ISO-8859-1" ||
        contentType == "text/plain; charset=iso-8859-1" || contentType == "text/plain; charset=UTF-8";
}

bool prMimeSniffNeedsHeader(const PrMimeSniffResource* resource) {
    PrStringView supplied = resource->supplied;
    if (isXmlOrHtmlType(supplied))
        return false;
    if (isUnknownType(supplied))
        return true;
    if ((resource->flags & PrMimeSniffFlag_NoSniff) != 0)
        return false;
    return (resource->flags & PrMimeSniffFlag_CheckForApacheBug) != 0 || isImageType(supplied) ||
        isAudioOrVideoType(supplied);
}

PrStringView prMimeSniffComputedType(const PrMimeSniffResource* resource, PrByteView header) {
    PrStringView supplied = resource->supplied;
    if (!prMimeSniffNeedsHeader(resource))
        return supplied;
    if (header.size > kPrMimeSniffMaxHeaderBytes)
        header.size = kPrMimeSniffMaxHeaderBytes;
    if (isUnknownType(supplied))
        return unknownType(header, (resource->flags & PrMimeSniffFlag_NoSniff) == 0);
    if ((resource->flags & PrMimeSniffFlag_CheckForApacheBug) != 0)
        return textOrBinaryType(header);
    PrStringView matched = isImageType(supplied) ? imageType(header) : audioOrVideoType(header);
    return matched.data != nullptr ? matched : supplied;
}
