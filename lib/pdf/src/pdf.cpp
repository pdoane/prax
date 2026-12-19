// PDF's values, text strings and diagnostics.

#include "pr/pdf.h"

#include "pr/alloc.h"
#include "pr/arena.h"
#include "pr/assert.h"
#include "pr/charset.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/utf8.h"

#include "pdf/src/pdf_syntax.h"

namespace pr_impl {

namespace {

// The escape that marks the start and the end of a language and country code in a text string (ISO 32000-2, 7.9.2.2.2).
constexpr char kLanguageEscape = 0x1b;

// Appends a code unit of UTF-16BE.
void appendUtf16Be(PrRawString* out, uint32_t unit) {
    const char bytes[2] = {char(unit >> 8), char(unit & 0xff)};
    prRawStringAppend(out, PrStringView{bytes, 2});
}

// The diagnostics' names, by kind.
constexpr PrStringView kDiagnosticKindNames[] = {
    "encryption-unsupported", "encryption-damaged", "password-required", "decrypt-damaged", "header-missing",
    "header-offset", "startxref-missing", "xref-damaged", "xref-rebuilt", "object-misplaced", "object-damaged",
    "reference-loop", "stream-length", "object-stream-damaged", "root-missing",
    "filter-damaged", "filter-unsupported", "page-tree-damaged", "content-damaged", "operator-unknown",
    "operands-wrong", "nesting-unbalanced", "resource-missing", "resource-damaged", "resource-unsupported",
};
static_assert(countOf(kDiagnosticKindNames) == PrPdfDiagnosticKind_Count);

// A list of diagnostics. Their details are in an arena, so that they stay in place as the list grows.
struct PdfDiagnosticList {
    RawArray<PrPdfDiagnostic> items;
    Arena details;
};

// A container that a builder has open: where its items start in the builder's stack, and whether it is a dictionary.
struct PdfBuilderFrame {
    uint32_t start;
    PrPdfKind kind;
};

// Values built to be written. The items of the open containers are a stack of entries, of which an array's have no key.
// Closing a container copies its items into the arena, where every value that the builder returns lives.
struct PdfBuilder {
    RawArray<PrPdfEntry> items;         // the items of the open containers, innermost last
    RawArray<PdfBuilderFrame> frames;   // the open containers, innermost last
    Arena arena;
};

// Returns a copy of `bytes` in the builder's arena.
const char* PR_NULLABLE copyBytes(PdfBuilder& builder, const void* PR_NULLABLE bytes, size_t size) {
    if (size == 0)
        return nullptr;
    char* copy = builder.arena.alloc<char>(uint32_t(size));
    prMemCopy(copy, bytes, size);
    return copy;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrPdfDiagnostics : PdfDiagnosticList {};
struct PrPdfBuilder : PdfBuilder {};

PrPdfValue prPdfValueFromNumber(double number) {
    // Within 2^53 of zero, a whole double is an integer that 64 bits hold exactly.
    constexpr double kExact = 9007199254740992.0;
    if (!prF64IsFinite(number))
        return prPdfValueFromInteger(0);
    if (prF64Abs(number) < kExact && prF64Trunc(number) == number)
        return prPdfValueFromInteger(int64_t(number));
    return prPdfValueFromReal(number);
}

bool prPdfValueIsNumber(const PrPdfValue* value) {
    return value->kind == PrPdfKind_Integer || value->kind == PrPdfKind_Real;
}

double prPdfValueNumber(const PrPdfValue* value) {
    if (value->kind == PrPdfKind_Integer)
        return double(value->integer);
    return value->kind == PrPdfKind_Real ? value->real : 0;
}

PrStringView prPdfValueName(const PrPdfValue* value) {
    if (value->kind != PrPdfKind_Name)
        return PrStringView{nullptr, 0};
    return PrStringView{value->name != nullptr ? value->name : "", value->count};
}

bool prPdfValueIsName(const PrPdfValue* value, PrStringView name) {
    return value->kind == PrPdfKind_Name && prPdfValueName(value) == name;
}

PrByteView prPdfValueString(const PrPdfValue* value) {
    if (value->kind != PrPdfKind_String)
        return PrByteView{nullptr, 0};
    static const uint8_t kEmpty[1] = {0};
    return PrByteView{value->string != nullptr ? value->string : kEmpty, value->count};
}

const PrPdfValue* PR_NULLABLE prPdfDictionaryFind(const PrPdfValue* dictionary, PrStringView key) {
    const PrPdfValue* entries = dictionary;
    if (dictionary->kind == PrPdfKind_Stream)
        entries = &dictionary->stream->dictionary;
    if (entries->kind != PrPdfKind_Dictionary)
        return nullptr;
    for (uint32_t i = 0; i < entries->count; ++i) {
        const PrPdfEntry& entry = entries->entries[i];
        if (entry.key == key)
            return entry.value.kind != PrPdfKind_Null ? &entry.value : nullptr;
    }
    return nullptr;
}

bool prPdfValueEquals(const PrPdfValue* a, const PrPdfValue* b) {
    if (a->kind != b->kind)
        return false;
    switch (a->kind) {
        case PrPdfKind_Null:
            return true;
        case PrPdfKind_Boolean:
            return a->boolean == b->boolean;
        case PrPdfKind_Integer:
            return a->integer == b->integer;
        case PrPdfKind_Real:
            return a->real == b->real;
        case PrPdfKind_Name:
            return prPdfValueName(a) == prPdfValueName(b);
        case PrPdfKind_String:
            return prPdfValueString(a) == prPdfValueString(b);
        case PrPdfKind_Array:
            if (a->count != b->count)
                return false;
            for (uint32_t i = 0; i < a->count; ++i) {
                if (!prPdfValueEquals(&a->items[i], &b->items[i]))
                    return false;
            }
            return true;
        case PrPdfKind_Dictionary:
            if (a->count != b->count)
                return false;
            // The order of the entries does not matter.
            for (uint32_t i = 0; i < a->count; ++i) {
                const PrPdfEntry& entry = a->entries[i];
                const PrPdfValue* other = nullptr;
                for (uint32_t k = 0; k < b->count && other == nullptr; ++k) {
                    if (b->entries[k].key == entry.key)
                        other = &b->entries[k].value;
                }
                if (other == nullptr || !prPdfValueEquals(&entry.value, other))
                    return false;
            }
            return true;
        case PrPdfKind_Stream:
            return prPdfValueEquals(&a->stream->dictionary, &b->stream->dictionary) &&
                a->stream->data == b->stream->data;
        case PrPdfKind_Reference:
            return a->reference.number == b->reference.number && a->reference.generation == b->reference.generation;
        default:
            return false;
    }
}

void prPdfValueWrite(const PrPdfValue* value, PrTextBuffer* out) {
    pdfWriteValue(*value, PdfSpacing_Spaced, out);
}

PrPdfBuilder* prPdfBuilderCreate(void) {
    return allocZeroed<PrPdfBuilder>();
}

void prPdfBuilderDestroy(PrPdfBuilder* PR_NULLABLE builder) {
    if (builder == nullptr)
        return;
    builder->items.reset();
    builder->frames.reset();
    builder->arena.reset();
    prMemoryFree(builder);
}

void prPdfBuilderClear(PrPdfBuilder* builder) {
    PR_ASSERT(builder->frames.count == 0);
    builder->items.clear();
    builder->arena.clear();
}

void prPdfBuilderBeginArray(PrPdfBuilder* builder) {
    builder->frames.push(PdfBuilderFrame{builder->items.count, PrPdfKind_Array});
}

void prPdfBuilderBeginDictionary(PrPdfBuilder* builder) {
    builder->frames.push(PdfBuilderFrame{builder->items.count, PrPdfKind_Dictionary});
}

PrPdfValue prPdfBuilderEnd(PrPdfBuilder* builder) {
    PR_ASSERT(builder->frames.count != 0);
    PdfBuilderFrame frame = builder->frames.last();
    builder->frames.pop();
    const PrPdfEntry* items = builder->items.data + frame.start;
    uint32_t count = builder->items.count - frame.start;
    PrPdfValue value;
    if (frame.kind == PrPdfKind_Dictionary) {
        value = prPdfValueFromEntries(builder->arena.copy(items, count), count);
    } else {
        PrPdfValue* values = builder->arena.alloc<PrPdfValue>(count);
        for (uint32_t i = 0; i < count; ++i)
            values[i] = items[i].value;
        value = prPdfValueFromArray(values, count);
    }
    builder->items.resize(frame.start);
    return value;
}

void prPdfBuilderAdd(PrPdfBuilder* builder, PrPdfValue value) {
    PR_ASSERT(builder->frames.count != 0 && builder->frames.last().kind == PrPdfKind_Array);
    builder->items.push(PrPdfEntry{.key = PrStringView{}, .value = value});
}

void prPdfBuilderAddEntry(PrPdfBuilder* builder, PrStringView key, PrPdfValue value) {
    PR_ASSERT(builder->frames.count != 0 && builder->frames.last().kind == PrPdfKind_Dictionary);
    PrStringView copied{copyBytes(*builder, key.data, key.size), key.size};
    builder->items.push(PrPdfEntry{.key = copied, .value = value});
}

PrPdfValue prPdfBuilderCopyName(PrPdfBuilder* builder, PrStringView name) {
    return prPdfValueFromName(PrStringView{copyBytes(*builder, name.data, name.size), name.size});
}

PrPdfValue prPdfBuilderCopyString(PrPdfBuilder* builder, PrByteView bytes) {
    const char* copied = copyBytes(*builder, bytes.data, bytes.size);
    return prPdfValueFromString(PrByteView{reinterpret_cast<const uint8_t*>(copied), bytes.size});
}

PrPdfValue prPdfBuilderEncodeText(PrPdfBuilder* builder, PrStringView text) {
    PrRawString encoded = prPdfTextEncode(text);
    PrByteView bytes = prStringBytes(prRawStringView(&encoded));
    PrPdfValue value = prPdfBuilderCopyString(builder, bytes);
    for (size_t i = 0; i < bytes.size; ++i) {
        if (bytes.data[i] < 0x20 || bytes.data[i] > 0x7e) {
            value.flags = PrPdfValueFlag_Hex;
            break;
        }
    }
    prRawStringReset(&encoded);
    return value;
}

PrStringView prPdfTextDecode(PrByteView bytes, PrRawString* out) {
    PrStringView view = prStringFromBytes(bytes);
    PrCharset charset = PrCharset_PdfDoc;
    if (prStringStartsWith(view, "\xFE\xFF"))
        charset = PrCharset_Utf16Be;
    else if (prStringStartsWith(view, "\xEF\xBB\xBF"))
        charset = PrCharset_Utf8;
    size_t before = prRawStringView(out).size;
    PrCharsetDecoder decoder = prCharsetDecoderMake(charset, 0);
    PrStringView text = prCharsetDecodeView(&decoder, view, PrCharsetInput_Final, out);
    // Only Unicode text marks languages. In PDFDocEncoding, the escape's byte is a diacritic.
    if (charset == PrCharset_PdfDoc || prStringFindByte(text, kLanguageEscape) == text.size)
        return text;
    PrRawString stripped = prRawStringEmpty();
    size_t at = 0;
    while (at < text.size) {
        size_t escape = prStringFindByte(prStringFrom(text, at), kLanguageEscape) + at;
        prRawStringAppend(&stripped, PrStringView{text.data + at, escape - at});
        if (escape == text.size)
            break;
        // The code runs to the next escape. An escape without a second one removes the rest of the text.
        size_t close = prStringFindByte(prStringFrom(text, escape + 1), kLanguageEscape) + escape + 1;
        at = close < text.size ? close + 1 : text.size;
    }
    prRawStringTruncate(out, before);
    PrStringView kept = prRawStringView(&stripped);
    prRawStringAppend(out, kept);
    prRawStringReset(&stripped);
    PrStringView all = prRawStringView(out);
    return prStringFrom(all, before);
}

PrRawString prPdfTextEncode(PrStringView text) {
    PrRawString out = prRawStringEmpty();
    // Text that starts as a byte order mark would in PDFDocEncoding, as "þÿ" does, reads as that encoding, so it is
    // written as UTF-16BE.
    PrCharsetEncoder encoder = prCharsetEncoderMake(PrCharset_PdfDoc);
    RawArray<char> bytes;
    bytes.resize(uint32_t(prCharsetEncodeMaxSize(&encoder, text.size)) + 1);
    size_t size = 0;
    uint32_t unencoded = kPrCharsetUnencodedNone;
    prCharsetEncode(&encoder, text, PrCharsetInput_Final, bytes.data, &size, &unencoded);
    PrStringView encoded{bytes.data, size};
    if (unencoded == kPrCharsetUnencodedNone && !prStringStartsWith(encoded, "\xFE\xFF") &&
            !prStringStartsWith(encoded, "\xEF\xBB\xBF")) {
        prRawStringAppend(&out, encoded);
        bytes.reset();
        return out;
    }
    bytes.reset();
    appendUtf16Be(&out, 0xfeff);
    for (size_t at = 0; at < text.size;) {
        uint32_t codePoint = 0;
        at += prWtf8DecodeScalar(text, at, &codePoint);
        if (codePoint >= 0x10000) {
            codePoint -= 0x10000;
            appendUtf16Be(&out, 0xd800 + (codePoint >> 10));
            appendUtf16Be(&out, 0xdc00 + (codePoint & 0x3ff));
        } else {
            appendUtf16Be(&out, codePoint);
        }
    }
    return out;
}

PrStringView prPdfDiagnosticKindName(PrPdfDiagnosticKind kind) {
    PR_ASSERT(kind < PrPdfDiagnosticKind_Count);
    return kDiagnosticKindNames[kind];
}

PrPdfDiagnostics* prPdfDiagnosticsCreate(void) {
    return allocZeroed<PrPdfDiagnostics>();
}

void prPdfDiagnosticsDestroy(PrPdfDiagnostics* PR_NULLABLE diagnostics) {
    if (diagnostics == nullptr)
        return;
    diagnostics->items.reset();
    diagnostics->details.reset();
    prMemoryFree(diagnostics);
}

void prPdfDiagnosticsClear(PrPdfDiagnostics* diagnostics) {
    diagnostics->items.clear();
    diagnostics->details.clear();
}

void prPdfDiagnosticsAdd(PrPdfDiagnostics* diagnostics, const PrPdfDiagnostic* diagnostic) {
    PR_ASSERT(diagnostic->kind < PrPdfDiagnosticKind_Count);
    PrPdfDiagnostic copy = *diagnostic;
    char* detail = diagnostics->details.copy(diagnostic->detail.data, uint32_t(diagnostic->detail.size));
    copy.detail = PrStringView{detail, diagnostic->detail.size};
    diagnostics->items.push(copy);
}

uint32_t prPdfDiagnosticCount(const PrPdfDiagnostics* diagnostics) {
    return diagnostics->items.count;
}

PrPdfDiagnostic prPdfDiagnostic(const PrPdfDiagnostics* diagnostics, uint32_t index) {
    PR_ASSERT(index < diagnostics->items.count);
    return diagnostics->items.data[index];
}
