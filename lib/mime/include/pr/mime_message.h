// Messages (RFC 5322 and MIME). Reading splits a message into its header fields and a tree of parts, and decodes each
// part's body to bytes or to UTF-8 text. Writing builds a message from addresses, text and attachments.
//
// Reading is lenient, because real mail often breaks the rules. Lines may end in LF as well as CRLF, and a multipart
// body that lacks its closing delimiter ends where the message ends. Reading never fails.
//
// rfc5322 - https://www.rfc-editor.org/rfc/rfc5322
// rfc2045 - https://www.rfc-editor.org/rfc/rfc2045
// rfc2046 - https://www.rfc-editor.org/rfc/rfc2046
// rfc2183 - https://www.rfc-editor.org/rfc/rfc2183

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/date_time.h"
#include "pr/mime_header.h"
#include "pr/mime_transfer.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Reading

// A parsed message.
typedef struct PrMimeMessage PrMimeMessage;

// The index that stands for no part.
PR_CONSTANT uint32_t kPrMimePartNone = 0xffffffffu;

// A header field. `name` is spelled as in the message. `value` is the text after the colon, without leading whitespace
// or the final line break. Folded lines in the value are left as they are.
typedef struct PrMimeField {
    PrStringView name;
    PrStringView value;
} PrMimeField;

// How a part asks to be presented (RFC 2183 section 2).
enum {
    PrMimeDisposition_None,         // the part has no Content-Disposition, or one that is neither of the others
    PrMimeDisposition_Inline,
    PrMimeDisposition_Attachment,
};
typedef uint8_t PrMimeDisposition;

// A part of a message. The message itself is the first part. Parts are stored in depth-first order. A part's first
// child is at its index plus one, each following child is at the `end` of the child before it, and the children stop at
// the part's own `end`. The children of a multipart part are its body parts. A message/rfc822 or message/global part
// has one child: the enclosed message, whose fields are that message's own.
//
// The views point into the message's bytes or into text that the message keeps. They remain valid until the message is
// destroyed.
typedef struct PrMimePart {
    const PrMimeField* PR_NULLABLE fields;
    uint32_t fieldCount;
    uint32_t parent;                    // the index of the enclosing part, or kPrMimePartNone for the message
    uint32_t end;                       // the index just past the part's last descendant
    PrMimeDisposition disposition;
    PrMimeTransferEncoding encoding;    // from Content-Transfer-Encoding

    // The media type from Content-Type in ASCII lowercase, such as "text/plain". If the field is missing or invalid,
    // the type is the default: text/plain, or message/rfc822 for a body part of multipart/digest (RFC 2046 section
    // 5.1.5).
    PrStringView type;
    PrStringView charset;               // the charset parameter of Content-Type, or the null view if there is none
    PrStringView filename;              // UTF-8, from Content-Disposition or else Content-Type's name, or null
    PrStringView contentId;             // from Content-ID without angle brackets, or the null view if there is none

    // The part's body, still in its transfer encoding. A multipart part's body includes the bodies of its children.
    PrStringView body;
} PrMimePart;

// Parses the message in `bytes`, which must remain valid while the message is in use. If a message/rfc822 part is
// encoded in base64 or quoted-printable, it is decoded first and the enclosed message is parsed from the decoded text,
// which the message keeps. A body part whose first line is not a header field has no header, and its body starts there.
// Parts nest at most 64 deep. A part nested deeper is treated as a leaf. A message has at most 4096 parts: the bytes
// past the part that reaches the limit belong to no part of their own, only to the bodies of the multipart parts that
// enclose them.
PrMimeMessage* prMimeMessageCreate(PrStringView bytes);

// Frees the message and its parts.
void prMimeMessageDestroy(PrMimeMessage* PR_NULLABLE message);

// Returns the number of parts in the message, which is at least one.
uint32_t prMimeMessagePartCount(const PrMimeMessage* message);

// Returns the parts of the message in depth-first order. They remain valid until the message is destroyed.
const PrMimePart* prMimeMessageParts(const PrMimeMessage* message);

// Returns the index of the part that holds the message's text in `type`, such as "text/plain" or "text/html", or
// kPrMimePartNone if there is none. It is the first part of that type, in depth-first order, that is not an attachment
// and is not inside an enclosed message.
uint32_t prMimeMessageFindText(const PrMimeMessage* message, PrStringView type);

// Returns the value of the part's first field named `name`, matched without regard to ASCII case, or the null view if
// there is no such field.
PrStringView prMimePartField(const PrMimePart* part, PrStringView name);

// Appends the part's body, decoded from its transfer encoding, to `out`.
void prMimePartDecode(const PrMimePart* part, PrTextBuffer* out);

// Appends the part's body to `out` as UTF-8 text, decoded from its transfer encoding and then from its charset. If the
// part has no charset, or one that the Encoding Standard does not define, its text is read as UTF-8.
void prMimePartText(const PrMimePart* part, PrTextBuffer* out);

// Appends to `out` the part's filename as a name for a file that the user saves, which its sender chose and so is not
// taken as it is (RFC 2183 section 2.3): its last path component, without the characters that are not shown or that
// change how the rest shows, so that the name shows what the file is: controls, format characters such as the
// bidirectional overrides, and line and paragraph separators. Path and drive separators become "_", and dots and white
// space that would begin or end the name go, so that the file is neither hidden nor named apart from what it shows.
// Appends nothing if no name is left, or the part has none.
void prMimePartSafeFilename(const PrMimePart* part, PrTextBuffer* out);

// ---------------------------------------------------------------------------------------------------------------------
// Writing

// A file attached to a message.
typedef struct PrMimeAttachment {
    PrStringView filename;  // UTF-8
    PrStringView type;      // the media type, such as "image/png", or an empty view for application/octet-stream
    PrByteView bytes;
} PrMimeAttachment;

// The value of an address field: its mailboxes, or text that is not mailboxes yet, as a draft's user typed it, which is
// written in their place as unstructured text (prMimeHeaderEncodeText), so that the draft keeps it. A field with
// neither is not written.
typedef struct PrMimeAddressField {
    const PrMimeAddress* PR_NULLABLE addresses;
    uint32_t count;
    PrStringView text;
} PrMimeAddressField;

// The contents of a message to write. The text and the strings are UTF-8. A message to send has no Bcc field, since the
// sender gives its Bcc recipients only to the SMTP server; a draft that is saved keeps them in one.
typedef struct PrMimeMessageDesc {
    PrMimeAddress from;
    PrMimeAddressField to;
    PrMimeAddressField cc;
    PrMimeAddressField bcc;
    PrStringView subject;
    PrDateTime date;
    PrStringView messageId;                     // without angle brackets

    // The identifier of the message replied to, or an empty view, and the identifiers of earlier messages in the
    // thread, oldest first. An identifier longer than 900 characters, which no line could hold, is left out.
    PrStringView inReplyTo;
    const PrStringView* PR_NULLABLE references;
    uint32_t referenceCount;

    PrStringView text;                      // the body, with lines that end in LF or CRLF
    const PrMimeAttachment* PR_NULLABLE attachments;
    uint32_t attachmentCount;
} PrMimeMessageDesc;

// Writes the message that `desc` describes and appends it to `out`, with lines that end in CRLF. The text becomes a
// UTF-8 text/plain part, in quoted-printable unless it is all ASCII in short lines. A message with attachments is
// multipart/mixed: the text comes first, then each attachment in base64. The same `desc` writes the same bytes. Message
// ids, addresses and attachment types are written without their control characters, and ids and addresses without angle
// brackets, so that a value taken from received mail cannot end its field.
void prMimeMessageWrite(const PrMimeMessageDesc* desc, PrTextBuffer* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
