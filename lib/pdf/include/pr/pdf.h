// PDF (ISO 32000-2): the values of a file's objects, the text of its text strings, and the diagnostics of what reading
// a file recovered from, and the builders of values to write. pr/pdf_file.h reads a file, pr/pdf_filter.h decodes the
// filters of its streams, pr/pdf_writer.h writes one, and pr/pdf_content.h writes the operations of content streams.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Values

// The types of object (ISO 32000-2, 7.3). A stream is a value only as the whole of an indirect object.
enum {
    PrPdfKind_Null,
    PrPdfKind_Boolean,
    PrPdfKind_Integer,
    PrPdfKind_Real,
    PrPdfKind_Name,
    PrPdfKind_String,
    PrPdfKind_Array,
    PrPdfKind_Dictionary,
    PrPdfKind_Stream,
    PrPdfKind_Reference,
};
typedef uint8_t PrPdfKind;

// How a value was written, which a writer keeps.
enum {
    PrPdfValueFlag_Hex = 1u << 0,   // a string written as a hexadecimal string
};
typedef uint8_t PrPdfValueFlags;

// The object number that names no object. Object zero is the head of the list of free objects, so no reference names
// it.
enum { kPrPdfObjectNone = 0 };

// The offset that is in no file.
PR_CONSTANT uint64_t kPrPdfOffsetNone = UINT64_MAX;

// An indirect reference (ISO 32000-2, 7.3.10): an object number and a generation number.
typedef struct PrPdfReference {
    uint32_t number;
    uint32_t generation;
} PrPdfReference;

// A dictionary's entry and a stream, which hold values and are defined after them.
typedef struct PrPdfEntry PrPdfEntry;
typedef struct PrPdfStream PrPdfStream;

// A value of any type. Its kind decides which member of the union it uses, and what `count` counts. A value does not
// own what it points to: the values that a file reads belong to the file, and a value built to be written belongs to
// its builder. Zeroed storage is null.
typedef struct PrPdfValue {
    union {
        bool boolean;
        int64_t integer;
        double real;
        const char* PR_NULLABLE name;               // Name: `count` bytes, without the solidus and with #xx decoded
        const uint8_t* PR_NULLABLE string;          // String: `count` bytes, with the escapes decoded
        const struct PrPdfValue* PR_NULLABLE items; // Array: `count` values
        const PrPdfEntry* PR_NULLABLE entries;      // Dictionary: `count` entries, each key once, in the order written
        const PrPdfStream* PR_NULLABLE stream;      // Stream
        PrPdfReference reference;                   // Reference
    };
    uint32_t count;
    PrPdfKind kind;
    PrPdfValueFlags flags;
    uint8_t _pad[2];
} PrPdfValue;

// A dictionary's entry: a key, which is a name, and its value.
struct PrPdfEntry {
    PrStringView key;
    PrPdfValue value;
};

// A stream's dictionary and its data, as the file holds it: encoded by the filters that the dictionary names.
struct PrPdfStream {
    PrPdfValue dictionary;
    PrByteView data;
    uint64_t offset;            // where the data starts in its file, or kPrPdfOffsetNone
};

// Return a value of each kind. The views and pointers that they take must outlive the value.
static inline PrPdfValue prPdfValueNull(void) {
    PrPdfValue value = {.kind = PrPdfKind_Null};
    return value;
}
static inline PrPdfValue prPdfValueFromBoolean(bool boolean) {
    PrPdfValue value = prPdfValueNull();
    value.kind = PrPdfKind_Boolean;
    value.boolean = boolean;
    return value;
}
static inline PrPdfValue prPdfValueFromInteger(int64_t integer) {
    PrPdfValue value = prPdfValueNull();
    value.kind = PrPdfKind_Integer;
    value.integer = integer;
    return value;
}
static inline PrPdfValue prPdfValueFromReal(double real) {
    PrPdfValue value = prPdfValueNull();
    value.kind = PrPdfKind_Real;
    value.real = real;
    return value;
}
static inline PrPdfValue prPdfValueFromName(PrStringView name) {
    PrPdfValue value = prPdfValueNull();
    value.kind = PrPdfKind_Name;
    value.name = name.data;
    value.count = (uint32_t)name.size;
    return value;
}
static inline PrPdfValue prPdfValueFromString(PrByteView bytes) {
    PrPdfValue value = prPdfValueNull();
    value.kind = PrPdfKind_String;
    value.string = bytes.data;
    value.count = (uint32_t)bytes.size;
    return value;
}
static inline PrPdfValue prPdfValueFromArray(const PrPdfValue* PR_NULLABLE items, uint32_t count) {
    PrPdfValue value = prPdfValueNull();
    value.kind = PrPdfKind_Array;
    value.items = items;
    value.count = count;
    return value;
}
static inline PrPdfValue prPdfValueFromEntries(const PrPdfEntry* PR_NULLABLE entries, uint32_t count) {
    PrPdfValue value = prPdfValueNull();
    value.kind = PrPdfKind_Dictionary;
    value.entries = entries;
    value.count = count;
    return value;
}
static inline PrPdfValue prPdfValueFromStream(const PrPdfStream* stream) {
    PrPdfValue value = prPdfValueNull();
    value.kind = PrPdfKind_Stream;
    value.stream = stream;
    return value;
}
static inline PrPdfValue prPdfValueFromReference(PrPdfReference reference) {
    PrPdfValue value = prPdfValueNull();
    value.kind = PrPdfKind_Reference;
    value.reference = reference;
    return value;
}

// Returns `number` as the shortest value of its kind: an integer if it is whole and within 2^53 of zero, where an
// integer holds it exactly, and a real otherwise. A reader takes an integer wherever a real is expected (ISO 32000-2,
// 7.3.3). A number that is not finite is the integer 0.
PrPdfValue prPdfValueFromNumber(double number);

// Returns true if the value is an integer or a real.
bool prPdfValueIsNumber(const PrPdfValue* value);

// The value of an integer or a real, or zero for any other kind.
double prPdfValueNumber(const PrPdfValue* value);

// The bytes of a name, or the null view if the value is not a name.
PrStringView prPdfValueName(const PrPdfValue* value);

// Returns true if the value is the name `name`.
bool prPdfValueIsName(const PrPdfValue* value, PrStringView name);

// The bytes of a string, or the null view if the value is not a string.
PrByteView prPdfValueString(const PrPdfValue* value);

// Returns the value of `key` in a dictionary or in a stream's dictionary. Returns null if `dictionary` is neither, if
// it has no such key, or if the key's value is null, which a dictionary treats as absent (ISO 32000-2, 7.3.7). A
// reference is returned as it is, unresolved.
const PrPdfValue* PR_NULLABLE prPdfDictionaryFind(const PrPdfValue* dictionary, PrStringView key);

// Returns true if `a` and `b` are the same value: the same kind, and the same contents, compared in depth. A reference
// equals a reference to the same object, and a stream equals a stream with an equal dictionary and the same data.
// Integers and reals are different kinds, so 1 does not equal 1.0. How a string was written does not matter.
bool prPdfValueEquals(const PrPdfValue* a, const PrPdfValue* b);

// Appends the syntax of `value` to `out` (ISO 32000-2, 7.3): what a writer writes of it, and what a reader reads back
// as the same value. A real is written in the shortest decimal that reads back as it, without an exponent, and a real
// that is not finite is written as 0. A name is written with #xx for each byte that a name cannot hold as itself. A
// string is written as a literal string, or in hexadecimal if its flags say so. The value must not be a stream or
// contain one, since a stream is written only as an indirect object.
void prPdfValueWrite(const PrPdfValue* value, PrTextBuffer* out);

// ---------------------------------------------------------------------------------------------------------------------
// Builders

// Values built to be written, in storage that the builder owns: arrays and dictionaries built an item at a time, and
// copies of names and strings. Each begin opens a container inside the one that is open, and each end closes the
// innermost and returns it, to be added to the container around it or to be written. A value that the builder returns
// is valid until the builder is cleared or destroyed. One thread uses a builder at a time.
typedef struct PrPdfBuilder PrPdfBuilder;

// Creates an empty builder.
PrPdfBuilder* prPdfBuilderCreate(void);

// Frees the builder and every value that it returned.
void prPdfBuilderDestroy(PrPdfBuilder* PR_NULLABLE builder);

// Frees every value that the builder returned, keeping its storage. No container may be open.
void prPdfBuilderClear(PrPdfBuilder* builder);

// Open an array or a dictionary.
void prPdfBuilderBeginArray(PrPdfBuilder* builder);
void prPdfBuilderBeginDictionary(PrPdfBuilder* builder);

// Closes the innermost open container and returns it, with its items in the order that they were added.
PrPdfValue prPdfBuilderEnd(PrPdfBuilder* builder);

// Appends `value` to the open container, which is an array. What the value points to is not copied, so it must last as
// long as the container: a value that the builder returned, or storage of the caller's.
void prPdfBuilderAdd(PrPdfBuilder* builder, PrPdfValue value);

// Appends the entry of `key` and `value` to the open container, which is a dictionary that does not hold `key`. The
// builder copies the key, and not what the value points to, as prPdfBuilderAdd says.
void prPdfBuilderAddEntry(PrPdfBuilder* builder, PrStringView key, PrPdfValue value);

// Return a name or a string whose bytes are a copy of `name` or `bytes`.
PrPdfValue prPdfBuilderCopyName(PrPdfBuilder* builder, PrStringView name);
PrPdfValue prPdfBuilderCopyString(PrPdfBuilder* builder, PrByteView bytes);

// Returns the text string of `text`, encoded as prPdfTextEncode does. It is written as a literal string if its bytes
// are printable ASCII, and in hexadecimal otherwise.
PrPdfValue prPdfBuilderEncodeText(PrPdfBuilder* builder, PrStringView text);

// ---------------------------------------------------------------------------------------------------------------------
// Text strings

// Decodes a text string (ISO 32000-2, 7.9.2.2) to UTF-8: UTF-16BE if it starts with the byte order mark FE FF, UTF-8 if
// it starts with EF BB BF, and PDFDocEncoding otherwise. The language and country codes that an escape sequence of
// UTF-16BE or UTF-8 text marks (7.9.2.2.2) are removed, and every error decodes as U+FFFD. If the text is the bytes
// themselves, the result is a view of `bytes`. Otherwise it is appended to `out`, and the result is a view of what was
// appended.
PrStringView prPdfTextDecode(PrByteView bytes, PrRawString* out);

// Returns the bytes of a text string for `text`: PDFDocEncoding if it holds every code point of the text, and UTF-16BE
// with its byte order mark otherwise. A lone surrogate encodes as U+FFFD. The caller releases the result with
// prRawStringReset.
PrRawString prPdfTextEncode(PrStringView text);

// ---------------------------------------------------------------------------------------------------------------------
// Versions

// A version of PDF, as a file's header gives it (ISO 32000-2, 7.5.2).
typedef struct PrPdfVersion {
    uint8_t major;
    uint8_t minor;
} PrPdfVersion;

// ---------------------------------------------------------------------------------------------------------------------
// Diagnostics

// What a reader found that a file should not have, and recovered from, or did not support.
enum {
    PrPdfDiagnosticKind_EncryptionUnsupported, // a security handler or algorithm that the reader does not decrypt
    PrPdfDiagnosticKind_EncryptionDamaged,     // an encryption dictionary that lacks what its algorithm needs
    PrPdfDiagnosticKind_PasswordRequired,      // an encrypted file, or embedded file, that no password given opens
    PrPdfDiagnosticKind_DecryptDamaged,        // encrypted data of broken blocks or padding, of which what decrypts is
                                               // kept
    PrPdfDiagnosticKind_HeaderMissing,         // the file has no header, and is read as the latest version
    PrPdfDiagnosticKind_HeaderOffset,          // bytes precede the header, and the file's offsets count from it
    PrPdfDiagnosticKind_StartXrefMissing,      // the file does not end with the offset of its cross-reference data
    PrPdfDiagnosticKind_XrefDamaged,           // cross-reference data that does not parse, or a /Prev chain that loops
    PrPdfDiagnosticKind_XrefRebuilt,           // the cross-reference data was rebuilt by scanning the file
    PrPdfDiagnosticKind_ObjectMisplaced,       // an entry's offset holds another object or none
    PrPdfDiagnosticKind_ObjectDamaged,         // an object that does not parse whole, of which what parsed is kept
    PrPdfDiagnosticKind_ReferenceLoop,         // an object that resolution reached again while resolving it
    PrPdfDiagnosticKind_StreamLength,          // a stream whose /Length is missing or wrong, which ends at endstream
    PrPdfDiagnosticKind_ObjectStreamDamaged,   // an object stream whose objects cannot all be found
    PrPdfDiagnosticKind_RootMissing,           // no trailer names a catalog, and one was found by its type
    PrPdfDiagnosticKind_FilterDamaged,         // a stream whose data does not decode whole, of which what decoded is
                                               // kept
    PrPdfDiagnosticKind_FilterUnsupported,     // a stream whose filter the reader does not decode
    PrPdfDiagnosticKind_PageTreeDamaged,       // a page tree node that loops, or whose kids are not a tree of pages
    PrPdfDiagnosticKind_ContentDamaged,        // content whose syntax breaks, of which what parses is kept
    PrPdfDiagnosticKind_OperatorUnknown,       // a keyword that names no operator, outside a compatibility section
    PrPdfDiagnosticKind_OperandsWrong,         // an operator with too few operands, or operands of the wrong types
    PrPdfDiagnosticKind_NestingUnbalanced,     // a restore or an end of text or of marked content without its beginning
    PrPdfDiagnosticKind_ResourceMissing,       // a name that the resources in force do not define
    PrPdfDiagnosticKind_ResourceDamaged,       // a resource that is not what its use needs, drawn as far as it can be
    PrPdfDiagnosticKind_ResourceUnsupported,   // a resource of a kind that the interpreter does not draw
    PrPdfDiagnosticKind_Count,
};
typedef uint8_t PrPdfDiagnosticKind;

// Returns the name of `kind`, in lower case with words separated by hyphens, as "xref-rebuilt".
PrStringView prPdfDiagnosticKindName(PrPdfDiagnosticKind kind);

// One finding. The detail is text for a person, which says what was found and what was done.
typedef struct PrPdfDiagnostic {
    PrPdfDiagnosticKind kind;
    PrPdfReference object;      // the object concerned, or number kPrPdfObjectNone
    uint64_t offset;            // the byte offset concerned, or kPrPdfOffsetNone
    PrStringView detail;
} PrPdfDiagnostic;

// A list of diagnostics, in the order found. A list is used by one thread at a time.
typedef struct PrPdfDiagnostics PrPdfDiagnostics;

// Creates an empty list.
PrPdfDiagnostics* prPdfDiagnosticsCreate(void);

// Frees the list.
void prPdfDiagnosticsDestroy(PrPdfDiagnostics* PR_NULLABLE diagnostics);

// Empties the list, keeping its storage.
void prPdfDiagnosticsClear(PrPdfDiagnostics* diagnostics);

// Appends a copy of `diagnostic`, its detail included.
void prPdfDiagnosticsAdd(PrPdfDiagnostics* diagnostics, const PrPdfDiagnostic* diagnostic);

// Read the diagnostics by count and index. A diagnostic's detail is valid until the list is cleared or destroyed.
uint32_t prPdfDiagnosticCount(const PrPdfDiagnostics* diagnostics);
PrPdfDiagnostic prPdfDiagnostic(const PrPdfDiagnostics* diagnostics, uint32_t index);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
