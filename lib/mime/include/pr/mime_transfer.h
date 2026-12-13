// Content transfer encodings (RFC 2045 section 6): decoding and encoding the forms that carry a MIME part's bytes as
// lines of text.
//
// Decoding is lenient, because real-world mail often breaks the rules: input that is invalid for the encoding is
// skipped or kept as it is, and decoding never fails.
//
// RFC 2045 - https://www.rfc-editor.org/rfc/rfc2045

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The content transfer encodings. The identity encodings (7bit, 8bit and binary) carry the bytes unchanged, and so does
// an unrecognized encoding.
enum {
    PrMimeTransferEncoding_SevenBit,
    PrMimeTransferEncoding_EightBit,
    PrMimeTransferEncoding_Binary,
    PrMimeTransferEncoding_QuotedPrintable,
    PrMimeTransferEncoding_Base64,
    PrMimeTransferEncoding_Unknown,
};
typedef uint8_t PrMimeTransferEncoding;

// Returns the encoding named by the value of a Content-Transfer-Encoding field, ignoring ASCII case and surrounding
// whitespace and comments. An empty value means 7bit, the default (RFC 2045 section 6.1). An unrecognized name returns
// Unknown.
PrMimeTransferEncoding prMimeTransferEncodingFromName(PrStringView name);

// Returns the name of an encoding as written in a Content-Transfer-Encoding field, or the null view for Unknown.
PrStringView prMimeTransferEncodingName(PrMimeTransferEncoding encoding);

// Decodes `text` from `encoding` and appends the bytes to `out`. Base64 skips characters outside its alphabet, and
// padding ends a group of four characters, after which decoding goes on, as some mailers join chunks that they padded
// each (RFC 2045 section 6.8). Quoted-printable removes soft line breaks and trailing whitespace on each line, writes
// every other line break (LF or CRLF) as CRLF, and decodes each `=` followed by two hexadecimal digits of either case;
// an `=` not followed by two hexadecimal digits is kept (RFC 2045 section 6.7). The identity encodings append `text`
// unchanged.
void prMimeTransferDecode(PrMimeTransferEncoding encoding, PrStringView text, PrTextBuffer* out);

// Appends `bytes` encoded as base64 to `out`, in lines of 76 characters, each ending with CRLF (RFC 2045 section 6.8).
void prMimeTransferEncodeBase64(PrByteView bytes, PrTextBuffer* out);

// Appends `text` encoded as quoted-printable to `out`. Each line break in `text` (LF or CRLF) is written as CRLF, and
// lines longer than 76 characters are split with soft line breaks. The encoder escapes bytes outside printable ASCII,
// `=`, and whitespace at the end of a line. It also escapes a `.` or `F` at the start of a line, so that the text
// survives SMTP dot-stuffing and mbox's escaping of "From " lines (RFC 2045 section 6.7).
void prMimeTransferEncodeQuotedPrintable(PrStringView text, PrTextBuffer* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
