// Uint8Array's base64 and hex (js_base64.h). A string decodes to bytes that the decoder gathers, as many as fit, and
// stops at the first error, which a method throws after it writes the bytes decoded before it. Only ASCII decodes, so a
// position in a string's bytes up to an error is its position in code units.
//
// ecma262 - https://tc39.es/ecma262/

#include "js/src/js_base64.h"

#include "pr/raw_array.h"

#include "js/src/js_interp.h"
#include "js/src/js_object.h"
#include "js/src/js_typed_array.h"

namespace pr_impl {

namespace {

constexpr char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr char kBase64Url[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

// What a decode gives: the units it read, through its last whole chunk, the bytes, and whether it stopped at a
// SyntaxError.
struct Decoded {
    size_t read;
    RawArray<uint8_t> bytes;
    bool error;
};

// The last chunk's handling (ecma262/#sec-frombase64).
enum {
    LastChunk_Loose,
    LastChunk_Strict,
    LastChunk_StopBeforePartial,
};
typedef uint8_t LastChunk;

bool result(JsCallInfo* call, PrJsValue value) {
    call->result = value;
    return true;
}

bool syntaxError(JsRealm* realm) {
    return jsThrow(realm, PrJsErrorKind_SyntaxError, "the string is not valid base64 or hex");
}

// SkipAsciiWhitespace (ecma262/#sec-skipasciiwhitespace).
size_t skipWhitespace(PrStringView text, size_t index) {
    while (index < text.size) {
        char c = text.data[index];
        if (c != '\t' && c != '\n' && c != '\f' && c != '\r' && c != ' ')
            break;
        ++index;
    }
    return index;
}

// The value of a character of the standard alphabet, or -1.
int base64Value(char c) {
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == '/')
        return 63;
    return -1;
}

// DecodeFullLengthBase64Chunk (ecma262/#sec-decodefulllengthbase64chunk) of the values of `count` characters, of which
// the missing ones are 0, appending the first `count - 1` bytes, which DecodeFinalBase64Chunk
// (ecma262/#sec-decodefinalbase64chunk) keeps of a partial chunk. A strict decode refuses a partial chunk whose dropped
// bits are not 0.
bool decodeChunk(const int* values, uint32_t count, bool strict, RawArray<uint8_t>* out) {
    uint32_t bits = 0;
    for (uint32_t i = 0; i < 4; ++i)
        bits = (bits << 6) | uint32_t(i < count ? values[i] : 0);
    uint8_t bytes[3] = {uint8_t(bits >> 16), uint8_t(bits >> 8), uint8_t(bits)};
    uint32_t kept = count - 1;
    if (strict && kept < 3 && bytes[kept] != 0)
        return false;
    for (uint32_t i = 0; i < kept; ++i)
        out->push(bytes[i]);
    return true;
}

// FromBase64 (ecma262/#sec-frombase64): decodes at most `maxLength` bytes.
Decoded fromBase64(PrStringView text, bool url, LastChunk lastChunk, size_t maxLength) {
    Decoded decoded = {.read = 0, .bytes = {}, .error = false};
    if (maxLength == 0)
        return decoded;
    int chunk[4] = {};
    uint32_t chunkLength = 0;
    size_t index = 0;
    for (;;) {
        index = skipWhitespace(text, index);
        if (index == text.size) {
            if (chunkLength > 0) {
                if (lastChunk == LastChunk_StopBeforePartial)
                    return decoded;
                if (lastChunk == LastChunk_Strict || chunkLength == 1) {
                    decoded.error = true;
                    return decoded;
                }
                decodeChunk(chunk, chunkLength, false, &decoded.bytes);
            }
            decoded.read = text.size;
            return decoded;
        }
        char c = text.data[index++];
        if (c == '=') {
            if (chunkLength < 2) {
                decoded.error = true;
                return decoded;
            }
            index = skipWhitespace(text, index);
            if (chunkLength == 2) {
                if (index == text.size) {
                    decoded.error = lastChunk != LastChunk_StopBeforePartial;
                    return decoded;
                }
                if (text.data[index] == '=')
                    index = skipWhitespace(text, index + 1);
            }
            if (index < text.size || !decodeChunk(chunk, chunkLength, lastChunk == LastChunk_Strict, &decoded.bytes)) {
                decoded.error = true;
                return decoded;
            }
            decoded.read = text.size;
            return decoded;
        }
        if (url) {
            if (c == '+' || c == '/')
                c = 0;
            else if (c == '-')
                c = '+';
            else if (c == '_')
                c = '/';
        }
        int value = base64Value(c);
        if (value < 0) {
            decoded.error = true;
            return decoded;
        }
        // A chunk that would decode past the bytes asked for is left unread.
        size_t remaining = maxLength - decoded.bytes.count;
        if ((remaining == 1 && chunkLength == 2) || (remaining == 2 && chunkLength == 3))
            return decoded;
        chunk[chunkLength++] = value;
        if (chunkLength == 4) {
            decodeChunk(chunk, 4, false, &decoded.bytes);
            chunkLength = 0;
            decoded.read = index;
            if (decoded.bytes.count == maxLength)
                return decoded;
        }
    }
}

int hexValue(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// FromHex (ecma262/#sec-fromhex): decodes at most `maxLength` bytes of a string of `units` code units.
Decoded fromHex(PrStringView text, uint32_t units, size_t maxLength) {
    Decoded decoded = {.read = 0, .bytes = {}, .error = units % 2 != 0};
    while (!decoded.error && decoded.read < units && decoded.bytes.count < maxLength) {
        // ParseHexOctet (ecma262/#sec-parsehexoctet).
        int high = hexValue(text.data[decoded.read]);
        int low = hexValue(text.data[decoded.read + 1]);
        if (high < 0 || low < 0) {
            decoded.error = true;
            break;
        }
        decoded.read += 2;
        decoded.bytes.push(uint8_t(high * 16 + low));
    }
    return decoded;
}

// GetOptionsObject (ecma262/#sec-getoptionsobject): the options, or none.
bool optionsOf(JsRealm* realm, PrJsValue value, PrJsValue* out) {
    if (!jsIsUndefined(value) && jsObjectOf(value) == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the options are not an object");
    *out = value;
    return true;
}

// An option that is one of `names`, by its index, or `fallback` if it is undefined.
bool option(JsRealm* realm, PrJsValue options, PrStringView name, const PrStringView* names, uint32_t count,
        uint32_t fallback, uint32_t* out) {
    *out = fallback;
    PrJsValue value = kJsUndefined;
    if (!jsIsUndefined(options) && !jsGetNamed(realm, options, name, &value))
        return false;
    if (jsIsUndefined(value))
        return true;
    if (JsString* string = jsStringOf(value)) {
        for (uint32_t i = 0; i < count; ++i) {
            if (jsStringView(string) == names[i]) {
                *out = i;
                return true;
            }
        }
    }
    return jsThrow(realm, PrJsErrorKind_TypeError, "the option is not one of its values");
}

constexpr PrStringView kAlphabets[] = {"base64", "base64url"};
constexpr PrStringView kLastChunks[] = {"loose", "strict", "stop-before-partial"};

// The alphabet and the last chunk's handling that a decode's options name.
bool decodeOptions(JsRealm* realm, PrJsValue given, bool* url, LastChunk* lastChunk) {
    PrJsValue options = kJsUndefined;
    uint32_t alphabet = 0;
    uint32_t handling = 0;
    if (!optionsOf(realm, given, &options) || !option(realm, options, "alphabet", kAlphabets, 2, 0, &alphabet) ||
            !option(realm, options, "lastChunkHandling", kLastChunks, 3, LastChunk_Loose, &handling))
        return false;
    *url = alphabet == 1;
    *lastChunk = LastChunk(handling);
    return true;
}

// The string argument of a decode, which is not converted.
bool stringArgument(JsRealm* realm, PrJsValue value, JsString** out) {
    *out = jsStringOf(value);
    return *out != nullptr || jsThrow(realm, PrJsErrorKind_TypeError, "the argument is not a string");
}

// ValidateUint8Array (ecma262/#sec-validateuint8array), of an array that a method writes if `write`, whose buffer then
// must not be immutable.
bool thisUint8Array(JsCallInfo* call, JsInternalObject** out, bool write = false) {
    JsObject* object = jsObjectOf(call->receiver);
    if (object == nullptr || object->objectClass != JsObjectClass_TypedArray ||
            jsAs<JsInternalObject>(object)->view->type != JsElementType_Uint8)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not a Uint8Array");
    *out = jsAs<JsInternalObject>(object);
    if (write && jsViewImmutable(*out))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the Uint8Array's buffer is immutable");
    return true;
}

// GetUint8ArrayBytes (ecma262/#sec-getuint8arraybytes): the array's bytes, which a TypeError refuses while it is out of
// bounds.
bool arrayBytes(JsRealm* realm, const JsInternalObject* array, const uint8_t** data, size_t* size) {
    if (jsViewOutOfBounds(array))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the Uint8Array's buffer is detached or too short for it");
    *data = jsAs<JsInternalObject>(array->target)->arrayBuffer->data + array->view->byteOffset;
    *size = jsTypedArrayLength(array);
    return true;
}

// A new Uint8Array of the decoded bytes, or the decode's SyntaxError.
bool resultArray(JsCallInfo* call, Decoded* decoded) {
    bool ok = !decoded->error || syntaxError(call->realm);
    if (ok) {
        JsInternalObject* array = jsTypedArrayCreate(call->realm, JsElementType_Uint8, decoded->bytes.data,
            decoded->bytes.count);
        call->result = jsCellValue(array);
    }
    decoded->bytes.reset();
    return ok;
}

// SetUint8ArrayBytes (ecma262/#sec-setuint8arraybytes) of the decoded bytes, then the decode's SyntaxError, or an
// object of the units read and the bytes written. The decode ran no script, so the array still holds what it held.
bool resultWritten(JsCallInfo* call, JsInternalObject* array, Decoded* decoded) {
    JsRealm* realm = call->realm;
    uint8_t* data = jsAs<JsInternalObject>(array->target)->arrayBuffer->data + array->view->byteOffset;
    for (uint32_t i = 0; i < decoded->bytes.count; ++i)
        data[i] = decoded->bytes.data[i];
    size_t written = decoded->bytes.count;
    decoded->bytes.reset();
    if (decoded->error)
        return syntaxError(realm);
    JsObject* object = jsObjectCreate(realm->heap, realm->objectPrototype, JsObjectClass_Plain);
    jsDefineNamed(realm, object, "read", jsNumber(double(decoded->read)), JsPropertyFlag_Default);
    jsDefineNamed(realm, object, "written", jsNumber(double(written)), JsPropertyFlag_Default);
    return result(call, jsCellValue(object));
}

// The most bytes that a decode into a new array gives: 2^53 - 1, or as many as a size_t counts, if that is fewer.
constexpr uint64_t kMaxSafeLength = 9007199254740991;
constexpr size_t kNoLimit = kMaxSafeLength < SIZE_MAX ? size_t(kMaxSafeLength) : SIZE_MAX;

// Uint8Array.fromBase64 (ecma262/#sec-uint8array.frombase64).
bool uint8ArrayFromBase64(JsCallInfo* call) {
    JsString* string = nullptr;
    bool url = false;
    LastChunk lastChunk = LastChunk_Loose;
    if (!stringArgument(call->realm, jsArg(call, 0), &string) ||
            !decodeOptions(call->realm, jsArg(call, 1), &url, &lastChunk))
        return false;
    Decoded decoded = fromBase64(jsStringView(string), url, lastChunk, kNoLimit);
    return resultArray(call, &decoded);
}

// Uint8Array.fromHex (ecma262/#sec-uint8array.fromhex).
bool uint8ArrayFromHex(JsCallInfo* call) {
    JsString* string = nullptr;
    if (!stringArgument(call->realm, jsArg(call, 0), &string))
        return false;
    Decoded decoded = fromHex(jsStringView(string), string->length, kNoLimit);
    return resultArray(call, &decoded);
}

// Uint8Array.prototype.setFromBase64 (ecma262/#sec-uint8array.prototype.setfrombase64).
bool uint8ArraySetFromBase64(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    JsString* string = nullptr;
    bool url = false;
    LastChunk lastChunk = LastChunk_Loose;
    const uint8_t* data = nullptr;
    size_t size = 0;
    if (!thisUint8Array(call, &array, true) || !stringArgument(realm, jsArg(call, 0), &string) ||
            !decodeOptions(realm, jsArg(call, 1), &url, &lastChunk) || !arrayBytes(realm, array, &data, &size))
        return false;
    Decoded decoded = fromBase64(jsStringView(string), url, lastChunk, size);
    return resultWritten(call, array, &decoded);
}

// Uint8Array.prototype.setFromHex (ecma262/#sec-uint8array.prototype.setfromhex).
bool uint8ArraySetFromHex(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    JsString* string = nullptr;
    const uint8_t* data = nullptr;
    size_t size = 0;
    if (!thisUint8Array(call, &array, true) || !stringArgument(realm, jsArg(call, 0), &string) ||
            !arrayBytes(realm, array, &data, &size))
        return false;
    Decoded decoded = fromHex(jsStringView(string), string->length, size);
    return resultWritten(call, array, &decoded);
}

// Uint8Array.prototype.toBase64 (ecma262/#sec-uint8array.prototype.tobase64).
bool uint8ArrayToBase64(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    PrJsValue options = kJsUndefined;
    uint32_t alphabet = 0;
    PrJsValue omitPadding = kJsUndefined;
    if (!thisUint8Array(call, &array) || !optionsOf(realm, jsArg(call, 0), &options) ||
            !option(realm, options, "alphabet", kAlphabets, 2, 0, &alphabet) ||
            (!jsIsUndefined(options) && !jsGetNamed(realm, options, "omitPadding", &omitPadding)))
        return false;
    const uint8_t* data = nullptr;
    size_t size = 0;
    if (!arrayBytes(realm, array, &data, &size))
        return false;
    const char* digits = alphabet == 1 ? kBase64Url : kBase64;
    bool pad = !jsToBoolean(omitPadding);
    if (size / 3 * 4 + 4 > realm->heap->maxStringLength)
        return jsThrow(realm, PrJsErrorKind_RangeError, "the base64 text is too long");
    RawArray<char> text{};
    for (size_t i = 0; i < size; i += 3) {
        size_t count = size - i < 3 ? size - i : 3;
        uint32_t bits = uint32_t(data[i]) << 16;
        if (count > 1)
            bits |= uint32_t(data[i + 1]) << 8;
        if (count > 2)
            bits |= data[i + 2];
        for (size_t k = 0; k < 4; ++k) {
            if (k <= count)
                text.push(digits[(bits >> (18 - 6 * k)) & 63]);
            else if (pad)
                text.push('=');
        }
    }
    JsString* string = jsStringFromText(call->heap, {text.data, text.count});
    text.reset();
    return result(call, jsCellValue(string));
}

// Uint8Array.prototype.toHex (ecma262/#sec-uint8array.prototype.tohex).
bool uint8ArrayToHex(JsCallInfo* call) {
    JsInternalObject* array = nullptr;
    const uint8_t* data = nullptr;
    size_t size = 0;
    if (!thisUint8Array(call, &array) || !arrayBytes(call->realm, array, &data, &size))
        return false;
    constexpr char kDigits[] = "0123456789abcdef";
    if (size > call->heap->maxStringLength / 2)
        return jsThrow(call->realm, PrJsErrorKind_RangeError, "the hex text is too long");
    RawArray<char> text{};
    for (size_t i = 0; i < size; ++i) {
        text.push(kDigits[data[i] >> 4]);
        text.push(kDigits[data[i] & 15]);
    }
    JsString* string = jsStringFromText(call->heap, {text.data, text.count});
    text.reset();
    return result(call, jsCellValue(string));
}

void method(JsRealm* realm, JsObject* target, PrStringView name, uint32_t length, JsNativeFn fn) {
    jsDefineNamed(realm, target, name, jsCellValue(jsNativeCreate(realm, name, length, fn)), JsPropertyFlag_Hidden);
}

} // namespace

void jsBase64Init(JsRealm* realm) {
    JsObject* constructor = realm->typedArrayConstructors[JsElementType_Uint8];
    JsObject* prototype = realm->typedArrayPrototypes[JsElementType_Uint8];
    method(realm, constructor, "fromBase64", 1, uint8ArrayFromBase64);
    method(realm, constructor, "fromHex", 1, uint8ArrayFromHex);
    method(realm, prototype, "toBase64", 0, uint8ArrayToBase64);
    method(realm, prototype, "toHex", 0, uint8ArrayToHex);
    method(realm, prototype, "setFromBase64", 1, uint8ArraySetFromBase64);
    method(realm, prototype, "setFromHex", 1, uint8ArraySetFromHex);
}

} // namespace pr_impl
