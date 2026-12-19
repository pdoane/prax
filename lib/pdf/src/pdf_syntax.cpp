// The syntax of PDF's objects (ISO 32000-2, 7.2 and 7.3): the lexer, the parser and the writer.

#include "pdf/src/pdf_syntax.h"

#include "pr/assert.h"
#include "pr/float.h"
#include "pr/float_convert.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

namespace pr_impl {

namespace {

// Returns true if the bytes [start, end) are a number (ISO 32000-2, 7.3.3): an optional sign, then digits with at most
// one period among or around them. Sets `*real` if there is a period.
bool isNumber(const uint8_t* bytes, size_t start, size_t end, bool* real) {
    size_t at = start;
    if (at < end && (bytes[at] == '+' || bytes[at] == '-'))
        ++at;
    size_t digits = 0;
    bool period = false;
    for (; at < end; ++at) {
        if (bytes[at] >= '0' && bytes[at] <= '9') {
            ++digits;
        } else if (bytes[at] == '.' && !period) {
            period = true;
        } else {
            return false;
        }
    }
    *real = period;
    return digits != 0;
}

// Returns true if the integer `text`, whose syntax is checked, fits in 64 bits.
bool fitsInteger(PrStringView text) {
    bool negative = text.data[0] == '-';
    size_t at = text.data[0] == '-' || text.data[0] == '+' ? 1 : 0;
    while (at + 1 < text.size && text.data[at] == '0')
        ++at;
    PrStringView digits = prStringFrom(text, at);
    PrStringView largest = negative ? "9223372036854775808" : "9223372036854775807";
    if (digits.size != largest.size)
        return digits.size < largest.size;
    return prStringCompare(digits, largest) <= 0;
}

// Sets the value of the number token [start, end). An integer too large for 64 bits is read as a real.
void readNumber(const uint8_t* bytes, PdfToken& token, bool real) {
    PrStringView text{reinterpret_cast<const char*>(bytes + token.start), token.end - token.start};
    if (!real && fitsInteger(text)) {
        bool parsed = prI64Parse(text.data, text.size, &token.integer, 10);
        PR_ASSERT(parsed);
        (void)parsed;
        token.kind = PdfTokenKind_Integer;
        return;
    }
    token.kind = PdfTokenKind_Real;
    token.real = 0;
    // A leading '+' is not part of the syntax that prF64ParsePrefix reads.
    if (text.size != 0 && text.data[0] == '+')
        text = prStringFrom(text, 1);
    prF64ParsePrefix(text, &token.real);
}

// Adds the parser's damage at `at`, unless it found damage earlier.
void damaged(PdfParser& parser, size_t at) {
    if (parser.damage == kPdfNowhere)
        parser.damage = at;
}

// Returns true if the token closes the object that holds the value being parsed, so that a container left open by
// damage ends before it.
bool endsObject(const PdfLexer& lexer, const PdfToken& token) {
    return pdfTokenIs(lexer, token, "endobj") || pdfTokenIs(lexer, token, "stream") ||
        pdfTokenIs(lexer, token, "endstream") || pdfTokenIs(lexer, token, "obj") || pdfTokenIs(lexer, token, "xref") ||
        pdfTokenIs(lexer, token, "trailer") || pdfTokenIs(lexer, token, "startxref");
}

// Copies the bytes that the parser decoded into the arena.
const uint8_t* keepBytes(PdfParser& parser) {
    return parser.arena->copy(parser.bytes.data, parser.bytes.count);
}

bool parseValue(PdfParser& parser, PrPdfValue* out, uint32_t depth);

// Parses the items of an array whose '[' has been read.
PrPdfValue parseArray(PdfParser& parser, uint32_t depth) {
    uint32_t first = parser.items.count;
    for (;;) {
        size_t before = parser.lexer.at;
        PrPdfValue item;
        if (parseValue(parser, &item, depth + 1)) {
            parser.items.push(item);
            continue;
        }
        PdfToken token = pdfLexerNext(parser.lexer);
        if (token.kind == PdfTokenKind_ArrayEnd)
            break;
        // The end of the bytes, a closing delimiter that is not the array's, or a keyword that ends the object closes
        // the array, and leaves the token for what holds it. Any other token is an item that is no value, which is null
        // in its place, so that the items after it keep their indices.
        damaged(parser, token.start);
        if (token.kind == PdfTokenKind_End || token.kind == PdfTokenKind_DictionaryEnd || endsObject(parser.lexer, token)) {
            parser.lexer.at = before;
            break;
        }
        parser.items.push(prPdfValueNull());
    }
    uint32_t count = parser.items.count - first;
    PrPdfValue value = prPdfValueFromArray(parser.arena->copy(parser.items.data + first, count), count);
    parser.items.count = first;
    return value;
}

// Parses the entries of a dictionary whose '<<' has been read. A key that is given more than once keeps its last value,
// and a key without a value before the dictionary ends has null.
PrPdfValue parseDictionary(PdfParser& parser, uint32_t depth) {
    uint32_t first = parser.entries.count;
    for (;;) {
        size_t before = parser.lexer.at;
        PdfToken token = pdfLexerNext(parser.lexer);
        if (token.kind == PdfTokenKind_DictionaryEnd)
            break;
        if (token.kind == PdfTokenKind_Name) {
            pdfDecodeName(parser.lexer.bytes + token.start, token.end - token.start, parser.bytes);
            PrStringView key{reinterpret_cast<const char*>(keepBytes(parser)), parser.bytes.count};
            parser.bytes.clear();
            PrPdfValue value;
            if (!parseValue(parser, &value, depth + 1)) {
                damaged(parser, parser.lexer.at);
                value = prPdfValueNull();
            }
            uint32_t at = first;
            while (at < parser.entries.count && parser.entries.data[at].key != key)
                ++at;
            if (at < parser.entries.count) {
                damaged(parser, token.start);
                parser.entries.erase(at);
            }
            parser.entries.push(PrPdfEntry{key, value});
            continue;
        }
        damaged(parser, token.start);
        if (token.kind == PdfTokenKind_End || token.kind == PdfTokenKind_ArrayEnd || endsObject(parser.lexer, token)) {
            parser.lexer.at = before;
            break;
        }
        // A value where a key belongs is skipped with what it holds.
        parser.lexer.at = before;
        PrPdfValue skipped;
        if (!parseValue(parser, &skipped, depth + 1))
            pdfLexerNext(parser.lexer);
    }
    uint32_t count = parser.entries.count - first;
    PrPdfValue value = prPdfValueFromEntries(parser.arena->copy(parser.entries.data + first, count), count);
    parser.entries.count = first;
    return value;
}

bool parseValue(PdfParser& parser, PrPdfValue* out, uint32_t depth) {
    PdfLexer& lexer = parser.lexer;
    size_t before = lexer.at;
    PdfToken token = pdfLexerNext(lexer);
    switch (token.kind) {
        case PdfTokenKind_Integer: {
            // Two integers and R are a reference (ISO 32000-2, 7.3.10). One whose numbers no object can have, such as 0
            // 0 R, refers to no object, and is null as a reference to an undefined object is.
            size_t after = lexer.at;
            PdfToken generation = pdfLexerNext(lexer);
            if (generation.kind == PdfTokenKind_Integer) {
                PdfToken r = pdfLexerNext(lexer);
                if (pdfTokenIs(lexer, r, "R")) {
                    if (token.integer <= 0 || token.integer > UINT32_MAX || generation.integer < 0 ||
                            generation.integer > UINT32_MAX) {
                        damaged(parser, token.start);
                        *out = prPdfValueNull();
                        return true;
                    }
                    PrPdfReference reference{uint32_t(token.integer), uint32_t(generation.integer)};
                    *out = prPdfValueFromReference(reference);
                    return true;
                }
            }
            lexer.at = after;
            *out = prPdfValueFromInteger(token.integer);
            return true;
        }
        case PdfTokenKind_Real:
            *out = prPdfValueFromReal(token.real);
            return true;
        case PdfTokenKind_Name: {
            if (!pdfDecodeName(lexer.bytes + token.start, token.end - token.start, parser.bytes))
                damaged(parser, token.start);
            const char* name = reinterpret_cast<const char*>(keepBytes(parser));
            *out = prPdfValueFromName(PrStringView{name, parser.bytes.count});
            parser.bytes.clear();
            return true;
        }
        case PdfTokenKind_String:
        case PdfTokenKind_HexString: {
            bool hex = token.kind == PdfTokenKind_HexString;
            const uint8_t* bytes = lexer.bytes + token.start;
            size_t size = token.end - token.start;
            bool ok = hex ? pdfDecodeHex(bytes, size, parser.bytes) : pdfDecodeLiteral(bytes, size, parser.bytes);
            if (!ok || token.unterminated)
                damaged(parser, token.start);
            *out = prPdfValueFromString(PrByteView{keepBytes(parser), parser.bytes.count});
            out->flags = hex ? PrPdfValueFlag_Hex : 0;
            parser.bytes.clear();
            return true;
        }
        case PdfTokenKind_ArrayBegin:
        case PdfTokenKind_DictionaryBegin: {
            if (depth >= kPdfMaxDepth) {
                // A value nested too deeply is null, and the tokens up to its end are skipped.
                damaged(parser, token.start);
                uint32_t open = 1;
                while (open != 0) {
                    PdfToken next = pdfLexerNext(lexer);
                    if (next.kind == PdfTokenKind_End)
                        break;
                    if (next.kind == PdfTokenKind_ArrayBegin || next.kind == PdfTokenKind_DictionaryBegin)
                        ++open;
                    else if (next.kind == PdfTokenKind_ArrayEnd || next.kind == PdfTokenKind_DictionaryEnd)
                        --open;
                }
                *out = prPdfValueNull();
                return true;
            }
            bool array = token.kind == PdfTokenKind_ArrayBegin;
            *out = array ? parseArray(parser, depth) : parseDictionary(parser, depth);
            return true;
        }
        case PdfTokenKind_Keyword:
            if (pdfTokenIs(lexer, token, "true") || pdfTokenIs(lexer, token, "false")) {
                *out = prPdfValueFromBoolean(lexer.bytes[token.start] == 't');
                return true;
            }
            if (pdfTokenIs(lexer, token, "null")) {
                *out = prPdfValueNull();
                return true;
            }
            break;
        default:
            break;
    }
    lexer.at = before;
    return false;
}

// How the writer treats each byte: whether a name holds it as itself (ISO 32000-2, 7.3.5), which is not so for the
// bytes outside the printable range of ASCII, the delimiters and the number sign, and whether it is regular.
enum : uint8_t {
    ByteClassFlag_Regular = 1u << 0,
    ByteClassFlag_InName = 1u << 1,
};
typedef uint8_t ByteClassFlags;

struct ByteClasses {
    ByteClassFlags flags[256];
};

constexpr ByteClasses makeByteClasses() {
    ByteClasses classes{};
    for (uint32_t c = 0; c < 256; ++c) {
        uint8_t byte = uint8_t(c);
        bool inName = byte >= 0x21 && byte <= 0x7e && byte != '#' && !pdfIsDelimiter(byte);
        classes.flags[c] = ByteClassFlags((pdfIsRegular(byte) ? ByteClassFlag_Regular : 0) |
            (inName ? ByteClassFlag_InName : 0));
    }
    return classes;
}

constexpr ByteClasses kByteClasses = makeByteClasses();

constexpr char kHexDigits[] = "0123456789ABCDEF";

// Returns room for `size` more bytes at the end of `out`, which the caller fills.
char* extend(PrTextBuffer* out, size_t size) {
    uint32_t at = out->size;
    prTextBufferResize(out, at + size);
    return out->data + at;
}

// Appends a name's solidus and its bytes, each that the name does not hold as itself written as #xx.
void appendName(PrTextBuffer* out, PrStringView name) {
    prTextBufferAppendChar(out, '/');
    size_t held = 0;
    while (held < name.size && (kByteClasses.flags[uint8_t(name.data[held])] & ByteClassFlag_InName) != 0)
        ++held;
    prTextBufferAppend(out, prStringHead(name, held));
    for (size_t i = held; i < name.size; ++i) {
        uint8_t c = uint8_t(name.data[i]);
        if ((kByteClasses.flags[c] & ByteClassFlag_InName) != 0) {
            prTextBufferAppendChar(out, char(c));
            continue;
        }
        char* at = extend(out, 3);
        at[0] = '#';
        at[1] = kHexDigits[c >> 4];
        at[2] = kHexDigits[c & 15];
    }
}

// Appends a string in hexadecimal.
void appendHex(PrTextBuffer* out, PrByteView bytes) {
    char* at = extend(out, 2 * bytes.size + 2);
    *at++ = '<';
    for (size_t i = 0; i < bytes.size; ++i) {
        *at++ = kHexDigits[bytes.data[i] >> 4];
        *at++ = kHexDigits[bytes.data[i] & 15];
    }
    *at = '>';
}

// Appends a real as the shortest decimal that reads back as it, with a period, so that it reads back as a real and not
// an integer. PDF's numbers have no exponent (ISO 32000-2, 7.3.3).
void appendReal(PrTextBuffer* out, double value) {
    if (!prF64IsFinite(value) || value == 0) {
        prTextBufferAppend(out, "0.0");
        return;
    }
    if (value < 0) {
        prTextBufferAppendChar(out, '-');
        value = -value;
    }
    PrF64Decimal decimal = prF64ShortestDecimal(value);
    char digits[kPrU64TextMaxBytes];
    size_t count = prU64Format(decimal.digits, digits, 10);
    PrStringView text{digits, count};
    if (decimal.exponent >= 0) {
        prTextBufferAppend(out, text);
        for (int32_t i = 0; i < decimal.exponent; ++i)
            prTextBufferAppendChar(out, '0');
        prTextBufferAppend(out, ".0");
        return;
    }
    size_t fraction = size_t(-int64_t(decimal.exponent));
    if (fraction < count) {
        prTextBufferAppend(out, prStringHead(text, count - fraction));
        prTextBufferAppendChar(out, '.');
        prTextBufferAppend(out, prStringFrom(text, count - fraction));
        return;
    }
    prTextBufferAppend(out, "0.");
    for (size_t i = count; i < fraction; ++i)
        prTextBufferAppendChar(out, '0');
    prTextBufferAppend(out, text);
}

// Appends a string as a literal string. The delimiters and the backslash are escaped, and so is a carriage return,
// which a reader would otherwise read as a line feed (ISO 32000-2, 7.3.4.2).
void appendLiteral(PrTextBuffer* out, PrByteView bytes) {
    prTextBufferAppendChar(out, '(');
    size_t run = 0;             // where the bytes that need no escape start
    for (size_t i = 0; i < bytes.size; ++i) {
        uint8_t c = bytes.data[i];
        if (c != '(' && c != ')' && c != '\\' && c != '\r')
            continue;
        prTextBufferAppend(out, PrStringView{reinterpret_cast<const char*>(bytes.data) + run, i - run});
        if (c == '\r') {
            prTextBufferAppend(out, "\\r");
        } else {
            prTextBufferAppendChar(out, '\\');
            prTextBufferAppendChar(out, char(c));
        }
        run = i + 1;
    }
    prTextBufferAppend(out, PrStringView{reinterpret_cast<const char*>(bytes.data) + run, bytes.size - run});
    prTextBufferAppendChar(out, ')');
}

// Appends the space that compact syntax puts before a token that starts with a regular character, if `out` ends with
// one too.
void separate(PrTextBuffer* out, PdfSpacing spacing) {
    if (spacing == PdfSpacing_Compact && out->size != 0 &&
            (kByteClasses.flags[uint8_t(out->data[out->size - 1])] & ByteClassFlag_Regular) != 0)
        prTextBufferAppendChar(out, ' ');
}

// Appends the space that spaced syntax puts between two tokens of a container.
void space(PrTextBuffer* out, PdfSpacing spacing) {
    if (spacing == PdfSpacing_Spaced)
        prTextBufferAppendChar(out, ' ');
}

} // namespace

void pdfLexerSkipWhitespace(PdfLexer& lexer) {
    while (lexer.at < lexer.size) {
        uint8_t c = lexer.bytes[lexer.at];
        if (pdfIsWhitespace(c)) {
            ++lexer.at;
        } else if (c == '%') {
            // A comment runs to the end of its line (ISO 32000-2, 7.2.4).
            while (lexer.at < lexer.size && lexer.bytes[lexer.at] != '\r' && lexer.bytes[lexer.at] != '\n')
                ++lexer.at;
        } else {
            return;
        }
    }
}

PdfToken pdfLexerNext(PdfLexer& lexer) {
    pdfLexerSkipWhitespace(lexer);
    PdfToken token{};
    token.start = lexer.at;
    token.end = lexer.at;
    if (lexer.at >= lexer.size) {
        token.kind = PdfTokenKind_End;
        return token;
    }
    const uint8_t* bytes = lexer.bytes;
    uint8_t c = bytes[lexer.at++];
    switch (c) {
        case '[':
            token.kind = PdfTokenKind_ArrayBegin;
            break;
        case ']':
            token.kind = PdfTokenKind_ArrayEnd;
            break;
        case '{':
            token.kind = PdfTokenKind_BraceBegin;
            break;
        case '}':
            token.kind = PdfTokenKind_BraceEnd;
            break;
        case '/': {
            token.kind = PdfTokenKind_Name;
            token.start = lexer.at;
            while (lexer.at < lexer.size && pdfIsRegular(bytes[lexer.at]))
                ++lexer.at;
            break;
        }
        case '<':
            if (lexer.at < lexer.size && bytes[lexer.at] == '<') {
                ++lexer.at;
                token.kind = PdfTokenKind_DictionaryBegin;
                break;
            }
            token.kind = PdfTokenKind_HexString;
            token.start = lexer.at;
            while (lexer.at < lexer.size && bytes[lexer.at] != '>')
                ++lexer.at;
            token.end = lexer.at;
            if (lexer.at < lexer.size)
                ++lexer.at;
            else
                token.unterminated = true;
            return token;
        case '>':
            if (lexer.at < lexer.size && bytes[lexer.at] == '>') {
                ++lexer.at;
                token.kind = PdfTokenKind_DictionaryEnd;
            } else {
                token.kind = PdfTokenKind_Unexpected;
            }
            break;
        case '(': {
            // A literal string ends at the parenthesis that balances its first. A backslash escapes the byte after it.
            token.kind = PdfTokenKind_String;
            token.start = lexer.at;
            uint32_t open = 1;
            while (lexer.at < lexer.size) {
                uint8_t b = bytes[lexer.at];
                if (b == '\\') {
                    lexer.at += lexer.at + 1 < lexer.size ? 2 : 1;
                    continue;
                }
                if (b == '(') {
                    ++open;
                } else if (b == ')' && --open == 0) {
                    break;
                }
                ++lexer.at;
            }
            token.end = lexer.at;
            if (lexer.at < lexer.size)
                ++lexer.at;
            else
                token.unterminated = true;
            return token;
        }
        case ')':
            token.kind = PdfTokenKind_Unexpected;
            break;
        default: {
            while (lexer.at < lexer.size && pdfIsRegular(bytes[lexer.at]))
                ++lexer.at;
            token.end = lexer.at;
            bool real = false;
            if (isNumber(bytes, token.start, token.end, &real))
                readNumber(bytes, token, real);
            else
                token.kind = PdfTokenKind_Keyword;
            return token;
        }
    }
    token.end = lexer.at;
    return token;
}

bool pdfTokenIs(const PdfLexer& lexer, const PdfToken& token, PrStringView keyword) {
    return token.kind == PdfTokenKind_Keyword && token.end - token.start == keyword.size &&
        prMemEquals(lexer.bytes + token.start, keyword.data, keyword.size);
}

bool pdfDecodeLiteral(const uint8_t* PR_NULLABLE bytes, size_t size, RawArray<uint8_t>& out) {
    bool ok = true;
    for (size_t at = 0; at < size;) {
        uint8_t c = bytes[at++];
        if (c == '\r') {
            // An end-of-line marker that is not escaped reads as a line feed (ISO 32000-2, 7.3.4.2).
            if (at < size && bytes[at] == '\n')
                ++at;
            out.push('\n');
            continue;
        }
        if (c != '\\') {
            out.push(c);
            continue;
        }
        if (at == size) {
            ok = false;
            break;
        }
        uint8_t e = bytes[at++];
        switch (e) {
            case 'n':
                out.push('\n');
                break;
            case 'r':
                out.push('\r');
                break;
            case 't':
                out.push('\t');
                break;
            case 'b':
                out.push('\b');
                break;
            case 'f':
                out.push('\f');
                break;
            case '\r':
                // A backslash before an end-of-line marker continues the string on the next line.
                if (at < size && bytes[at] == '\n')
                    ++at;
                break;
            case '\n':
                break;
            default:
                if (e >= '0' && e <= '7') {
                    // One to three octal digits. A value past 255 keeps its low byte.
                    uint32_t value = uint32_t(e - '0');
                    for (uint32_t i = 0; i < 2 && at < size && bytes[at] >= '0' && bytes[at] <= '7'; ++i)
                        value = value * 8 + uint32_t(bytes[at++] - '0');
                    out.push(uint8_t(value));
                } else {
                    // A backslash before any other byte is ignored.
                    out.push(e);
                }
                break;
        }
    }
    return ok;
}

bool pdfDecodeHex(const uint8_t* PR_NULLABLE bytes, size_t size, RawArray<uint8_t>& out) {
    bool ok = true;
    int32_t high = -1;
    for (size_t at = 0; at < size; ++at) {
        uint8_t c = bytes[at];
        int32_t digit = pdfHexDigit(c);
        if (digit < 0) {
            if (!pdfIsWhitespace(c))
                ok = false;
            continue;
        }
        if (high < 0) {
            high = digit;
        } else {
            out.push(uint8_t(high << 4 | digit));
            high = -1;
        }
    }
    if (high >= 0)
        out.push(uint8_t(high << 4));
    return ok;
}

bool pdfDecodeName(const uint8_t* PR_NULLABLE bytes, size_t size, RawArray<uint8_t>& out) {
    bool ok = true;
    for (size_t at = 0; at < size; ++at) {
        uint8_t c = bytes[at];
        if (c == '#') {
            int32_t high = at + 1 < size ? pdfHexDigit(bytes[at + 1]) : -1;
            int32_t low = at + 2 < size ? pdfHexDigit(bytes[at + 2]) : -1;
            if (high >= 0 && low >= 0) {
                out.push(uint8_t(high << 4 | low));
                at += 2;
                continue;
            }
            // A number sign without two digits after it stands for itself, as names before PDF 1.2 wrote it.
            ok = false;
        }
        out.push(c);
    }
    return ok;
}

void pdfParserBegin(PdfParser& parser, const uint8_t* PR_NULLABLE bytes, size_t size, size_t at, Arena* arena) {
    parser.lexer = PdfLexer{bytes, size, at};
    parser.arena = arena;
    parser.items.clear();
    parser.entries.clear();
    parser.bytes.clear();
    parser.damage = kPdfNowhere;
}

void pdfParserReset(PdfParser& parser) {
    parser.items.reset();
    parser.entries.reset();
    parser.bytes.reset();
}

bool pdfParseValue(PdfParser& parser, PrPdfValue* out) {
    return parseValue(parser, out, 0);
}

bool pdfParseObjectHeader(PdfLexer& lexer, uint32_t* number, uint32_t* generation) {
    size_t before = lexer.at;
    PdfToken first = pdfLexerNext(lexer);
    PdfToken second = pdfLexerNext(lexer);
    PdfToken keyword = pdfLexerNext(lexer);
    if (first.kind != PdfTokenKind_Integer || second.kind != PdfTokenKind_Integer || !pdfTokenIs(lexer, keyword, "obj") ||
            first.integer < 0 || first.integer > UINT32_MAX || second.integer < 0 || second.integer > UINT32_MAX) {
        lexer.at = before;
        return false;
    }
    *number = uint32_t(first.integer);
    *generation = uint32_t(second.integer);
    return true;
}

size_t pdfEndOfLine(const uint8_t* PR_NULLABLE bytes, size_t size, size_t at) {
    if (at >= size)
        return 0;
    if (bytes[at] == '\r')
        return at + 1 < size && bytes[at + 1] == '\n' ? 2 : 1;
    return bytes[at] == '\n' ? 1 : 0;
}

size_t pdfFind(const uint8_t* PR_NULLABLE bytes, size_t size, size_t from, PrStringView text) {
    PR_ASSERT(text.size != 0);
    while (from + text.size <= size) {
        const char* first = prMemFind(reinterpret_cast<const char*>(bytes + from), text.data[0], size - from);
        if (first == nullptr)
            return kPdfNowhere;
        size_t at = size_t(reinterpret_cast<const uint8_t*>(first) - bytes);
        if (at + text.size <= size && prMemEquals(bytes + at, text.data, text.size))
            return at;
        from = at + 1;
    }
    return kPdfNowhere;
}

void pdfWriteValue(const PrPdfValue& value, PdfSpacing spacing, PrTextBuffer* out) {
    switch (value.kind) {
        case PrPdfKind_Null:
            separate(out, spacing);
            prTextBufferAppend(out, "null");
            break;
        case PrPdfKind_Boolean:
            separate(out, spacing);
            prTextBufferAppend(out, value.boolean ? "true" : "false");
            break;
        case PrPdfKind_Integer: {
            separate(out, spacing);
            if (value.integer < 0)
                prTextBufferAppendChar(out, '-');
            uint64_t magnitude = value.integer < 0 ? uint64_t(0) - uint64_t(value.integer) : uint64_t(value.integer);
            prTextBufferAppendU64(out, magnitude, 10);
            break;
        }
        case PrPdfKind_Real:
            separate(out, spacing);
            appendReal(out, value.real);
            break;
        case PrPdfKind_Name:
            appendName(out, prPdfValueName(&value));
            break;
        case PrPdfKind_String:
            if ((value.flags & PrPdfValueFlag_Hex) != 0)
                appendHex(out, prPdfValueString(&value));
            else
                appendLiteral(out, prPdfValueString(&value));
            break;
        case PrPdfKind_Array:
            prTextBufferAppendChar(out, '[');
            for (uint32_t i = 0; i < value.count; ++i) {
                if (i != 0)
                    space(out, spacing);
                pdfWriteValue(value.items[i], spacing, out);
            }
            prTextBufferAppendChar(out, ']');
            break;
        case PrPdfKind_Dictionary:
            prTextBufferAppend(out, "<<");
            for (uint32_t i = 0; i < value.count; ++i) {
                const PrPdfEntry& entry = value.entries[i];
                space(out, spacing);
                pdfWriteValue(prPdfValueFromName(entry.key), spacing, out);
                space(out, spacing);
                pdfWriteValue(entry.value, spacing, out);
            }
            space(out, spacing);
            prTextBufferAppend(out, ">>");
            break;
        case PrPdfKind_Reference:
            separate(out, spacing);
            prTextBufferAppendU64(out, value.reference.number, 10);
            prTextBufferAppendChar(out, ' ');
            prTextBufferAppendU64(out, value.reference.generation, 10);
            prTextBufferAppend(out, " R");
            break;
        default:
            // A stream is written only as an indirect object, which the writer does.
            PR_ASSERT(value.kind != PrPdfKind_Stream);
            break;
    }
}

} // namespace pr_impl
