// Content transfer encodings (RFC 2045 section 6).

#include "pr/mime_transfer.h"

#include "pr/ascii.h"
#include "pr/string_ops.h"

#include "mime/src/mime_text.h"

namespace pr_impl {

namespace {

// The most characters in an encoded line, not counting its line break (RFC 2045 sections 6.7 and 6.8).
constexpr uint32_t kLineLimit = 76;

void decodeQuotedPrintable(PrStringView text, PrTextBuffer* out) {
    size_t at = 0;
    while (at < text.size) {
        // Each line, without its line break and trailing whitespace (RFC 2045 section 6.7, rule 3).
        size_t lineEnd = at;
        while (lineEnd < text.size && text.data[lineEnd] != '\n')
            ++lineEnd;
        bool broken = lineEnd < text.size;
        size_t contentEnd = lineEnd;
        if (contentEnd > at && text.data[contentEnd - 1] == '\r')
            --contentEnd;
        while (contentEnd > at && prAsciiIsTabOrSpace(text.data[contentEnd - 1]))
            --contentEnd;
        bool soft = false;
        for (size_t i = at; i < contentEnd; ++i) {
            char c = text.data[i];
            if (c != '=') {
                prTextBufferAppendChar(out, c);
                continue;
            }
            if (i + 1 == contentEnd) {
                soft = true;
                break;
            }
            int high = i + 2 < contentEnd ? mimeHexValue(text.data[i + 1]) : -1;
            int low = high >= 0 ? mimeHexValue(text.data[i + 2]) : -1;
            if (high < 0 || low < 0) {
                prTextBufferAppendChar(out, c);
                continue;
            }
            prTextBufferAppendChar(out, char(high << 4 | low));
            i += 2;
        }
        if (broken && !soft)
            prTextBufferAppend(out, "\r\n");
        at = broken ? lineEnd + 1 : lineEnd;
    }
}

// Quoted-printable encoder state: the current column in the line being written.
struct QuotedPrintableWriter {
    PrTextBuffer* out;
    uint32_t column;
};

// Appends `piece`, a character or its escape. First inserts a soft line break if the piece would exceed the line limit,
// leaving room for the break's `=`.
void putPiece(QuotedPrintableWriter* writer, PrStringView piece) {
    if (writer->column + piece.size > kLineLimit - 1) {
        prTextBufferAppend(writer->out, "=\r\n");
        writer->column = 0;
    }
    prTextBufferAppend(writer->out, piece);
    writer->column += uint32_t(piece.size);
}

// Returns true if the byte at `at` is the last one on its line.
bool endsLine(PrStringView text, size_t at) {
    return at + 1 == text.size || text.data[at + 1] == '\n' ||
        (text.data[at + 1] == '\r' && at + 2 < text.size && text.data[at + 2] == '\n');
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrMimeTransferEncoding prMimeTransferEncodingFromName(PrStringView name) {
    // The value is a token, possibly surrounded by comments and folding whitespace.
    PrStringView token = {};
    uint32_t depth = 0;
    for (size_t at = 0; at < name.size && token.size == 0; ++at) {
        char c = name.data[at];
        if (c == '(') {
            ++depth;
        } else if (c == ')' && depth > 0) {
            --depth;
        } else if (depth == 0 && !prAsciiIsSpace(c)) {
            size_t end = at;
            while (end < name.size && !prAsciiIsSpace(name.data[end]) && name.data[end] != '(')
                ++end;
            token = prStringSlice(name, at, end - at);
        }
    }
    if (token.size == 0 || prAsciiEqualsFold(token, "7bit"))
        return PrMimeTransferEncoding_SevenBit;
    if (prAsciiEqualsFold(token, "8bit"))
        return PrMimeTransferEncoding_EightBit;
    if (prAsciiEqualsFold(token, "binary"))
        return PrMimeTransferEncoding_Binary;
    if (prAsciiEqualsFold(token, "quoted-printable"))
        return PrMimeTransferEncoding_QuotedPrintable;
    if (prAsciiEqualsFold(token, "base64"))
        return PrMimeTransferEncoding_Base64;
    return PrMimeTransferEncoding_Unknown;
}

PrStringView prMimeTransferEncodingName(PrMimeTransferEncoding encoding) {
    switch (encoding) {
        case PrMimeTransferEncoding_SevenBit:
            return "7bit";
        case PrMimeTransferEncoding_EightBit:
            return "8bit";
        case PrMimeTransferEncoding_Binary:
            return "binary";
        case PrMimeTransferEncoding_QuotedPrintable:
            return "quoted-printable";
        case PrMimeTransferEncoding_Base64:
            return "base64";
        default:
            return {};
    }
}

void prMimeTransferDecode(PrMimeTransferEncoding encoding, PrStringView text, PrTextBuffer* out) {
    if (encoding == PrMimeTransferEncoding_Base64)
        mimeDecodeBase64(text, out);
    else if (encoding == PrMimeTransferEncoding_QuotedPrintable)
        decodeQuotedPrintable(text, out);
    else
        prTextBufferAppend(out, text);
}

void prMimeTransferEncodeBase64(PrByteView bytes, PrTextBuffer* out) {
    // Each line holds 57 bytes, which encode to 76 characters.
    constexpr size_t kLineBytes = kLineLimit / 4 * 3;
    PrStringView text = prStringFromBytes(bytes);
    for (size_t at = 0; at < text.size; at += kLineBytes) {
        mimeEncodeBase64(prStringSlice(text, at, text.size - at < kLineBytes ? text.size - at : kLineBytes), out);
        prTextBufferAppend(out, "\r\n");
    }
}

void prMimeTransferEncodeQuotedPrintable(PrStringView text, PrTextBuffer* out) {
    QuotedPrintableWriter writer = {.out = out, .column = 0};
    for (size_t at = 0; at < text.size; ++at) {
        char c = text.data[at];
        if (c == '\r' && at + 1 < text.size && text.data[at + 1] == '\n')
            continue;
        if (c == '\n') {
            prTextBufferAppend(out, "\r\n");
            writer.column = 0;
            continue;
        }
        uint8_t byte = uint8_t(c);
        // A character starts a line where the line is empty, or where it would not fit and a soft break goes before it.
        bool startsLine = writer.column == 0 || writer.column + 1 > kLineLimit - 1;
        if (byte == '=' || byte > 126 || (byte < 32 && byte != '\t') || (prAsciiIsTabOrSpace(c) && endsLine(text, at)) ||
                (startsLine && (c == '.' || c == 'F'))) {
            char escaped[3] = {'=', kMimeHexDigits[byte >> 4], kMimeHexDigits[byte & 15]};
            putPiece(&writer, PrStringView(escaped, 3));
        } else {
            putPiece(&writer, PrStringView(&c, 1));
        }
    }
}
