// The syntax of PDF's objects (ISO 32000-2, 7.2 and 7.3): the lexer, which splits bytes into tokens, and the parser,
// which reads values from the tokens into an arena, and the writer, which appends the tokens of values. The file reader
// parses indirect objects with them, and a content stream's operands and operators are tokens of the same lexer.

#pragma once

#include "pr/arena.h"
#include "pr/base.h"
#include "pr/pdf.h"
#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns true if `c` is white space (ISO 32000-2, Table 1).
constexpr bool pdfIsWhitespace(uint8_t c) {
    return c == 0x00 || c == 0x09 || c == 0x0a || c == 0x0c || c == 0x0d || c == 0x20;
}

// Returns true if `c` is a delimiter (ISO 32000-2, Table 2).
constexpr bool pdfIsDelimiter(uint8_t c) {
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '%';
}

// Returns true if `c` is a regular character, which neither white space nor a delimiter is.
constexpr bool pdfIsRegular(uint8_t c) {
    return !pdfIsWhitespace(c) && !pdfIsDelimiter(c);
}

// Returns the value of the hexadecimal digit `c`, or -1 if it is not one.
constexpr int32_t pdfHexDigit(uint8_t c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// The kinds of token.
enum : uint8_t {
    PdfTokenKind_End,               // the end of the bytes
    PdfTokenKind_Integer,
    PdfTokenKind_Real,
    PdfTokenKind_Name,              // the bytes after the solidus, with #xx undecoded
    PdfTokenKind_String,            // the bytes between a literal string's parentheses, with escapes undecoded
    PdfTokenKind_HexString,         // the bytes between a hexadecimal string's angle brackets
    PdfTokenKind_ArrayBegin,
    PdfTokenKind_ArrayEnd,
    PdfTokenKind_DictionaryBegin,
    PdfTokenKind_DictionaryEnd,
    PdfTokenKind_BraceBegin,        // a PostScript calculator function's braces (ISO 32000-2, 7.10.5)
    PdfTokenKind_BraceEnd,
    PdfTokenKind_Keyword,           // a run of regular characters that is not a number, such as obj, R or an operator
    PdfTokenKind_Unexpected,        // a delimiter that begins no token, such as a lone '>' or ')'
};
typedef uint8_t PdfTokenKind;

// One token. Its bytes are the range [start, end) of the lexer's bytes: for a name or a string, the bytes inside its
// delimiters.
struct PdfToken {
    PdfTokenKind kind;
    bool unterminated;              // a string that the bytes end inside
    size_t start;
    size_t end;
    int64_t integer;                // Integer
    double real;                    // Real
};

// Splits bytes into tokens, from `at`.
struct PdfLexer {
    const uint8_t* PR_NULLABLE bytes;
    size_t size;
    size_t at;
};

// Moves past white space and comments.
void pdfLexerSkipWhitespace(PdfLexer& lexer);

// Reads the next token.
PdfToken pdfLexerNext(PdfLexer& lexer);

// Returns true if the token is the keyword `keyword`.
bool pdfTokenIs(const PdfLexer& lexer, const PdfToken& token, PrStringView keyword);

// Decode the bytes of a token into `out`, appending: a literal string's escapes (ISO 32000-2, 7.3.4.2), a hexadecimal
// string's digits, of which an odd last digit is followed by 0 (7.3.4.3), and a name's #xx (7.3.5). Each returns false
// if the bytes break the syntax, and decodes what it can of them.
bool pdfDecodeLiteral(const uint8_t* PR_NULLABLE bytes, size_t size, RawArray<uint8_t>& out);
bool pdfDecodeHex(const uint8_t* PR_NULLABLE bytes, size_t size, RawArray<uint8_t>& out);
bool pdfDecodeName(const uint8_t* PR_NULLABLE bytes, size_t size, RawArray<uint8_t>& out);

// The offset that is in no bytes.
constexpr size_t kPdfNowhere = ~size_t(0);

// The deepest that arrays and dictionaries nest. A value nested deeper is null.
constexpr uint32_t kPdfMaxDepth = 256;

// Reads values from a lexer's tokens into an arena. A value that breaks the syntax is recovered as far as it parses,
// and the parser records the first offset at which it found the syntax broken.
struct PdfParser {
    PdfLexer lexer;
    Arena* arena;
    RawArray<PrPdfValue> items;     // the items of the arrays that are open, innermost last
    RawArray<PrPdfEntry> entries;   // the entries of the dictionaries that are open, innermost last
    RawArray<uint8_t> bytes;        // a string or name being decoded
    size_t damage;                  // where the syntax first broke, or kPdfNowhere
};

// Readies `parser` to read `size` bytes from `at`, into `arena`, which must outlive the values.
void pdfParserBegin(PdfParser& parser, const uint8_t* PR_NULLABLE bytes, size_t size, size_t at, Arena* arena);

// Frees the parser's scratch storage.
void pdfParserReset(PdfParser& parser);

// Parses the value at the lexer's position into `*out`. Returns false, and leaves the lexer before the token, if the
// next token begins no value: the end of the bytes, a keyword other than true, false and null, or a closing delimiter.
// Two integers followed by R are a reference.
bool pdfParseValue(PdfParser& parser, PrPdfValue* out);

// Parses `number generation obj` at the lexer's position. Returns false, and leaves the lexer where it was, if the
// tokens there are not that.
bool pdfParseObjectHeader(PdfLexer& lexer, uint32_t* number, uint32_t* generation);

// Returns the length of the end-of-line marker at `at`: CR LF, LF or CR. Returns zero if there is none.
size_t pdfEndOfLine(const uint8_t* PR_NULLABLE bytes, size_t size, size_t at);

// Returns the offset of the first occurrence of `text` at or after `from`, or kPdfNowhere.
size_t pdfFind(const uint8_t* PR_NULLABLE bytes, size_t size, size_t from, PrStringView text);

// How the tokens of written values are separated.
enum : uint8_t {
    // A space between each two tokens of an array or a dictionary, as a file's objects are written for a person to
    // read.
    PdfSpacing_Spaced,

    // White space only where two tokens would otherwise read as one, as a content stream's operands are written. The
    // value is also separated from a regular character that the text before it ends with.
    PdfSpacing_Compact,
};
typedef uint8_t PdfSpacing;

// Appends the syntax of `value`, which is not a stream and holds none, as prPdfValueWrite describes.
void pdfWriteValue(const PrPdfValue& value, PdfSpacing spacing, PrTextBuffer* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
