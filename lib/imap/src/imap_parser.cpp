// IMAP response syntax (RFC 9051 section 9).

#include "imap/src/imap_parser.h"

#include "pr/ascii.h"
#include "pr/string_ops.h"

namespace pr_impl {

namespace {

// The most digits in a literal's size. A longer size does not parse.
constexpr uint32_t kMaxSizeDigits = 18;

// The most lists that a response nests, one inside another. A deeper response does not parse. The limit allows for the
// deepest body structure that the reader keeps, which nests up to two lists at each of its levels.
constexpr uint32_t kMaxListDepth = 256;

// Returns true if `line`, without its line break, ends with a literal size, and writes the size to `*size`.
bool literalSize(PrStringView line, size_t* size) {
    if (line.size < 3 || line.data[line.size - 1] != '}')
        return false;
    size_t end = line.size - 1;
    if (line.data[end - 1] == '+')
        --end;
    size_t start = end;
    while (start > 0 && prAsciiIsDigit(line.data[start - 1]))
        --start;
    if (start == end || start == 0 || line.data[start - 1] != '{' || end - start > kMaxSizeDigits)
        return false;
    size_t value = 0;
    for (size_t i = start; i < end; ++i)
        value = value * 10 + size_t(line.data[i] - '0');
    *size = value;
    return true;
}

// Returns true if `c` ends an atom: a space, a parenthesis, a quote, a brace or the end of the line.
bool endsAtom(char c) {
    return c == ' ' || c == '(' || c == ')' || c == '"' || c == '{' || c == '\r' || c == '\n';
}

struct Parser {
    PrStringView text;
    size_t at;
    uint32_t depth;                 // lists open around the value being read
    Arena* arena;
    RawArray<ImapValue>* values;
};

uint32_t addValue(Parser* parser, ImapValueKind kind, PrStringView text) {
    parser->values->push(ImapValue{.kind = kind, .text = text, .child = kImapValueNone, .next = kImapValueNone});
    return parser->values->count - 1;
}

// Reads the quoted string whose opening quote is at `parser->at`.
bool parseQuoted(Parser* parser, uint32_t* out) {
    PrStringView text = parser->text;
    size_t start = parser->at + 1;
    size_t end = start;
    bool escaped = false;
    while (end < text.size && text.data[end] != '"') {
        if (text.data[end] == '\\') {
            escaped = true;
            ++end;
        }
        ++end;
    }
    if (end >= text.size)
        return false;
    PrStringView content = prStringSlice(text, start, end - start);
    if (escaped) {
        char* copy = parser->arena->alloc<char>(uint32_t(content.size));
        size_t size = 0;
        for (size_t i = 0; i < content.size; ++i) {
            if (content.data[i] == '\\' && i + 1 < content.size)
                ++i;
            copy[size++] = content.data[i];
        }
        content = PrStringView(copy, size);
    }
    *out = addValue(parser, ImapValueKind_String, content);
    parser->at = end + 1;
    return true;
}

// Reads the literal whose `{` or `~` is at `parser->at`, and its bytes after the line break.
bool parseLiteral(Parser* parser, uint32_t* out) {
    PrStringView text = parser->text;
    size_t at = parser->at;
    if (text.data[at] == '~')
        ++at;
    if (at >= text.size || text.data[at] != '{')
        return false;
    size_t close = at + 1;
    while (close < text.size && text.data[close] != '}')
        ++close;
    size_t size = 0;
    if (close >= text.size || !literalSize(prStringSlice(text, at, close - at + 1), &size))
        return false;
    size_t start = close + 1;
    if (start < text.size && text.data[start] == '\r')
        ++start;
    if (start >= text.size || text.data[start] != '\n' || start + 1 + size > text.size)
        return false;
    *out = addValue(parser, ImapValueKind_String, prStringSlice(text, start + 1, size));
    parser->at = start + 1 + size;
    return true;
}

// Returns true if `name`, the start of an atom up to a `[`, names a section of a message, whose brackets may contain
// spaces and lists (RFC 9051 section 7.4.2).
bool namesSection(PrStringView name) {
    return prAsciiEqualsFold(name, "BODY") || prAsciiEqualsFold(name, "BODY.PEEK") ||
        prAsciiEqualsFold(name, "BINARY") || prAsciiEqualsFold(name, "BINARY.PEEK") ||
        prAsciiEqualsFold(name, "BINARY.SIZE");
}

// Reads an atom. A section's brackets may contain spaces and lists, as in "BODY[HEADER.FIELDS (SUBJECT)]<0>". Any other
// `[` is part of the atom, as in a keyword "a[b".
bool parseAtom(Parser* parser, uint32_t* out) {
    PrStringView text = parser->text;
    size_t start = parser->at;
    size_t at = start;
    bool inSection = false;
    while (at < text.size && (inSection || !endsAtom(text.data[at]))) {
        if (text.data[at] == '[' && !inSection)
            inSection = namesSection(prStringSlice(text, start, at - start));
        else if (text.data[at] == ']')
            inSection = false;
        else if (text.data[at] == '\r' || text.data[at] == '\n')
            return false;
        ++at;
    }
    if (at == start)
        return false;
    PrStringView atom = prStringSlice(text, start, at - start);
    *out = addValue(parser, prAsciiEqualsFold(atom, "NIL") ? ImapValueKind_Nil : ImapValueKind_Atom, atom);
    parser->at = at;
    return true;
}

bool parseList(Parser* parser, uint32_t* out);

// What ends a sequence of values: the end of the line, or the `)` of the list that holds them.
enum : uint8_t {
    SequenceEnd_Line,
    SequenceEnd_List,
};
typedef uint8_t SequenceEnd;

// The most values that a response parses to. A value takes far more memory than the byte of text that can make one, so
// a response of nothing but tiny values would otherwise cost many times what the response text limit allows.
constexpr uint32_t kMaxResponseValues = 1u << 20;

// Reads values up to `end`, links them together, and writes the first one's index to `*first`. Returns false if the
// line ends inside a list, a `)` closes no list, or the response holds more than kMaxResponseValues values.
bool parseSequence(Parser* parser, SequenceEnd end, uint32_t* first) {
    bool inList = end == SequenceEnd_List;
    PrStringView text = parser->text;
    *first = kImapValueNone;
    uint32_t last = kImapValueNone;
    while (true) {
        while (parser->at < text.size && text.data[parser->at] == ' ')
            ++parser->at;
        if (parser->at >= text.size)
            return !inList;
        char c = text.data[parser->at];
        if (c == ')')
            return inList;
        if (c == '\r' || c == '\n')
            return !inList;
        uint32_t value = kImapValueNone;
        bool read = false;
        if (c == '(')
            read = parseList(parser, &value);
        else if (c == '"')
            read = parseQuoted(parser, &value);
        else if (c == '{' || (c == '~' && parser->at + 1 < text.size && text.data[parser->at + 1] == '{'))
            read = parseLiteral(parser, &value);
        else
            read = parseAtom(parser, &value);
        if (!read || parser->values->count > kMaxResponseValues)
            return false;
        if (last == kImapValueNone)
            *first = value;
        else
            parser->values->data[last].next = value;
        last = value;
    }
}

bool parseList(Parser* parser, uint32_t* out) {
    if (parser->depth == kMaxListDepth)
        return false;
    *out = addValue(parser, ImapValueKind_List, {});
    ++parser->at;
    ++parser->depth;
    uint32_t first = kImapValueNone;
    if (!parseSequence(parser, SequenceEnd_List, &first))
        return false;
    --parser->depth;
    parser->values->data[*out].child = first;
    ++parser->at;
    return true;
}

// Returns true if `line`, the first line of a response, is a continuation request or a status response (RFC 9051
// section 7.1), whose text is free text that ends the response, even if it ends in what looks like a literal's size.
bool endsAtLine(PrStringView line) {
    if (prStringStartsWith(line, "+"))
        return true;
    size_t space = prStringFindByte(line, ' ');
    PrStringView rest = prStringFrom(line, space + 1);
    PrStringView word = prStringHead(rest, prStringFindByte(rest, ' '));
    constexpr PrStringView kStatus[] = {"OK", "NO", "BAD", "PREAUTH", "BYE"};
    for (PrStringView status : kStatus) {
        if (prAsciiEqualsFold(word, status))
            return space != line.size;
    }
    return false;
}

} // namespace

size_t imapFrame(ImapFramer* framer, PrStringView bytes) {
    size_t at = framer->lineStart;
    while (at < bytes.size) {
        size_t newline = framer->searched > at ? framer->searched : at;
        while (newline < bytes.size && bytes.data[newline] != '\n')
            ++newline;
        if (newline >= bytes.size) {
            framer->lineStart = at;
            framer->searched = newline;
            return 0;
        }
        framer->text += newline + 1 - at;
        size_t lineEnd = newline > at && bytes.data[newline - 1] == '\r' ? newline - 1 : newline;
        PrStringView line = prStringSlice(bytes, at, lineEnd - at);
        size_t size = 0;
        if ((at == 0 && endsAtLine(line)) || !literalSize(line, &size))
            return newline + 1;
        // The response continues after the literal's bytes.
        at = newline + 1 + size;
        framer->searched = at;
    }
    framer->lineStart = at;
    return 0;
}

size_t imapFramedText(const ImapFramer* framer, PrStringView bytes) {
    size_t partial = bytes.size > framer->lineStart ? bytes.size - framer->lineStart : 0;
    return framer->text + partial;
}

bool imapParseValues(PrStringView text, Arena* arena, RawArray<ImapValue>* values, uint32_t* first) {
    Parser parser = {.text = text, .at = 0, .depth = 0, .arena = arena, .values = values};
    return parseSequence(&parser, SequenceEnd_Line, first);
}

uint64_t imapNumber(const ImapValue& value, uint64_t fallback) {
    if (value.kind != ImapValueKind_Atom || value.text.size == 0 || value.text.size > 19)
        return fallback;
    uint64_t number = 0;
    for (char c : value.text) {
        if (!prAsciiIsDigit(c))
            return fallback;
        number = number * 10 + uint64_t(c - '0');
    }
    return number;
}

PrStringView imapString(const ImapValue& value) {
    return value.kind == ImapValueKind_String || value.kind == ImapValueKind_Atom ? value.text : PrStringView{};
}

PrStringView imapAstring(const ImapValue& value) {
    return value.kind != ImapValueKind_List ? value.text : PrStringView{};
}

} // namespace pr_impl
