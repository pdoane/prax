// Messages (RFC 5322 and MIME): parsing a message into its header fields and its tree of parts, and writing messages.

#include "pr/mime_message.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/digest_sha256.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/unicode.h"
#include "pr/utf8.h"

#include "mime/src/mime_text.h"

namespace pr_impl {

// A message parsed from its bytes. Each part's header fields are a range of `fields`; while parsing, `fieldStarts`
// holds the start of each range. Its views point into the message's bytes or into the arena.
struct MimeMessage {
    Arena arena;
    RawArray<PrMimeField> fields;
    RawArray<PrMimePart> parts;
    RawArray<uint32_t> fieldStarts;
    uint64_t decodable;             // the bytes of enclosed messages that may still be decoded to be read
};

namespace {

// The maximum nesting depth of parts. A part nested deeper is read as a leaf.
constexpr uint32_t kMaxDepth = 64;

// The most parts that a message is read as. A multipart body whose parts would pass it keeps the rest of its body in
// its last part, so that a body of nothing but delimiters costs no more than its parts' size.
constexpr uint32_t kMaxParts = 4096;

// How many times the message's size the enclosed messages in base64 or quoted-printable may take, decoded, in all. Each
// is decoded to a copy to be read, and quoted-printable need not shrink, so a chain of them nested in each other would
// otherwise copy the message once for each level. An enclosed message is decoded only if the most that it can decode to
// fits: its own size for base64, and twice that for quoted-printable, whose line breaks may grow from LF to CRLF.
constexpr uint64_t kDecodableRatio = 4;

// The line length that the writer keeps to where possible (RFC 5322 section 2.1.1).
constexpr uint32_t kLineLimit = 78;

// The longest message identifier that is written. An identifier cannot be folded, so a longer one, as a message replied
// to may have, would make a line longer than RFC 5322 allows (section 2.1.1), and is left out.
constexpr size_t kMaxIdChars = 900;

// The longest line of text that is written without encoding (RFC 2045 section 6.7).
constexpr size_t kPlainLineLimit = 76;

bool isMessageType(PrStringView type) {
    return type == "message/rfc822" || type == "message/global";
}

// Returns the end of the line that starts at `at`: the index of its LF, or the end of `text`.
size_t lineEnd(PrStringView text, size_t at) {
    while (at < text.size && text.data[at] != '\n')
        ++at;
    return at;
}

// Reads the header fields at the start of `text` into the message, and returns the index where the body starts. A line
// that is neither a field nor a continuation line, such as an mbox "From " line, is skipped, unless it is the first
// line of a body part (`bodyPart`), which then has no header: its body starts there, as when a mailer leaves out the
// blank line after a delimiter (RFC 2046 section 5.1.1).
size_t readFields(MimeMessage* message, PrStringView text, bool bodyPart) {
    bool open = false;      // the last line was a field, so continuation lines extend it
    size_t valueStart = 0;
    for (size_t at = 0; at < text.size;) {
        size_t end = lineEnd(text, at);
        size_t contentEnd = end > at && text.data[end - 1] == '\r' ? end - 1 : end;
        size_t next = end < text.size ? end + 1 : end;
        if (contentEnd == at)
            return next;
        if (prAsciiIsTabOrSpace(text.data[at])) {
            if (open)
                message->fields.last().value = prStringSlice(text, valueStart, contentEnd - valueStart);
        } else {
            size_t colon = at;
            while (colon < contentEnd && text.data[colon] != ':')
                ++colon;
            PrStringView name = prStringTrimEnd(prStringSlice(text, at, colon - at));
            open = colon < contentEnd && name.size != 0 && prStringFindByte(name, ' ') == name.size;
            if (!open && bodyPart && at == 0)
                return 0;
            if (open) {
                valueStart = colon + 1;
                while (valueStart < contentEnd && prAsciiIsTabOrSpace(text.data[valueStart]))
                    ++valueStart;
                message->fields.push(PrMimeField{
                    .name = name,
                    .value = prStringSlice(text, valueStart, contentEnd - valueStart),
                });
            }
        }
        at = next;
    }
    return text.size;
}

PrStringView fieldOf(const MimeMessage* message, uint32_t start, PrStringView name) {
    for (uint32_t i = start; i < message->fields.count; ++i) {
        if (prAsciiEqualsFold(message->fields.data[i].name, name))
            return message->fields.data[i].value;
    }
    return {};
}

// Returns true if a delimiter line for `boundary` starts at `at`, which is the start of a line. A delimiter line is
// "--" and the boundary, followed by the end of the line, whitespace, or "--" for the closing delimiter, in which case
// it sets `*closing`.
bool isDelimiter(PrStringView text, size_t at, PrStringView boundary, bool* closing) {
    if (at + 2 + boundary.size > text.size || text.data[at] != '-' || text.data[at + 1] != '-' ||
            !prMemEquals(text.data + at + 2, boundary.data, boundary.size))
        return false;
    size_t after = at + 2 + boundary.size;
    *closing = after + 1 < text.size && text.data[after] == '-' && text.data[after + 1] == '-';
    return *closing || after == text.size || prAsciiIsSpace(text.data[after]);
}

// The header parameters that parsing a part uses.
struct PartFields {
    PrStringView boundary;
    PrStringView typeName;
};

// Reads the part's Content-Type, Content-Transfer-Encoding, Content-Disposition and Content-ID fields.
PartFields readPartFields(MimeMessage* message, uint32_t fieldStart, PrMimePart* part) {
    Arena* arena = &message->arena;
    PartFields fields = {};
    part->encoding = prMimeTransferEncodingFromName(fieldOf(message, fieldStart, "content-transfer-encoding"));
    PrStringView contentType = fieldOf(message, fieldStart, "content-type");
    if (!contentType.isNull()) {
        PrMimeParameterList* parameters = prMimeParameterListCreate(contentType);
        PrStringView type = prMimeParameterListValue(parameters);
        if (mimeIsMediaType(type))
            part->type = mimeKeep(arena, type);
        part->charset = mimeKeep(arena, prMimeParameterListFind(parameters, "charset"));
        fields.boundary = mimeKeep(arena, prMimeParameterListFind(parameters, "boundary"));
        fields.typeName = mimeKeep(arena, prMimeParameterListFind(parameters, "name"));
        prMimeParameterListDestroy(parameters);
    }
    PrStringView disposition = fieldOf(message, fieldStart, "content-disposition");
    if (!disposition.isNull()) {
        PrMimeParameterList* parameters = prMimeParameterListCreate(disposition);
        PrStringView kind = prMimeParameterListValue(parameters);
        if (kind == "inline")
            part->disposition = PrMimeDisposition_Inline;
        else if (kind == "attachment")
            part->disposition = PrMimeDisposition_Attachment;
        part->filename = mimeKeep(arena, prMimeParameterListFind(parameters, "filename"));
        prMimeParameterListDestroy(parameters);
    }
    if (part->filename.size == 0 && fields.typeName.size != 0)
        part->filename = fields.typeName;
    PrStringView contentId = fieldOf(message, fieldStart, "content-id");
    if (!contentId.isNull()) {
        PrStringView rest = contentId;
        PrStringView id = {};
        part->contentId = prMimeHeaderNextMessageId(&rest, &id) ? id : prStringTrim(contentId);
    }
    return fields;
}

void readPart(MimeMessage* message, PrStringView text, uint32_t parent, PrStringView defaultType, uint32_t depth, bool bodyPart);

// Reads the body parts of a multipart body, between its delimiters (RFC 2046 section 5.1.1). The preamble and epilogue
// are not parts. If the closing delimiter is missing, the last part ends at the end of the text.
void readMultipart(MimeMessage* message, PrStringView body, PrStringView boundary, uint32_t parent,
        PrStringView childType, uint32_t depth) {
    bool open = false;      // a delimiter has started a part
    size_t partStart = 0;
    for (size_t at = 0; at < body.size;) {
        size_t end = lineEnd(body, at);
        bool closing = false;
        if (isDelimiter(body, at, boundary, &closing)) {
            // Past the most parts, the rest of the body belongs to the part that is open.
            if (open && message->parts.count + 1 >= kMaxParts)
                break;
            if (open) {
                // The line break before the delimiter belongs to the delimiter.
                size_t partEnd = at;
                if (partEnd > partStart && body.data[partEnd - 1] == '\n')
                    --partEnd;
                if (partEnd > partStart && body.data[partEnd - 1] == '\r')
                    --partEnd;
                readPart(message, prStringSlice(body, partStart, partEnd - partStart), parent, childType, depth + 1, true);
            }
            if (closing)
                return;
            open = true;
            partStart = end < body.size ? end + 1 : body.size;
        }
        at = end + 1;
    }
    if (open)
        readPart(message, prStringFrom(body, partStart), parent, childType, depth + 1, true);
}

// Reads the part in `text`, a body part of a multipart if `bodyPart` is set, and otherwise a message.
void readPart(MimeMessage* message, PrStringView text, uint32_t parent, PrStringView defaultType, uint32_t depth,
        bool bodyPart) {
    // Past the most parts, a part is not read: its bytes stay in its parent's body.
    if (message->parts.count >= kMaxParts)
        return;
    uint32_t index = message->parts.count;
    uint32_t fieldStart = message->fields.count;
    message->fieldStarts.push(fieldStart);
    message->parts.push(PrMimePart{});
    size_t bodyStart = readFields(message, text, bodyPart);
    PrMimePart part = {};
    part.parent = parent;
    part.type = defaultType;
    part.body = prStringFrom(text, bodyStart);
    PartFields fields = readPartFields(message, fieldStart, &part);
    message->parts.data[index] = part;

    // A part that takes the last place is a leaf, however it would nest.
    bool room = message->parts.count < kMaxParts;
    if (room && depth < kMaxDepth && prStringStartsWith(part.type, "multipart/") && fields.boundary.size != 0) {
        PrStringView childType = part.type == "multipart/digest" ? PrStringView("message/rfc822") : "text/plain";
        readMultipart(message, part.body, fields.boundary, index, childType, depth);
    } else if (room && depth < kMaxDepth && isMessageType(part.type)) {
        PrStringView inner = part.body;
        bool encoded =
            part.encoding == PrMimeTransferEncoding_Base64 || part.encoding == PrMimeTransferEncoding_QuotedPrintable;
        // An enclosed message past the budget stays a leaf, whose bytes the part still has.
        uint64_t most = part.body.size;
        if (part.encoding == PrMimeTransferEncoding_QuotedPrintable)
            most *= 2;
        bool decodable = !encoded || most <= message->decodable;
        if (encoded && decodable) {
            PrTextBuffer decoded = {};
            prMimeTransferDecode(part.encoding, part.body, &decoded);
            inner = mimeKeep(&message->arena, prTextBufferView(&decoded));
            message->decodable -= inner.size < message->decodable ? inner.size : message->decodable;
            prTextBufferReset(&decoded);
        }
        if (decodable)
            readPart(message, inner, index, "text/plain", depth + 1, false);
    }
    message->parts.data[index].end = message->parts.count;
}

void readMessage(MimeMessage* message, PrStringView bytes) {
    message->decodable = uint64_t(bytes.size) * kDecodableRatio;
    readPart(message, bytes, kPrMimePartNone, "text/plain", 0, false);
    for (uint32_t i = 0; i < message->parts.count; ++i) {
        PrMimePart& part = message->parts.data[i];
        uint32_t start = message->fieldStarts.data[i];
        uint32_t end = i + 1 < message->parts.count ? message->fieldStarts.data[i + 1] : message->fields.count;
        part.fields = end > start ? message->fields.data + start : nullptr;
        part.fieldCount = end - start;
    }
    message->fieldStarts.reset();
}

// ---------------------------------------------------------------------------------------------------------------------
// Writing

// Adds `bytes` to `sha` after their length, so that no two sequences of strings hash alike by running together.
void hashString(PrDigestSha256* sha, PrByteView bytes) {
    uint8_t size[8];
    for (uint32_t i = 0; i < 8; ++i)
        size[i] = uint8_t(uint64_t(bytes.size) >> (8 * i));
    prDigestSha256Update(sha, PrByteView{size, sizeof(size)});
    prDigestSha256Update(sha, bytes);
}

// Appends the boundary of the parts of `desc`: "=_" and 24 letters and digits from a hash of the parts, so that the
// same message writes the same bytes. "=_" never occurs in base64 or quoted-printable, so no encoded part can contain
// it, and text written as it is holds it only if it holds its own hash. The hash covers the parts alone, which the
// message shows: a hash of the header would tell of the Bcc recipients that a sent message leaves out.
void appendBoundary(const PrMimeMessageDesc* desc, PrTextBuffer* out) {
    constexpr char kAlphabet[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    PrDigestSha256 sha;
    prDigestSha256Begin(&sha);
    hashString(&sha, prStringBytes(desc->text));
    for (uint32_t i = 0; i < desc->attachmentCount; ++i) {
        hashString(&sha, prStringBytes(desc->attachments[i].filename));
        hashString(&sha, prStringBytes(desc->attachments[i].type));
        hashString(&sha, desc->attachments[i].bytes);
    }
    uint8_t hash[kPrDigestSha256Bytes];
    prDigestSha256End(&sha, hash);
    prTextBufferAppend(out, "=_");
    for (uint32_t i = 0; i < 24; ++i)
        prTextBufferAppendChar(out, kAlphabet[hash[i] % 62]);
}

// Returns true if `text` can be written unencoded as 7bit: short lines of printable ASCII and tabs, with no trailing
// whitespace and no CR outside a CRLF, none of which starts with "." or "From ", which transports and mailboxes are
// known to alter (RFC 2049 section 3).
bool isPlainText(PrStringView text) {
    size_t column = 0;
    for (size_t at = 0; at < text.size; ++at) {
        char c = text.data[at];
        if (column == 0 && (c == '.' || prStringStartsWith(prStringFrom(text, at), "From ")))
            return false;
        if (c == '\n' || c == '\r') {
            if (at > 0 && prAsciiIsTabOrSpace(text.data[at - 1]))
                return false;
            if (c == '\r' && (at + 1 >= text.size || text.data[at + 1] != '\n'))
                return false;
            column = 0;
            continue;
        }
        if ((uint8_t(c) < ' ' && c != '\t') || uint8_t(c) > 126 || ++column > kPlainLineLimit)
            return false;
    }
    return text.size == 0 || !prAsciiIsTabOrSpace(text.data[text.size - 1]);
}

// Appends `text`, converting each line break (LF or CRLF) to CRLF.
void appendLines(PrStringView text, PrTextBuffer* out) {
    for (size_t at = 0; at < text.size; ++at) {
        char c = text.data[at];
        if (c == '\r' && at + 1 < text.size && text.data[at + 1] == '\n')
            continue;
        if (c == '\n')
            prTextBufferAppend(out, "\r\n");
        else
            prTextBufferAppendChar(out, c);
    }
}

// Appends the text part's header fields and body. The body ends with a line break.
void appendTextPart(PrStringView text, PrTextBuffer* out) {
    prTextBufferAppend(out, "Content-Type: text/plain; charset=utf-8\r\n");
    if (isPlainText(text)) {
        prTextBufferAppend(out, "Content-Transfer-Encoding: 7bit\r\n\r\n");
        appendLines(text, out);
    } else {
        prTextBufferAppend(out, "Content-Transfer-Encoding: quoted-printable\r\n\r\n");
        prMimeTransferEncodeQuotedPrintable(text, out);
    }
    if (text.size == 0 || text.data[text.size - 1] != '\n')
        prTextBufferAppend(out, "\r\n");
}

void appendAddressField(PrStringView name, const PrMimeAddressField& field, PrTextBuffer* out) {
    if (field.count == 0 && field.text.size == 0)
        return;
    prTextBufferAppend(out, name);
    prTextBufferAppend(out, ": ");
    if (field.text.size != 0)
        prMimeHeaderEncodeText(field.text, uint32_t(name.size + 2), out);
    else
        prMimeHeaderEncodeAddresses(field.addresses, field.count, uint32_t(name.size + 2), out);
    prTextBufferAppend(out, "\r\n");
}

void appendIdField(PrStringView name, PrStringView id, PrTextBuffer* out) {
    if (id.size > kMaxIdChars)
        return;
    prTextBufferAppend(out, name);
    prTextBufferAppend(out, ": <");
    mimeAppendToken(id, "<>", out);
    prTextBufferAppend(out, ">\r\n");
}

// Appends the References field, with the identifiers on one line if they fit, and otherwise one per line.
void appendReferences(const PrStringView* references, uint32_t count, PrTextBuffer* out) {
    // The field holds at least one identifier (RFC 5322 section 3.6.4), so without one that a line holds there is none.
    bool any = false;
    for (uint32_t i = 0; i < count; ++i)
        any = any || references[i].size <= kMaxIdChars;
    if (!any)
        return;
    prTextBufferAppend(out, "References:");
    uint32_t column = 11;
    bool written = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (references[i].size > kMaxIdChars)
            continue;
        uint32_t width = uint32_t(references[i].size + 3);
        if (written && column + width > kLineLimit) {
            prTextBufferAppend(out, "\r\n");
            column = 0;
        }
        written = true;
        prTextBufferAppend(out, " <");
        mimeAppendToken(references[i], "<>", out);
        prTextBufferAppendChar(out, '>');
        column += width;
    }
    prTextBufferAppend(out, "\r\n");
}

void appendAttachment(const PrMimeAttachment& attachment, PrStringView boundary, PrTextBuffer* out) {
    prTextBufferAppend(out, "--");
    prTextBufferAppend(out, boundary);
    prTextBufferAppend(out, "\r\nContent-Type: ");
    // A type that is not one, as a message being forwarded may have, would corrupt the field's parameters.
    prTextBufferAppend(out, mimeIsMediaType(attachment.type) ? attachment.type : PrStringView("application/octet-stream"));
    prMimeHeaderEncodeParameter("name", attachment.filename, out);
    prTextBufferAppend(out, "\r\nContent-Disposition: attachment");
    prMimeHeaderEncodeParameter("filename", attachment.filename, out);
    prTextBufferAppend(out, "\r\nContent-Transfer-Encoding: base64\r\n\r\n");
    prMimeTransferEncodeBase64(attachment.bytes, out);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrMimeMessage : MimeMessage {};

// ---------------------------------------------------------------------------------------------------------------------
// Reading

PrMimeMessage* prMimeMessageCreate(PrStringView bytes) {
    PrMimeMessage* message = allocZeroed<PrMimeMessage>();
    readMessage(message, bytes);
    return message;
}

void prMimeMessageDestroy(PrMimeMessage* PR_NULLABLE message) {
    if (message == nullptr)
        return;
    message->fields.reset();
    message->parts.reset();
    message->fieldStarts.reset();
    message->arena.reset();
    prMemoryFree(message);
}

uint32_t prMimeMessagePartCount(const PrMimeMessage* message) {
    return message->parts.count;
}

const PrMimePart* prMimeMessageParts(const PrMimeMessage* message) {
    return message->parts.data;
}

uint32_t prMimeMessageFindText(const PrMimeMessage* message, PrStringView type) {
    for (uint32_t i = 0; i < message->parts.count;) {
        const PrMimePart& part = message->parts.data[i];
        if (isMessageType(part.type)) {
            i = part.end;
            continue;
        }
        if (prAsciiEqualsFold(part.type, type) && part.disposition != PrMimeDisposition_Attachment)
            return i;
        ++i;
    }
    return kPrMimePartNone;
}

PrStringView prMimePartField(const PrMimePart* part, PrStringView name) {
    for (uint32_t i = 0; i < part->fieldCount; ++i) {
        if (prAsciiEqualsFold(part->fields[i].name, name))
            return part->fields[i].value;
    }
    return {};
}

void prMimePartDecode(const PrMimePart* part, PrTextBuffer* out) {
    prMimeTransferDecode(part->encoding, part->body, out);
}

void prMimePartText(const PrMimePart* part, PrTextBuffer* out) {
    PrTextBuffer bytes = {};
    prMimeTransferDecode(part->encoding, part->body, &bytes);
    mimeDecodeCharset(part->charset, prTextBufferView(&bytes), out);
    prTextBufferReset(&bytes);
}

void prMimePartSafeFilename(const PrMimePart* part, PrTextBuffer* out) {
    PrStringView name = part->filename;
    // The last path component, of either separator.
    for (size_t i = name.size; i-- > 0;) {
        if (name.data[i] == '/' || name.data[i] == '\\') {
            name = prStringFrom(name, i + 1);
            break;
        }
    }
    PrTextBuffer kept = {};
    uint32_t codePoint = 0;
    for (size_t at = 0, size = 0; (size = prUtf8Decode(name, at, &codePoint)) != 0; at += size) {
        switch (prUnicodeGeneralCategory(codePoint)) {
            case PrUnicodeGeneralCategory_Control:
            case PrUnicodeGeneralCategory_Format:
            case PrUnicodeGeneralCategory_LineSeparator:
            case PrUnicodeGeneralCategory_ParagraphSeparator:
            case PrUnicodeGeneralCategory_Surrogate:
                continue;
            default:
                break;
        }
        prTextBufferAppendCodePoint(&kept, codePoint == ':' ? uint32_t('_') : codePoint);
    }
    // Dots and white space that would begin or end it.
    PrStringView text = prTextBufferView(&kept);
    auto trimmed = [](char c) { return c == '.' || prAsciiIsSpace(c); };
    size_t first = 0;
    while (first < text.size && trimmed(text.data[first]))
        ++first;
    size_t end = text.size;
    while (end > first && trimmed(text.data[end - 1]))
        --end;
    prTextBufferAppend(out, prStringSlice(text, first, end - first));
    prTextBufferReset(&kept);
}

// ---------------------------------------------------------------------------------------------------------------------
// Writing

void prMimeMessageWrite(const PrMimeMessageDesc* desc, PrTextBuffer* out) {
    prTextBufferAppend(out, "Date: ");
    prDateTimeFormat(desc->date, PrDateTimeFormat_Rfc5322, out);
    prTextBufferAppend(out, "\r\n");
    appendAddressField("From", PrMimeAddressField{.addresses = &desc->from, .count = 1}, out);
    appendAddressField("To", desc->to, out);
    appendAddressField("Cc", desc->cc, out);
    appendAddressField("Bcc", desc->bcc, out);
    prTextBufferAppend(out, "Subject: ");
    prMimeHeaderEncodeText(desc->subject, 9, out);
    prTextBufferAppend(out, "\r\n");
    appendIdField("Message-ID", desc->messageId, out);
    if (desc->inReplyTo.size != 0)
        appendIdField("In-Reply-To", desc->inReplyTo, out);
    if (desc->referenceCount != 0)
        appendReferences(desc->references, desc->referenceCount, out);
    prTextBufferAppend(out, "MIME-Version: 1.0\r\n");

    if (desc->attachmentCount == 0) {
        appendTextPart(desc->text, out);
        return;
    }
    PrTextBuffer boundary = {};
    appendBoundary(desc, &boundary);
    prTextBufferAppend(out, "Content-Type: multipart/mixed; boundary=\"");
    prTextBufferAppend(out, prTextBufferView(&boundary));
    prTextBufferAppend(out, "\"\r\n\r\n--");
    prTextBufferAppend(out, prTextBufferView(&boundary));
    prTextBufferAppend(out, "\r\n");
    appendTextPart(desc->text, out);
    // The line break before a delimiter belongs to the delimiter (RFC 2046 section 5.1.1).
    prTextBufferAppend(out, "\r\n");
    for (uint32_t i = 0; i < desc->attachmentCount; ++i)
        appendAttachment(desc->attachments[i], prTextBufferView(&boundary), out);
    prTextBufferAppend(out, "--");
    prTextBufferAppend(out, prTextBufferView(&boundary));
    prTextBufferAppend(out, "--\r\n");
    prTextBufferReset(&boundary);
}
