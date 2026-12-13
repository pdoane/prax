// Encodings shared by MIME's readers and writers: base64 and hexadecimal digits, charset decoding, unstructured text
// and its encoded words (RFC 2047), and copying text into an arena.

#pragma once

#include "pr/arena.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The hexadecimal digits that the writers use, in uppercase (RFC 2045 section 6.7).
constexpr char kMimeHexDigits[] = "0123456789ABCDEF";

// The longest line that holds an encoded word (RFC 2047 section 2).
constexpr uint32_t kMimeEncodedWordLineLimit = 76;

// The room that the smallest encoded word that mimeEncodeWords writes takes: its delimiters, and base64 for any one
// code point.
constexpr uint32_t kMimeSmallestEncodedWord = 20;

// Returns true if `c` is white space that a header field folds at: a space or a tab, or the CR or LF of a fold.
PR_CONSTEXPR bool mimeIsFoldSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// Returns true if `c` is one of RFC 2045's token characters: printable ASCII except space and tspecials (RFC 2045
// section 5.1).
bool mimeIsTokenChar(char c);

// Returns true if `type` is a media type, `token "/" token` (RFC 2045 section 5.1).
bool mimeIsMediaType(PrStringView type);

// Returns the value of hexadecimal digit `c`, in either case, or -1 if `c` is not a hexadecimal digit.
int mimeHexValue(char c);

// Decodes the base64 `text` and appends the bytes to `out`, skipping characters outside the alphabet. Padding ends a
// group of four characters, and decoding goes on after it, as for a body that a mailer joined from chunks that it
// padded each.
void mimeDecodeBase64(PrStringView text, PrTextBuffer* out);

// Appends `bytes` encoded as base64, with padding and without line breaks, to `out`.
void mimeEncodeBase64(PrStringView bytes, PrTextBuffer* out);

// Decodes `bytes` from the charset named by `label` and appends them to `out` as UTF-8. A label that the Encoding
// Standard does not recognize, or whose decoder the build lacks, is treated as UTF-8. Invalid bytes become U+FFFD.
void mimeDecodeCharset(PrStringView label, PrStringView bytes, PrTextBuffer* out);

// Decodes the unstructured text `value` and appends it to `out` as UTF-8, as prMimeHeaderDecodeText does.
void mimeDecodeText(PrStringView value, PrTextBuffer* out);

// Appends the UTF-8 `text` to `out` as base64 encoded words (RFC 2047 section 4.1), each holding whole code points, the
// first at `column` of its line, and returns the column after the last. Each word fits its line within
// kMimeEncodedWordLineLimit: the first takes the room that its line has, after a fold if the line has less than
// kMimeSmallestEncodedWord, and each word after it goes on a line of its own, after a fold and a space.
uint32_t mimeEncodeWords(PrStringView text, uint32_t column, PrTextBuffer* out);

// Appends `text`, a value that a writer copies into a header field as it is, such as an address or a message id, to
// `out` without its control characters and without the bytes of `excluded`, so that no value can end its field, start
// another, or close the brackets around it. Values from received mail reach the writer.
void mimeAppendToken(PrStringView text, PrStringView excluded, PrTextBuffer* out);

// Returns a copy of `text` in `arena`. A null view stays null, and an empty view becomes the empty literal.
PrStringView mimeKeep(Arena* arena, PrStringView text);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
