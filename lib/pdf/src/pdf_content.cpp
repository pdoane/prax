// The operators of content streams, and the writing of their operations.

#include "pr/pdf_content.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/string_ops.h"

#include "pdf/src/pdf_syntax.h"

namespace pr_impl {

namespace {

// The operators' names, by operator.
constexpr PrStringView kOperatorNames[] = {
    {},  "\"", "'",  "B",  "B*", "BDC", "BI", "BMC", "BT", "BX", "CS", "DP", "Do", "EI", "EMC", "ET", "EX", "F", "G",
    "ID", "J", "K",  "M",  "MP", "Q",   "RG", "S",   "SC", "SCN", "T*", "TD", "TJ", "TL", "Tc", "Td", "Tf", "Tj",
    "Tm", "Tr", "Ts", "Tw", "Tz", "W",  "W*", "b",   "b*", "c",  "cm", "cs", "d",  "d0", "d1", "f",  "f*", "g",
    "gs", "h",  "i",  "j",  "k",  "l",   "m",  "n",   "q",  "re", "rg", "ri", "s",  "sc", "scn", "sh", "v", "w",
    "y",
};
static_assert(countOf(kOperatorNames) == PrPdfOperator_Count);

// How many bytes after an inline image's EI are read to judge whether the content's syntax follows it.
constexpr size_t kInlineImageLookahead = 64;

// Returns the value of `key` in an inline image's dictionary, or of its abbreviation `abbreviation` (ISO 32000-2, Table
// 91), or null.
const PrPdfValue* PR_NULLABLE inlineFind(const PrPdfValue& dictionary, PrStringView key, PrStringView abbreviation) {
    const PrPdfValue* value = prPdfDictionaryFind(&dictionary, key);
    return value != nullptr ? value : prPdfDictionaryFind(&dictionary, abbreviation);
}

// Returns the components of a pixel of an inline image in the color space `space`, or zero if the space is one that the
// image's resources name, which the content alone does not describe.
uint32_t inlineComponents(const PrPdfValue* PR_NULLABLE space) {
    if (space == nullptr)
        return 0;
    if (space->kind == PrPdfKind_Array && space->count != 0 &&
            (prPdfValueIsName(&space->items[0], "I") || prPdfValueIsName(&space->items[0], "Indexed")))
        return 1;
    if (prPdfValueIsName(space, "G") || prPdfValueIsName(space, "DeviceGray"))
        return 1;
    if (prPdfValueIsName(space, "RGB") || prPdfValueIsName(space, "DeviceRGB"))
        return 3;
    if (prPdfValueIsName(space, "CMYK") || prPdfValueIsName(space, "DeviceCMYK"))
        return 4;
    return 0;
}

// Returns the number of bytes of an inline image's data that its dictionary states or describes, or kPdfNowhere if it
// does neither: /L or /Length, or for data that no filter encodes, the rows of its samples (ISO 32000-2, 8.9.7).
size_t inlineLength(const PrPdfValue& dictionary) {
    const PrPdfValue* length = inlineFind(dictionary, "Length", "L");
    if (length != nullptr && length->kind == PrPdfKind_Integer && length->integer >= 0)
        return size_t(length->integer);
    const PrPdfValue* filter = inlineFind(dictionary, "Filter", "F");
    if (filter != nullptr && !(filter->kind == PrPdfKind_Array && filter->count == 0))
        return kPdfNowhere;
    const PrPdfValue* width = inlineFind(dictionary, "Width", "W");
    const PrPdfValue* height = inlineFind(dictionary, "Height", "H");
    const PrPdfValue* mask = inlineFind(dictionary, "ImageMask", "IM");
    const PrPdfValue* bits = inlineFind(dictionary, "BitsPerComponent", "BPC");
    bool stencil = mask != nullptr && mask->kind == PrPdfKind_Boolean && mask->boolean;
    uint32_t components = stencil ? 1 : inlineComponents(inlineFind(dictionary, "ColorSpace", "CS"));
    int64_t depth = stencil ? 1 : (bits != nullptr && bits->kind == PrPdfKind_Integer ? bits->integer : 0);
    if (width == nullptr || height == nullptr || width->kind != PrPdfKind_Integer || height->kind != PrPdfKind_Integer ||
            components == 0 || depth <= 0 || depth > 16 || width->integer <= 0 || height->integer <= 0 ||
            width->integer > (1 << 24) || height->integer > (1 << 24))
        return kPdfNowhere;
    uint64_t row = (uint64_t(width->integer) * components * uint64_t(depth) + 7) / 8;
    return size_t(row * uint64_t(height->integer));
}

// Returns true if the bytes from `at` are what the content's syntax may hold after an inline image's EI: the end of the
// content, or printable text and white space up to the lookahead, as operators and their operands are. Binary data that
// happens to hold EI fails this.
bool followsImage(const uint8_t* bytes, size_t size, size_t at) {
    size_t end = at + kInlineImageLookahead < size ? at + kInlineImageLookahead : size;
    for (size_t i = at; i < end; ++i) {
        uint8_t c = bytes[i];
        if (!pdfIsWhitespace(c) && (c < 0x20 || c >= 0x7f))
            return false;
    }
    return true;
}

// Returns the offset of the EI that ends an inline image's data, searching from `from`, or kPdfNowhere: an EI with
// white space before it, and after it white space or the end, that the content's syntax follows.
size_t findImageEnd(const uint8_t* bytes, size_t size, size_t from) {
    for (size_t at = from; at + 2 <= size; ++at) {
        at = pdfFind(bytes, size, at, "EI");
        if (at == kPdfNowhere)
            return kPdfNowhere;
        if (at == 0 || !pdfIsWhitespace(bytes[at - 1]))
            continue;
        if (at + 2 < size && !pdfIsWhitespace(bytes[at + 2]))
            continue;
        if (followsImage(bytes, size, at + 2))
            return at;
    }
    return kPdfNowhere;
}

} // namespace

// Reads a content stream: the parser of its operands into an arena that each operation empties.
struct PdfContentReader {
    PrByteView content;
    PdfParser parser;
    Arena arena;
    RawArray<PrPdfValue> operands;
    RawArray<PrPdfEntry> entries;       // an inline image's dictionary
};

} // namespace pr_impl

using namespace pr_impl;

struct PrPdfContentReader : PdfContentReader {};

PrStringView prPdfOperatorName(PrPdfOperator op) {
    PR_ASSERT(op < PrPdfOperator_Count);
    return kOperatorNames[op];
}

PrPdfOperator prPdfOperatorFromName(PrStringView name) {
    // The names after None are in byte order.
    uint32_t low = PrPdfOperator_None + 1;
    uint32_t high = PrPdfOperator_Count;
    while (low < high) {
        uint32_t middle = (low + high) / 2;
        int order = prStringCompare(kOperatorNames[middle], name);
        if (order == 0)
            return PrPdfOperator(middle);
        if (order < 0)
            low = middle + 1;
        else
            high = middle;
    }
    return PrPdfOperator_None;
}

PrPdfContentReader* prPdfContentReaderCreate(PrByteView content) {
    PrPdfContentReader* reader = allocZeroed<PrPdfContentReader>();
    reader->content = content;
    pdfParserBegin(reader->parser, content.data, content.size, 0, &reader->arena);
    return reader;
}

void prPdfContentReaderDestroy(PrPdfContentReader* PR_NULLABLE reader) {
    if (reader == nullptr)
        return;
    pdfParserReset(reader->parser);
    reader->arena.reset();
    reader->operands.reset();
    reader->entries.reset();
    prMemoryFree(reader);
}

bool prPdfContentReaderNext(PrPdfContentReader* reader, PrPdfOperation* out) {
    PdfParser& parser = reader->parser;
    PdfLexer& lexer = parser.lexer;
    reader->arena.clear();
    reader->operands.clear();
    parser.damage = kPdfNowhere;
    *out = PrPdfOperation{};
    for (;;) {
        PrPdfValue operand;
        if (pdfParseValue(parser, &operand)) {
            reader->operands.push(operand);
            continue;
        }
        PdfToken token = pdfLexerNext(lexer);
        if (token.kind == PdfTokenKind_End)
            return false;
        if (token.kind != PdfTokenKind_Keyword) {
            // A closing delimiter or a brace begins no value here.
            parser.damage = token.start;
            continue;
        }
        PrStringView keyword{reinterpret_cast<const char*>(lexer.bytes + token.start), token.end - token.start};
        out->op = prPdfOperatorFromName(keyword);
        out->keyword = keyword;
        out->offset = token.start;
        if (out->op != PrPdfOperator_BI)
            break;

        // An inline image: its operands are the dictionary's entries, up to ID.
        reader->entries.clear();
        bool data = false;
        for (;;) {
            PrPdfValue key;
            size_t before = lexer.at;
            if (pdfParseValue(parser, &key)) {
                PrPdfValue value;
                if (key.kind != PrPdfKind_Name || !pdfParseValue(parser, &value)) {
                    parser.damage = before;
                    continue;
                }
                reader->entries.push(PrPdfEntry{prPdfValueName(&key), value});
                continue;
            }
            PdfToken next = pdfLexerNext(lexer);
            if (next.kind == PdfTokenKind_End)
                break;
            if (pdfTokenIs(lexer, next, "ID")) {
                data = true;
                break;
            }
            parser.damage = next.start;
            if (pdfTokenIs(lexer, next, "EI"))
                break;
        }
        out->image = prPdfValueFromEntries(reader->arena.copy(reader->entries.data, reader->entries.count),
            reader->entries.count);
        if (!data) {
            parser.damage = parser.damage == kPdfNowhere ? token.start : parser.damage;
            break;
        }
        // The data starts after the white space byte that follows ID.
        size_t start = lexer.at < lexer.size ? lexer.at + 1 : lexer.at;
        size_t end = kPdfNowhere;
        size_t length = inlineLength(out->image);
        if (length != kPdfNowhere && length <= lexer.size - start) {
            size_t at = start + length;
            while (at < lexer.size && pdfIsWhitespace(lexer.bytes[at]))
                ++at;
            if (at + 2 <= lexer.size && lexer.bytes[at] == 'E' && lexer.bytes[at + 1] == 'I' &&
                    (at + 2 == lexer.size || !pdfIsRegular(lexer.bytes[at + 2]))) {
                out->imageData = PrByteView{lexer.bytes + start, length};
                lexer.at = at + 2;
                end = at;
            }
        }
        if (end == kPdfNowhere) {
            end = findImageEnd(lexer.bytes, lexer.size, start);
            if (end == kPdfNowhere) {
                parser.damage = parser.damage == kPdfNowhere ? token.start : parser.damage;
                out->imageData = PrByteView{lexer.bytes + start, lexer.size - start};
                lexer.at = lexer.size;
            } else {
                // The white space before EI ends the data, and is no part of it. Data that is empty shares that white
                // space with ID's.
                const size_t last = end > start ? end - 1 : start;
                out->imageData = PrByteView{lexer.bytes + start, last - start};
                lexer.at = end + 2;
            }
        }
        break;
    }
    out->damaged = parser.damage != kPdfNowhere;
    if (out->op != PrPdfOperator_BI) {
        out->operands = reader->operands.data;
        out->operandCount = reader->operands.count;
    } else {
        out->damaged = out->damaged || reader->operands.count != 0;
    }
    return true;
}

void prPdfContentWriteNumber(PrTextBuffer* content, double number) {
    pdfWriteValue(prPdfValueFromNumber(number), PdfSpacing_Compact, content);
}

void prPdfContentWriteName(PrTextBuffer* content, PrStringView name) {
    pdfWriteValue(prPdfValueFromName(name), PdfSpacing_Compact, content);
}

void prPdfContentWriteValue(PrTextBuffer* content, const PrPdfValue* value) {
    pdfWriteValue(*value, PdfSpacing_Compact, content);
}

void prPdfContentWriteOperator(PrTextBuffer* content, PrPdfOperator op) {
    PR_ASSERT(op != PrPdfOperator_None && op < PrPdfOperator_Count);
    // Every operator starts with a regular character.
    if (content->size != 0 && pdfIsRegular(uint8_t(content->data[content->size - 1])))
        prTextBufferAppendChar(content, ' ');
    prTextBufferAppend(content, kOperatorNames[op]);
    prTextBufferAppendChar(content, '\n');
}
