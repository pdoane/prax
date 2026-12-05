// Structured serialization (html/#safe-passing-of-structured-data): values as bytes that any realm of the heap reads
// back as copies, and the state of the platform objects that hosts make serializable (PrJsHostClass::serializeFn).
//
// html - https://html.spec.whatwg.org/multipage/structured-data.html

#pragma once

#include "pr/js.h"
#include "pr/raw_string.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// How a serialization ends: with its bytes, with an exception that script threw pending, such as a getter's, or at a
// value that is not serializable, which throws nothing, so that the host throws its DataCloneError.
enum {
    PrJsSerializeStatus_Ok,
    PrJsSerializeStatus_Threw,
    PrJsSerializeStatus_NotSerializable,
};
typedef uint8_t PrJsSerializeStatus;

// StructuredSerializeWithTransfer (html/#structuredserializewithtransfer): writes `value` to `out` as bytes that any
// realm of the heap reads back with prJsDeserialize. `transfer` lists ArrayBuffers and transferable platform objects
// (PrJsHostClass::transferableFn), each once. The bytes keep a copy of each ArrayBuffer, which a serialization that
// succeeds then detaches. A platform object is kept by its place among the platform objects of `transfer`: once the
// serialization succeeds, the host runs their transfer steps (html/#transfer-steps), and gives what they become to
// prJsDeserialize, in the same order. A transfer of anything else, of a detached buffer, or of an object twice is not
// serializable. The bytes keep a serializable platform object's state as its class writes it.
PrJsSerializeStatus prJsSerialize(PrJsRealm* realm, PrJsValue value, const PrJsValue* PR_NULLABLE transfer,
    uint32_t transferCount, PrRawString* out);

// StructuredDeserializeWithTransfer (html/#structureddeserializewithtransfer): the value that `bytes` hold, made anew
// in `realm`, in the current scope. `transferred` holds what the platform objects that the serialization transferred
// became in `realm` (html/#transfer-receiving-steps), as many as it transferred, which stand for them in the value.
// Returns false after throwing, as a platform object's deserialization may, and a TypeError for bytes that do not match
// `transferred`.
bool prJsDeserialize(PrJsRealm* realm, PrStringView bytes, const PrJsValue* PR_NULLABLE transferred,
    uint32_t transferredCount, PrJsValue* out);

// Write a platform object's state, and read it back in the same order. A read past what was written returns false.
void prJsSerialWriteU32(PrJsSerialWriter* writer, uint32_t value);
void prJsSerialWriteF64(PrJsSerialWriter* writer, double value);
void prJsSerialWriteText(PrJsSerialWriter* writer, PrStringView text);
bool prJsSerialReadU32(PrJsSerialReader* reader, uint32_t* out);
bool prJsSerialReadF64(PrJsSerialReader* reader, double* out);

// Reads text, which stays valid while the deserialization runs.
bool prJsSerialReadText(PrJsSerialReader* reader, PrStringView* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
