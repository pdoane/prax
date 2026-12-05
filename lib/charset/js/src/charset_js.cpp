// The Encoding Standard's TextDecoder and TextEncoder in lib/js. A wrapper owns its handle, which holds a decoder's
// state, and nothing for an encoder, whose handle only gives each encoder an identity of its own.
//
// encoding - https://encoding.spec.whatwg.org/

#include "pr/charset_js.h"

#include "pr/alloc.h"
#include "pr/charset.h"
#include "pr/count_of.h"
#include "pr/js_binding.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/text_buffer.h"
#include "pr/utf8.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

// A TextDecoder's decoder, and its do not flush flag (encoding/#textdecoder-do-not-flush-flag). The decoder's charset
// and flags are the decoder's encoding, fatal and ignoreBOM.
struct TextDecoder {
    PrCharsetDecoder decoder;
    bool doNotFlush;
};

struct TextEncoder {
    uint8_t unused;
};

void freeHandle(void* handle) {
    prMemoryFree(handle);
}

constexpr PrJsHostClass kDecoderClass = {.name = "TextDecoder", .releaseFn = freeHandle};
constexpr PrJsHostClass kEncoderClass = {.name = "TextEncoder", .releaseFn = freeHandle};

bool typeError(PrJsCall* call, PrStringView message) {
    return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, message);
}

// A member of a dictionary, as a boolean: false if the dictionary is undefined or null, or has no such member. Any
// other value that is not an object is no dictionary.
bool dictionaryBool(PrJsCall* call, PrJsValue dictionary, PrStringView name, bool* out) {
    *out = false;
    if (prJsValueIsUndefined(dictionary) || prJsValueIsNull(dictionary))
        return true;
    if (prJsValueObject(dictionary) == nullptr)
        return typeError(call, "the options are not an object");
    PrJsValue value = prJsUndefined();
    if (!prJsValueProperty(prJsCallRealm(call), dictionary, name, &value))
        return false;
    *out = prJsValueToBoolean(value);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// TextDecoder (encoding/#interface-textdecoder)

TextDecoder* PR_NULLABLE thisDecoder(PrJsCall* call) {
    return static_cast<TextDecoder*>(prJsCallThisHandle(call, &kDecoderClass));
}

// encoding/#dom-textdecoder
bool decoderConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(call, "TextDecoder must be called with new");
    PrStringView label = "utf-8";
    if (!prJsValueIsUndefined(prJsCallArg(call, 0)) && !prJsValueToString(realm, prJsCallArg(call, 0), &label))
        return false;
    bool fatal = false;
    bool ignoreBom = false;
    PrJsValue options = prJsCallArg(call, 1);
    if (!dictionaryBool(call, options, "fatal", &fatal) || !dictionaryBool(call, options, "ignoreBOM", &ignoreBom))
        return false;
    PrCharset charset = prCharsetFromLabel(label);
    if (charset == PrCharset_None || charset == PrCharset_Replacement)
        return prJsThrowError(realm, PrJsErrorKind_RangeError, "the encoding label is invalid");
    PrCharsetDecoderFlags flags = (fatal ? PrCharsetDecoderFlag_Fatal : 0) | (ignoreBom ? PrCharsetDecoderFlag_KeepBom : 0);
    TextDecoder* decoder = allocZeroed<TextDecoder>();
    decoder->decoder = prCharsetDecoderMake(charset, flags);
    return prJsCallReturn(call, prJsObjectValue(prJsWrap(realm, &kDecoderClass, decoder)));
}

// encoding/#dom-textdecoder-decode
bool decoderDecode(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    TextDecoder* decoder = thisDecoder(call);
    if (decoder == nullptr)
        return false;
    // The arguments convert in order, and then the bytes are copied (encoding/#dom-textdecoder-decode), so that the
    // options' getters see, and can detach or resize, the buffer that the bytes come from.
    PrByteView bytes = {};
    PrJsValue input = prJsCallArg(call, 0);
    if (!prJsValueIsUndefined(input) && !prJsValueBytes(input, true, &bytes))
        return typeError(call, "the input is not an ArrayBuffer or an ArrayBufferView");
    bool stream = false;
    if (!dictionaryBool(call, prJsCallArg(call, 1), "stream", &stream))
        return false;
    bytes = {};
    if (!prJsValueIsUndefined(input))
        prJsValueBytes(input, true, &bytes);
    // Each byte decodes to a unit at most, so input no longer than a string can be decodes to one.
    if (bytes.size > prJsHeapLimits(prJsRealmHeap(prJsCallRealm(call))).maxStringLength)
        return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_RangeError, "the input is too long to decode");
    if (!decoder->doNotFlush)
        decoder->decoder = prCharsetDecoderMake(decoder->decoder.charset, decoder->decoder.flags);
    decoder->doNotFlush = stream;
    PrTextBuffer text = {};
    prTextBufferResize(&text, prCharsetDecodeMaxSize(&decoder->decoder, bytes.size));
    size_t written = 0;
    PrStringView source = {reinterpret_cast<const char*>(bytes.data), bytes.size};
    bool decoded = prCharsetDecode(&decoder->decoder, source, stream ? PrCharsetInput_Partial : PrCharsetInput_Final,
        text.data, &written);
    bool ok = false;
    if (decoded)
        ok = prJsCallReturn(call, prJsString(prJsRealmHeap(prJsCallRealm(call)), {text.data, written}));
    else
        ok = typeError(call, "the encoded data is not valid");
    prTextBufferReset(&text);
    return ok;
}

// encoding/#dom-textdecoder-encoding: the name of the decoder's charset in lowercase.
bool decoderEncoding(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    TextDecoder* decoder = thisDecoder(call);
    if (decoder == nullptr)
        return false;
    PrTextBuffer name = {};
    prTextBufferAppend(&name, prCharsetName(decoder->decoder.charset));
    prTextBufferAsciiLower(&name);
    PrJsValue value = prJsString(prJsRealmHeap(prJsCallRealm(call)), {name.data, name.size});
    prTextBufferReset(&name);
    return prJsCallReturn(call, value);
}

// encoding/#dom-textdecoder-fatal and encoding/#dom-textdecoder-ignorebom: the decoder's flag `Flag`.
template <PrCharsetDecoderFlags Flag>
bool decoderFlag(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    TextDecoder* decoder = thisDecoder(call);
    return decoder != nullptr && prJsCallReturn(call, prJsBool((decoder->decoder.flags & Flag) != 0));
}

// ---------------------------------------------------------------------------------------------------------------------
// TextEncoder (encoding/#interface-textencoder)

bool isEncoder(PrJsCall* call) {
    return prJsCallThisHandle(call, &kEncoderClass) != nullptr;
}

// encoding/#dom-textencoder
bool encoderConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    if (!prJsCallIsConstruct(call))
        return typeError(call, "TextEncoder must be called with new");
    return prJsCallReturn(call,
        prJsObjectValue(prJsWrap(prJsCallRealm(call), &kEncoderClass, allocZeroed<TextEncoder>())));
}

// encoding/#dom-textencoder-encoding
bool encoderEncoding(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return isEncoder(call) && prJsCallReturn(call, prJsString(prJsRealmHeap(prJsCallRealm(call)), "utf-8"));
}

// encoding/#dom-textencoder-encode. The input reads as a USVString, whose WTF-8 is its UTF-8 once each lone surrogate
// is U+FFFD.
bool encoderEncode(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    if (!isEncoder(call))
        return false;
    PrStringView text = "";
    if (!prJsValueIsUndefined(prJsCallArg(call, 0)) && !prJsValueToString(realm, prJsCallArg(call, 0), &text))
        return false;
    PrTextBuffer scratch = {};
    PrStringView utf8 = prTextBufferUtf8FromWtf8(&scratch, text);
    PrByteView bytes = {reinterpret_cast<const uint8_t*>(utf8.data), utf8.size};
    PrJsObject* array = prJsObjectCreateTypedArray(realm, PrJsTypedArrayType_Uint8, bytes);
    prTextBufferReset(&scratch);
    return prJsCallReturn(call, prJsObjectValue(array));
}

// encoding/#dom-textencoder-encodeinto. Writes the code points of the source that fit in the destination whole, and
// returns how many UTF-16 code units of the source it read and how many bytes it wrote.
bool encoderEncodeInto(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView text = {};
    if (!isEncoder(call) || !prJsValueToString(realm, prJsCallArg(call, 0), &text))
        return false;
    uint8_t* destination = nullptr;
    size_t capacity = 0;
    PrJsTypedArrayType type = 0;
    if (!prJsTypedArrayType(prJsCallArg(call, 1), &type) || type != PrJsTypedArrayType_Uint8 ||
            !prJsTypedArrayBytes(prJsCallArg(call, 1), &destination, &capacity))
        return typeError(call, "the destination is not a Uint8Array");
    double read = 0;
    size_t written = 0;
    for (size_t at = 0; at < text.size;) {
        uint32_t codePoint = 0;
        uint32_t width = prWtf8DecodeScalar(text, at, &codePoint);
        char bytes[kPrUtf8MaxBytes];
        uint32_t size = prUtf8Encode(codePoint, bytes);
        if (written + size > capacity)
            break;
        prMemCopy(destination + written, bytes, size);
        written += size;
        at += width;
        read += codePoint > 0xffff ? 2 : 1;
    }
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsObject* object = prJsObjectCreateInheriting(heap, prJsRealmObjectPrototype(realm));
    prJsObjectDefine(heap, object, "read", prJsNumber(read), PrJsAttribute_All);
    prJsObjectDefine(heap, object, "written", prJsNumber(double(written)), PrJsAttribute_All);
    return prJsCallReturn(call, prJsObjectValue(object));
}

constexpr PrJsMember kDecoderMembers[] = {
    jsAttribute("encoding", decoderEncoding),
    jsAttribute("fatal", decoderFlag<PrCharsetDecoderFlag_Fatal>),
    jsAttribute("ignoreBOM", decoderFlag<PrCharsetDecoderFlag_KeepBom>),
    jsOperation("decode", 0, decoderDecode),
};

constexpr PrJsMember kEncoderMembers[] = {
    jsAttribute("encoding", encoderEncoding),
    jsOperation("encode", 0, encoderEncode),
    jsOperation("encodeInto", 2, encoderEncodeInto),
};

constexpr PrJsClassDesc kInterfaces[] = {
    {
        .name = "TextDecoder",
        .hostClass = &kDecoderClass,
        .constructor = decoderConstruct,
        .members = kDecoderMembers,
        .memberCount = countOf(kDecoderMembers),
    },
    {
        .name = "TextEncoder",
        .hostClass = &kEncoderClass,
        .constructor = encoderConstruct,
        .members = kEncoderMembers,
        .memberCount = countOf(kEncoderMembers),
    },
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prCharsetJsBind(PrJsRealm* realm) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    uint32_t scope = prJsScopeBegin(heap);
    for (const PrJsClassDesc& interface : kInterfaces)
        prJsRealmDefineClass(realm, &interface, nullptr);
    prJsScopeEnd(heap, scope);
}

PR_ASSUME_NONNULL_END
