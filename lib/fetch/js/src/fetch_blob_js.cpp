// Blob and File in lib/js (fetch_blob_js.h). A Blob's handle is its blob, which its wrapper holds a reference to, and a
// File is a Blob whose blob is a file. A blob is serializable (FileAPI/#blob-section): its bytes, type, and a file's
// name and modification time.

#include "fetch/js/src/fetch_blob_js.h"

#include "pr/byte_view.h"
#include "pr/count_of.h"
#include "pr/fetch_blob.h"
#include "pr/float.h"
#include "pr/js_binding.h"
#include "pr/js_class.h"
#include "pr/js_serialize.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/webidl_js_binding.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

const PrFetchBlob* blobOf(void* handle) {
    return static_cast<const PrFetchBlob*>(handle);
}

void blobRetain(void* handle) {
    prFetchBlobRetain(blobOf(handle));
}

void blobRelease(void* handle) {
    prFetchBlobRelease(blobOf(handle));
}

bool blobSerialize(PrJsRealm* realm, void* handle, PrJsSerialWriter* writer);
bool blobDeserialize(PrJsRealm* realm, PrJsSerialReader* reader, PrJsValue* out);

constexpr PrJsHostClass kBlobClass = {
    .name = "Blob",
    .retainFn = blobRetain,
    .releaseFn = blobRelease,
    .serializeFn = blobSerialize,
    .deserializeFn = blobDeserialize,
};

constexpr PrJsHostClass kFileClass = {
    .name = "File",
    .parent = &kBlobClass,
    .retainFn = blobRetain,
    .releaseFn = blobRelease,
    .serializeFn = blobSerialize,
    .deserializeFn = blobDeserialize,
};

PrJsValue text(PrJsRealm* realm, PrStringView value) {
    return prJsString(prJsRealmHeap(realm), value);
}

bool typeError(PrJsRealm* realm, PrStringView message) {
    return prJsThrowError(realm, PrJsErrorKind_TypeError, message);
}

// ---------------------------------------------------------------------------------------------------------------------
// Construction (FileAPI/#constructorBlob, FileAPI/#file-constructor)

// A part of a blob, as its constructor converted it: bytes, of a BufferSource or a Blob, which it copies, or a string,
// whose line endings the property bag may convert, which the current scope keeps.
struct Part {
    PrRawString bytes;
    PrStringView text;
    bool isText;
};

struct Parts {
    PrJsRealm* realm;
    RawArray<Part> items;

    void reset() {
        for (uint32_t i = 0; i < items.count; ++i)
            prRawStringReset(&items.data[i].bytes);
        items.reset();
    }
};

// A part of the sequence, a (BufferSource or Blob or USVString), converted as it is met (webidl/#es-sequence), since a
// later conversion may run script that changes an earlier part's buffer.
bool readPart(void* PR_NULLABLE context, PrJsValue value) {
    Parts* parts = static_cast<Parts*>(context);
    Part part = {.bytes = prRawStringNull(), .text = {}, .isText = false};
    PrByteView bytes = {};
    bool buffer = false;
    if (const PrFetchBlob* blob = prFetchJsBlobFromValue(value)) {
        part.bytes = prRawStringCopy(prStringFromBytes(prFetchBlobBytes(blob)));
    } else if (!webIdlJsUnionBufferSource(parts->realm, value, &bytes, &buffer)) {
        return false;
    } else if (buffer) {
        part.bytes = prRawStringCopy(prStringFromBytes(bytes));
    } else {
        if (!webIdlJsToUsvString(parts->realm, value, &part.text))
            return false;
        part.isText = true;
    }
    parts->items.push(part);
    return true;
}

// The members of a BlobPropertyBag (FileAPI/#dfn-BlobPropertyBag), read in the order of their names, and a
// FilePropertyBag's lastModified, which follows them.
struct Bag {
    PrStringView type;
    bool nativeEndings;
    bool hasLastModified;
    double lastModified;
};

bool readBag(PrJsRealm* realm, PrJsValue bag, bool file, Bag* out) {
    *out = {.type = "", .nativeEndings = false, .hasLastModified = false, .lastModified = 0};
    if (prJsValueIsUndefined(bag) || prJsValueIsNull(bag))
        return true;
    if (prJsValueObject(bag) == nullptr)
        return typeError(realm, "the options are not a dictionary");
    PrJsValue endings = prJsUndefined();
    if (!prJsValueProperty(realm, bag, "endings", &endings))
        return false;
    if (!prJsValueIsUndefined(endings)) {
        PrStringView name = {};
        if (!prJsValueToString(realm, endings, &name))
            return false;
        if (name != "transparent" && name != "native")
            return typeError(realm, "endings is neither transparent nor native");
        out->nativeEndings = name == "native";
    }
    PrJsValue type = prJsUndefined();
    if (!prJsValueProperty(realm, bag, "type", &type))
        return false;
    if (!prJsValueIsUndefined(type) && !prJsValueToString(realm, type, &out->type))
        return false;
    if (!file)
        return true;
    PrJsValue modified = prJsUndefined();
    if (!prJsValueProperty(realm, bag, "lastModified", &modified))
        return false;
    if (prJsValueIsUndefined(modified))
        return true;
    out->hasLastModified = true;
    return webIdlJsToInteger(realm, modified, 64, true, &out->lastModified);
}

// The bytes of the parts (FileAPI/#process-blob-parts), with each string's line endings converted if the bag asks.
PrRawString processParts(const Parts& parts, const Bag& bag) {
    PrTextBuffer bytes = {};
    for (uint32_t i = 0; i < parts.items.count; ++i) {
        const Part& part = parts.items.data[i];
        if (!part.isText) {
            prTextBufferAppend(&bytes, prRawStringView(&part.bytes));
        } else if (bag.nativeEndings) {
            PrRawString converted = prFetchBlobConvertLineEndings(part.text);
            prTextBufferAppend(&bytes, prRawStringView(&converted));
            prRawStringReset(&converted);
        } else {
            prTextBufferAppend(&bytes, part.text);
        }
    }
    PrRawString out = prRawStringCopy(prTextBufferView(&bytes));
    prTextBufferReset(&bytes);
    return out;
}

// Reads a constructor's parts, a sequence, which may be missing.
bool readParts(PrJsRealm* realm, PrJsValue value, bool required, Parts* out) {
    if (prJsValueIsUndefined(value) && !required)
        return true;
    return prJsValueSequence(realm, value, readPart, out);
}

// Blob(blobParts, options).
bool blobConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "Blob must be called with new");
    Parts parts = {.realm = realm, .items = {}};
    Bag bag = {};
    bool ok = readParts(realm, prJsCallArg(call, 0), false, &parts) && readBag(realm, prJsCallArg(call, 1), false, &bag);
    if (ok) {
        PrRawString bytes = processParts(parts, bag);
        const PrFetchBlob* blob = prFetchBlobCreate(prStringBytes(prRawStringView(&bytes)), bag.type);
        prRawStringReset(&bytes);
        ok = prJsCallReturn(call, prJsObjectValue(prFetchJsBlob(realm, blob)));
    }
    parts.reset();
    return ok;
}

// File(fileBits, fileName, options): a file made now, on the realm's clock, unless the options say when.
bool fileConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "File must be called with new");
    Parts parts = {.realm = realm, .items = {}};
    Bag bag = {};
    PrStringView name = {};
    bool ok = readParts(realm, prJsCallArg(call, 0), true, &parts) &&
        webIdlJsToUsvString(realm, prJsCallArg(call, 1), &name) && readBag(realm, prJsCallArg(call, 2), true, &bag);
    if (ok) {
        PrRawString bytes = processParts(parts, bag);
        double modified = bag.hasLastModified ? bag.lastModified : prJsRealmNow(realm);
        const PrFetchBlob* blob = prFetchBlobCreateFile(prStringBytes(prRawStringView(&bytes)), bag.type, name, modified);
        prRawStringReset(&bytes);
        ok = prJsCallReturn(call, prJsObjectValue(prFetchJsBlob(realm, blob)));
    }
    parts.reset();
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Members

const PrFetchBlob* PR_NULLABLE thisBlob(PrJsCall* call) {
    return static_cast<const PrFetchBlob*>(prJsCallThisHandle(call, &kBlobClass));
}

const PrFetchBlob* PR_NULLABLE thisFile(PrJsCall* call) {
    return static_cast<const PrFetchBlob*>(prJsCallThisHandle(call, &kFileClass));
}

bool blobSize(void* PR_NULLABLE, PrJsCall* call) {
    const PrFetchBlob* blob = thisBlob(call);
    return blob != nullptr && prJsCallReturn(call, prJsNumber(double(prFetchBlobBytes(blob).size)));
}

bool blobType(void* PR_NULLABLE, PrJsCall* call) {
    const PrFetchBlob* blob = thisBlob(call);
    return blob != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), prFetchBlobType(blob)));
}

// An optional [Clamp] long long position of slice() (webidl/#abstract-opdef-converttoint), or `fallback` for undefined.
bool readPosition(PrJsRealm* realm, PrJsValue value, int64_t fallback, int64_t* out) {
    *out = fallback;
    if (prJsValueIsUndefined(value))
        return true;
    double number = 0;
    if (!prJsValueToNumber(realm, value, &number))
        return false;
    constexpr double kLimit = 9007199254740991.0;
    if (prF64IsNan(number))
        number = 0;
    number = number < -kLimit ? -kLimit : number > kLimit ? kLimit : number;
    *out = int64_t(prF64RoundEven(number));
    return true;
}

// slice(start, end, contentType) (FileAPI/#dfn-slice).
bool blobSlice(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    const PrFetchBlob* blob = thisBlob(call);
    if (blob == nullptr)
        return false;
    int64_t start = 0;
    int64_t end = 0;
    PrStringView type = "";
    PrJsValue contentType = prJsCallArg(call, 2);
    if (!readPosition(realm, prJsCallArg(call, 0), 0, &start) ||
            !readPosition(realm, prJsCallArg(call, 1), int64_t(prFetchBlobBytes(blob).size), &end) ||
            (!prJsValueIsUndefined(contentType) && !prJsValueToString(realm, contentType, &type)))
        return false;
    return prJsCallReturn(call, prJsObjectValue(prFetchJsBlob(realm, prFetchBlobSlice(blob, start, end, type))));
}

enum {
    Reading_Text,
    Reading_ArrayBuffer,
    Reading_Bytes,
};
typedef uint8_t Reading;

// text(), arrayBuffer() and bytes() (FileAPI/#text-method-algo): a blob's bytes are all here, so each promise settles
// at once. A receiver that is no Blob rejects the promise, as a promise-returning operation's exceptions do.
template <Reading How>
bool blobRead(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsObject* promise = prJsObjectCreatePromise(realm);
    const PrFetchBlob* blob = thisBlob(call);
    if (blob == nullptr) {
        prJsPromiseReject(realm, promise, prJsExceptionTake(heap));
        return prJsCallReturn(call, prJsObjectValue(promise));
    }
    PrByteView bytes = prFetchBlobBytes(blob);
    PrJsValue value = prJsUndefined();
    if (How == Reading_ArrayBuffer) {
        value = prJsObjectValue(prJsObjectCreateArrayBuffer(realm, bytes));
    } else if (How == Reading_Bytes) {
        value = prJsObjectValue(prJsObjectCreateTypedArray(realm, PrJsTypedArrayType_Uint8, bytes));
    } else {
        // UTF-8 decode (encoding/#utf-8-decode): without a byte order mark, and U+FFFD for each ill-formed subpart.
        PrStringView view = prStringFromBytes(bytes);
        if (view.size >= 3 && prStringStartsWith(view, "\xEF\xBB\xBF"))
            view = {view.data + 3, view.size - 3};
        PrTextBuffer decoded = {};
        prTextBufferAppendUtf8(&decoded, view);
        value = text(realm, prTextBufferView(&decoded));
        prTextBufferReset(&decoded);
    }
    prJsPromiseResolve(realm, promise, value);
    return prJsCallReturn(call, prJsObjectValue(promise));
}

bool fileName(void* PR_NULLABLE, PrJsCall* call) {
    const PrFetchBlob* blob = thisFile(call);
    return blob != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), prFetchBlobFileName(blob)));
}

bool fileLastModified(void* PR_NULLABLE, PrJsCall* call) {
    const PrFetchBlob* blob = thisFile(call);
    return blob != nullptr && prJsCallReturn(call, prJsNumber(prFetchBlobFileLastModified(blob)));
}

// webkitRelativePath (entries-api/#dom-file-webkitrelativepath): a file that no directory upload made has none.
bool fileRelativePath(void* PR_NULLABLE, PrJsCall* call) {
    return thisFile(call) != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), ""));
}

constexpr PrJsMember kBlobMembers[] = {
    jsAttribute("size", blobSize),
    jsAttribute("type", blobType),
    jsOperation("slice", 0, blobSlice),
    jsOperation("text", 0, blobRead<Reading_Text>),
    jsOperation("arrayBuffer", 0, blobRead<Reading_ArrayBuffer>),
    jsOperation("bytes", 0, blobRead<Reading_Bytes>),
};

constexpr PrJsMember kFileMembers[] = {
    jsAttribute("name", fileName),
    jsAttribute("lastModified", fileLastModified),
    jsAttribute("webkitRelativePath", fileRelativePath),
};

// ---------------------------------------------------------------------------------------------------------------------
// Serialization (FileAPI/#blob-section, FileAPI/#file-section)

// Whether the blob is a file, its type and bytes, and a file's name and modification time.
bool blobSerialize(PrJsRealm*, void* handle, PrJsSerialWriter* writer) {
    const PrFetchBlob* blob = blobOf(handle);
    bool file = prFetchBlobIsFile(blob);
    prJsSerialWriteU32(writer, file ? 1 : 0);
    prJsSerialWriteText(writer, prFetchBlobType(blob));
    prJsSerialWriteText(writer, prStringFromBytes(prFetchBlobBytes(blob)));
    if (file) {
        prJsSerialWriteText(writer, prFetchBlobFileName(blob));
        prJsSerialWriteF64(writer, prFetchBlobFileLastModified(blob));
    }
    return true;
}

bool blobDeserialize(PrJsRealm* realm, PrJsSerialReader* reader, PrJsValue* out) {
    uint32_t file = 0;
    PrStringView type = {};
    PrStringView bytes = {};
    PrStringView name = {};
    double modified = 0;
    if (!prJsSerialReadU32(reader, &file) || !prJsSerialReadText(reader, &type) || !prJsSerialReadText(reader, &bytes) ||
            (file != 0 && (!prJsSerialReadText(reader, &name) || !prJsSerialReadF64(reader, &modified))))
        return typeError(realm, "the serialized blob is malformed");
    const PrFetchBlob* blob = nullptr;
    if (file != 0)
        blob = prFetchBlobCreateFile(prStringBytes(bytes), type, name, modified);
    else
        blob = prFetchBlobCreate(prStringBytes(bytes), type);
    *out = prJsObjectValue(prFetchJsBlob(realm, blob));
    return true;
}

} // namespace

void fetchJsDefineBlobs(PrJsRealm* realm) {
    const PrJsClassDesc blob = {
        .name = "Blob",
        .hostClass = &kBlobClass,
        .constructor = blobConstruct,
        .members = kBlobMembers,
        .memberCount = countOf(kBlobMembers),
    };
    prJsRealmDefineClass(realm, &blob, nullptr);
    const PrJsClassDesc file = {
        .name = "File",
        .parent = "Blob",
        .hostClass = &kFileClass,
        .constructor = fileConstruct,
        .length = 2,
        .members = kFileMembers,
        .memberCount = countOf(kFileMembers),
    };
    prJsRealmDefineClass(realm, &file, nullptr);
}

} // namespace pr_impl

using namespace pr_impl;

const PrFetchBlob* PR_NULLABLE prFetchJsBlobFromValue(PrJsValue value) {
    return static_cast<const PrFetchBlob*>(prJsValueHandle(value, &kBlobClass));
}

PrJsObject* prFetchJsBlob(PrJsRealm* realm, const PrFetchBlob* blob) {
    const PrJsHostClass* hostClass = prFetchBlobIsFile(blob) ? &kFileClass : &kBlobClass;
    PrJsObject* wrapper = prJsWrap(realm, hostClass, const_cast<PrFetchBlob*>(blob));
    prFetchBlobRelease(blob);
    return wrapper;
}

PR_ASSUME_NONNULL_END
