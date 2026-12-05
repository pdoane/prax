// JSON: text read into a document of values, and text written from values.

#pragma once

#include "pr/base.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The values read from one JSON text. A document holds its values in document order, so the root is value 0. An array
// or object is followed by its contents, and an object holds each member as a key string followed by the member's
// value. Strings are unescaped into the document, which does not refer to the text it read.
typedef struct PrJson PrJson;

// A value of a document, by its position in document order.
typedef uint32_t PrJsonValueIndex;

// The index that a lookup returns when there is no such value.
PR_CONSTANT PrJsonValueIndex kPrJsonMissing = 0xffffffffu;

// How deep arrays and objects may nest.
enum { kPrJsonMaxDepth = 1024 };

// The kinds of JSON value.
enum {
    PrJsonKind_Null,
    PrJsonKind_False,
    PrJsonKind_True,
    PrJsonKind_Number,
    PrJsonKind_String,
    PrJsonKind_Array,
    PrJsonKind_Object,
};
typedef uint8_t PrJsonKind;

// Creates an empty document, or frees one.
PrJson* prJsonCreate(void);
void prJsonDestroy(PrJson* PR_NULLABLE document);

// Reads the JSON in `text` into the document, replacing what it held and keeping its storage. `text` is UTF-8 with an
// optional byte order mark, and text that is not well-formed UTF-8 is not JSON. An escaped lone surrogate reads as
// U+FFFD. Returns false if the text is not JSON or nests deeper than kPrJsonMaxDepth, leaves the document empty, and
// writes to `*errorAt` the byte offset where reading stopped.
bool prJsonParse(PrJson* document, PrStringView text, size_t* PR_NULLABLE errorAt);

// Reads the JSON in `text` as prJsonParse does, where `text` is WTF-8, as JSON.parse reads a string of code units: a
// lone surrogate, written or escaped, is a lone surrogate of a string's WTF-8, and a byte order mark is not skipped.
// Arrays and objects may nest `maxDepth` deep, as a caller that walks the document without recursing allows them to.
bool prJsonParseWtf8(PrJson* document, PrStringView text, uint32_t maxDepth, size_t* PR_NULLABLE errorAt);

// Where a value was in the text that its document was read from: the offset of its first byte and its size in bytes.
typedef struct PrJsonSpan {
    uint32_t offset;
    uint32_t size;
} PrJsonSpan;

// Returns the span of the text that the value at `index` was read from, an array's or an object's from its bracket to
// the one that closes it, or an empty span at offset 0 if `index` is past the end of the document.
PrJsonSpan prJsonSource(const PrJson* document, PrJsonValueIndex index);

// Returns the number of values in the document, at any depth. An empty document has none.
uint32_t prJsonValueCount(const PrJson* document);

// Returns the kind of the value at `index`, or PrJsonKind_Null if `index` is past the end of the document.
PrJsonKind prJsonKind(const PrJson* document, PrJsonValueIndex index);

// Returns the index of the value after the one at `index`, skipping everything that value contains.
PrJsonValueIndex prJsonNext(const PrJson* document, PrJsonValueIndex index);

// Returns the bytes of the string at `index`, valid until the document changes, or the null view if that value is not a
// string. An empty string is the empty view.
PrStringView prJsonString(const PrJson* document, PrJsonValueIndex index);

// Returns the number at `index`, or `fallback` if that value is not a number. True and false read as 1 and 0.
double prJsonNumber(const PrJson* document, PrJsonValueIndex index, double fallback);

// Returns the number of elements of the array or members of the object at `index`, or zero for any other value.
uint32_t prJsonCount(const PrJson* document, PrJsonValueIndex index);

// Returns the index of the value of the member named `key` in the object at `object`, or of the last such member if
// there are several. Returns kPrJsonMissing if there is none, or if the value at `object` is not an object.
PrJsonValueIndex prJsonMember(const PrJson* document, PrJsonValueIndex object, PrStringView key);

// Returns the index of element `at` of the array at `array`. Returns kPrJsonMissing if `at` is past the end, or if the
// value at `array` is not an array.
PrJsonValueIndex prJsonElement(const PrJson* document, PrJsonValueIndex array, uint32_t at);

// Return the index of the first element or member key of the array or object at `container`, and of the one after
// `index`. They return kPrJsonMissing if there is none. The value of a member is at the index after its key.
//
//     for (PrJsonValueIndex i = prJsonFirst(d, a); i != kPrJsonMissing; i = prJsonAfter(d, a, i))
PrJsonValueIndex prJsonFirst(const PrJson* document, PrJsonValueIndex container);
PrJsonValueIndex prJsonAfter(const PrJson* document, PrJsonValueIndex container, PrJsonValueIndex index);

// ---------------------------------------------------------------------------------------------------------------------
// Writers

// JSON text written one value at a time, in document order. A writer places the separators itself: the caller appends
// each value, and each key before an object's member, and ends each array and object that it begins. The text is
// compact, with no space between tokens, unless the writer has an indent.
typedef struct PrJsonWriter PrJsonWriter;

// Creates an empty writer, or frees one.
PrJsonWriter* prJsonWriterCreate(void);
void prJsonWriterDestroy(PrJsonWriter* PR_NULLABLE writer);

// Empties the writer's text, keeping its storage and its indent, so that it writes a new document.
void prJsonWriterClear(PrJsonWriter* writer);

// Sets the text that indents each level of the writer's arrays and objects, as JSON.stringify's gap does. With an
// indent, each element and member is on a line of its own, after the indent once for each container around it, and a
// key is followed by a space. A container with nothing in it stays on its line. An empty indent writes compact text.
void prJsonWriterSetIndent(PrJsonWriter* writer, PrStringView indent);

// Begin or end an array or an object. An end must match the innermost container that is open.
void prJsonWriterBeginArray(PrJsonWriter* writer);
void prJsonWriterEndArray(PrJsonWriter* writer);
void prJsonWriterBeginObject(PrJsonWriter* writer);
void prJsonWriterEndObject(PrJsonWriter* writer);

// Appends the key of the next member of the innermost open object, which must be an object that is not waiting for a
// member's value.
void prJsonWriterKey(PrJsonWriter* writer, PrStringView key);

// Append a value: an array's next element, the value of the member whose key was appended last, or the document's root.
// A string escapes the quote, the backslash, the control characters and each lone surrogate, as JSON.stringify does,
// and replaces an ill-formed sequence with U+FFFD. A number is written in its shortest form that reads back to the same
// double, and a NaN or an infinity, which JSON cannot represent, as null.
void prJsonWriterString(PrJsonWriter* writer, PrStringView value);
void prJsonWriterNumber(PrJsonWriter* writer, double value);
void prJsonWriterBool(PrJsonWriter* writer, bool value);
void prJsonWriterNull(PrJsonWriter* writer);

// Appends a value as `text`, which must be the JSON text of one value, as JSON.rawJSON's is.
void prJsonWriterRaw(PrJsonWriter* writer, PrStringView text);

// Appends a copy of the value at `index` in `document`, with everything that it contains.
void prJsonWriterValue(PrJsonWriter* writer, const PrJson* document, PrJsonValueIndex index);

// Returns the text written so far, valid until the writer changes. The text is a complete document once the root is
// written and every container is ended.
PrStringView prJsonWriterText(const PrJsonWriter* writer);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
