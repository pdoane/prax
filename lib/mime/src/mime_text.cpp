// Encodings shared by MIME's readers and writers (mime_text.h).

#include "mime/src/mime_text.h"

#include "pr/ascii.h"
#include "pr/charset.h"
#include "pr/string_ops.h"

namespace pr_impl {

namespace {

constexpr char kBase64Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

// The most UTF-8 bytes in one encoded word: "=?utf-8?B?" and "?=" take 12 of its 75 characters, and the remaining 60
// characters of base64 hold 45 bytes (RFC 2047 section 2).
constexpr size_t kEncodedWordBytes = 45;

int base64Value(char c) {
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == '/')
        return 63;
    return -1;
}

// An encoded word (RFC 2047 section 2): its charset, without the language suffix that RFC 2231 section 5 allows, its
// encoding, its encoded text, and the index after its "?=".
struct EncodedWord {
    PrStringView charset;
    char encoding;
    PrStringView content;
    size_t end;
};

// The most characters of an encoded word: it lies on one line, which holds at most 998 (RFC 5322 section 2.1.1). The
// bound keeps the search for a word's end from crossing a long run of text, once for each "=?" in it.
constexpr size_t kMaxEncodedWord = 998;

// Parses the encoded word that starts with the "=?" at `at`. Returns false if it is not a valid encoded word.
bool readEncodedWord(PrStringView text, size_t at, EncodedWord* out) {
    if (text.size - at > kMaxEncodedWord)
        text = prStringHead(text, at + kMaxEncodedWord);
    size_t i = at + 2;
    size_t charsetStart = i;
    while (i < text.size && text.data[i] != '?' && !mimeIsFoldSpace(text.data[i]))
        ++i;
    if (i + 3 >= text.size || text.data[i] != '?' || i == charsetStart)
        return false;
    PrStringView charset = prStringSlice(text, charsetStart, i - charsetStart);
    char encoding = prAsciiLower(text.data[i + 1]);
    if ((encoding != 'b' && encoding != 'q') || text.data[i + 2] != '?')
        return false;
    size_t contentStart = i + 3;
    size_t contentEnd = contentStart;
    while (contentEnd + 1 < text.size && !(text.data[contentEnd] == '?' && text.data[contentEnd + 1] == '=')) {
        if (mimeIsFoldSpace(text.data[contentEnd]))
            return false;
        ++contentEnd;
    }
    if (contentEnd + 1 >= text.size)
        return false;
    *out = EncodedWord{
        .charset = prStringHead(charset, prStringFindByte(charset, '*')),
        .encoding = encoding,
        .content = prStringSlice(text, contentStart, contentEnd - contentStart),
        .end = contentEnd + 2,
    };
    return true;
}

// Decodes an encoded word's text and appends the bytes to `out`.
void decodeWord(const EncodedWord& word, PrTextBuffer* out) {
    if (word.encoding == 'b') {
        mimeDecodeBase64(word.content, out);
        return;
    }
    // The Q encoding writes a space as `_` (RFC 2047 section 4.2).
    PrStringView content = word.content;
    for (size_t i = 0; i < content.size; ++i) {
        char c = content.data[i];
        int high = c == '=' && i + 2 < content.size ? mimeHexValue(content.data[i + 1]) : -1;
        int low = high >= 0 ? mimeHexValue(content.data[i + 2]) : -1;
        if (c == '_') {
            prTextBufferAppendChar(out, ' ');
        } else if (high >= 0 && low >= 0) {
            prTextBufferAppendChar(out, char(high << 4 | low));
            i += 2;
        } else {
            prTextBufferAppendChar(out, c);
        }
    }
}

// The state of decoding unstructured text: the text so far as raw bytes, with 8-bit bytes read as UTF-8 at the end, and
// the bytes of consecutive same-charset encoded words waiting to be decoded together.
struct TextDecoder {
    PrTextBuffer text;
    PrTextBuffer pending;
    PrStringView pendingCharset;
    bool waiting;
};

void flushPending(TextDecoder* decoder) {
    if (!decoder->waiting)
        return;
    mimeDecodeCharset(decoder->pendingCharset, prTextBufferView(&decoder->pending), &decoder->text);
    prTextBufferResize(&decoder->pending, 0);
    decoder->waiting = false;
}

// Appends the bytes that the `count` characters of a group cut short hold, in `bits`: one or two for two or three
// characters, and none for a single character.
void appendPartialGroup(uint32_t bits, uint32_t count, PrTextBuffer* out) {
    if (count == 2) {
        prTextBufferAppendChar(out, char(bits >> 4));
    } else if (count == 3) {
        prTextBufferAppendChar(out, char(bits >> 10));
        prTextBufferAppendChar(out, char(bits >> 2));
    }
}

} // namespace

bool mimeIsTokenChar(char c) {
    constexpr PrStringView kSpecials = "()<>@,;:\\\"/[]?=";
    return c > ' ' && c < 127 && prStringFindByte(kSpecials, c) == kSpecials.size;
}

bool mimeIsMediaType(PrStringView type) {
    size_t slash = prStringFindByte(type, '/');
    if (slash == 0 || slash + 1 >= type.size)
        return false;
    for (size_t i = 0; i < type.size; ++i) {
        if (i != slash && !mimeIsTokenChar(type.data[i]))
            return false;
    }
    return true;
}

int mimeHexValue(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

void mimeDecodeBase64(PrStringView text, PrTextBuffer* out) {
    uint32_t bits = 0;
    uint32_t count = 0;
    for (char c : text) {
        if (c == '=') {
            appendPartialGroup(bits, count, out);
            bits = 0;
            count = 0;
            continue;
        }
        int value = base64Value(c);
        if (value < 0)
            continue;
        bits = bits << 6 | uint32_t(value);
        if (++count == 4) {
            prTextBufferAppendChar(out, char(bits >> 16));
            prTextBufferAppendChar(out, char(bits >> 8));
            prTextBufferAppendChar(out, char(bits));
            bits = 0;
            count = 0;
        }
    }
    appendPartialGroup(bits, count, out);
}

void mimeEncodeBase64(PrStringView bytes, PrTextBuffer* out) {
    for (size_t at = 0; at < bytes.size; at += 3) {
        size_t left = bytes.size - at;
        uint32_t group = uint32_t(uint8_t(bytes.data[at])) << 16;
        if (left > 1)
            group |= uint32_t(uint8_t(bytes.data[at + 1])) << 8;
        if (left > 2)
            group |= uint8_t(bytes.data[at + 2]);
        prTextBufferAppendChar(out, kBase64Alphabet[group >> 18 & 63]);
        prTextBufferAppendChar(out, kBase64Alphabet[group >> 12 & 63]);
        prTextBufferAppendChar(out, left > 1 ? kBase64Alphabet[group >> 6 & 63] : '=');
        prTextBufferAppendChar(out, left > 2 ? kBase64Alphabet[group & 63] : '=');
    }
}

void mimeDecodeCharset(PrStringView label, PrStringView bytes, PrTextBuffer* out) {
    PrCharset charset = prCharsetFromLabel(label);
    if (charset == PrCharset_None)
        charset = PrCharset_Utf8;
    PrCharsetDecoder decoder = prCharsetDecoderMake(charset, 0);
    size_t most = prCharsetDecodeMaxSize(&decoder, bytes.size);
    // Reserving the whole size, not a truncation of it, ends the process if the text could never fit in a buffer.
    prTextBufferReserve(out, most);
    size_t size = 0;
    prCharsetDecode(&decoder, bytes, PrCharsetInput_Final, out->data + out->size, &size);
    out->size += uint32_t(size);
}

void mimeDecodeText(PrStringView value, PrTextBuffer* out) {
    TextDecoder decoder = {};
    PrStringView space = {};    // whitespace since the last word, written before the next
    bool afterEncoded = false;
    bool eightBit = false;
    EncodedWord word = {};
    for (size_t at = 0; at < value.size;) {
        char c = value.data[at];
        if (mimeIsFoldSpace(c)) {
            size_t start = at;
            while (at < value.size && mimeIsFoldSpace(value.data[at]))
                ++at;
            space = prStringSlice(value, start, at - start);
            continue;
        }
        if (c == '=' && at + 1 < value.size && value.data[at + 1] == '?' && readEncodedWord(value, at, &word)) {
            // Whitespace between two encoded words is removed, and adjacent words in the same charset are decoded
            // together (RFC 2047 section 6.2).
            if (!afterEncoded || !prAsciiEqualsFold(decoder.pendingCharset, word.charset)) {
                flushPending(&decoder);
                if (!afterEncoded && decoder.text.size != 0 && space.size != 0)
                    prTextBufferAppendChar(&decoder.text, ' ');
            }
            decoder.pendingCharset = word.charset;
            decoder.waiting = true;
            decodeWord(word, &decoder.pending);
            afterEncoded = true;
            space = {};
            at = word.end;
            continue;
        }
        flushPending(&decoder);
        // Unfolding removes the line breaks but keeps the spaces and tabs.
        if (decoder.text.size != 0) {
            for (char s : space) {
                if (s != '\r' && s != '\n')
                    prTextBufferAppendChar(&decoder.text, s);
            }
        }
        space = {};
        afterEncoded = false;
        eightBit = eightBit || uint8_t(c) > 127;
        prTextBufferAppendChar(&decoder.text, c);
        ++at;
    }
    flushPending(&decoder);
    if (eightBit)
        mimeDecodeCharset("utf-8", prTextBufferView(&decoder.text), out);
    else
        prTextBufferAppend(out, prTextBufferView(&decoder.text));
    prTextBufferReset(&decoder.text);
    prTextBufferReset(&decoder.pending);
}

uint32_t mimeEncodeWords(PrStringView text, uint32_t column, PrTextBuffer* out) {
    constexpr uint32_t kDelimiters = 12;        // "=?utf-8?B?" and "?="
    for (size_t at = 0; at < text.size;) {
        if (at != 0 || column + kMimeSmallestEncodedWord > kMimeEncodedWordLineLimit) {
            prTextBufferAppend(out, "\r\n ");
            column = 1;
        }
        size_t room = (kMimeEncodedWordLineLimit - column - kDelimiters) / 4 * 3;
        size_t bytes = room < kEncodedWordBytes ? room : kEncodedWordBytes;
        size_t end = at + bytes < text.size ? at + bytes : text.size;
        // Back up to the start of a code point, so that each word decodes independently. The room holds any one.
        while (end < text.size && end > at + 1 && (uint8_t(text.data[end]) & 0xc0) == 0x80)
            --end;
        size_t start = out->size;
        prTextBufferAppend(out, "=?utf-8?B?");
        mimeEncodeBase64(prStringSlice(text, at, end - at), out);
        prTextBufferAppend(out, "?=");
        column += uint32_t(out->size - start);
        at = end;
    }
    return column;
}

void mimeAppendToken(PrStringView text, PrStringView excluded, PrTextBuffer* out) {
    for (char c : text) {
        if (uint8_t(c) >= 0x20 && uint8_t(c) != 0x7f && prStringFindByte(excluded, c) == excluded.size)
            prTextBufferAppendChar(out, c);
    }
}

PrStringView mimeKeep(Arena* arena, PrStringView text) {
    if (text.isNull())
        return {};
    if (text.size == 0)
        return "";
    return PrStringView(arena->copy(text.data, uint32_t(text.size)), text.size);
}

} // namespace pr_impl
