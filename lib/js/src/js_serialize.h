// The state of a structured serialization and deserialization (pr/js_serialize.h), which a platform object's class
// writes to and reads from through its handles.

#pragma once

#include "pr/js_serialize.h"
#include "pr/raw_array.h"
#include "pr/text_buffer.h"

#include "js/src/js_heap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A serialization in progress: its bytes, and the objects that it has met, each to its number (the memory of
// html/#structuredserializeinternal).
struct JsSerialWriter {
    JsRealm* realm;
    PrTextBuffer out;
    JsHashTable memory;
    uint32_t count;
    uint32_t depth;
    PrJsSerializeStatus status;
};

// A deserialization in progress: the bytes and where it reads, and the objects that it has made, by number. Each object
// is in the current scope.
struct JsSerialReader {
    JsRealm* realm;
    PrStringView bytes;
    size_t at;
    RawArray<JsObject*> objects;
};

} // namespace pr_impl

PR_ASSUME_NONNULL_END
