// MIME types (mimesniff): parsed types, their essences and parameters, and the groups that an essence places a type in.

#include "pr/mime.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/charset.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/string_trim.h"
#include "pr/text_buffer.h"

namespace pr_impl {

namespace {

// mimesniff/#javascript-mime-type
constexpr PrStringView kJavaScriptMimeTypes[] = {
    "application/ecmascript", "application/javascript",
    "application/x-ecmascript", "application/x-javascript",
    "text/ecmascript", "text/javascript", "text/javascript1.0",
    "text/javascript1.1", "text/javascript1.2", "text/javascript1.3",
    "text/javascript1.4", "text/javascript1.5", "text/jscript",
    "text/livescript", "text/x-ecmascript", "text/x-javascript",
};

// A parameter of a MIME type: the ranges of its name and its value in the type's text.
struct TypeParameter {
    uint32_t nameStart;
    uint32_t nameSize;
    uint32_t valueStart;
    uint32_t valueSize;
};

// A parsed MIME type. `text` holds the essence, and then the name and the value of each parameter.
struct MimeType {
    PrTextBuffer text;
    uint32_t essenceSize;
    RawArray<TypeParameter> parameters;
};

bool isTokens(PrStringView text) {
    if (text.size == 0)
        return false;
    for (size_t i = 0; i < text.size; ++i) {
        if (!prAsciiIsHttpToken(text.data[i]))
            return false;
    }
    return true;
}

// Returns true if `text` holds only HTTP quoted-string token code points
// (mimesniff/#http-quoted-string-token-code-point), as bytes: a tab, or a byte from a space to `~`, or from 0x80 on.
bool isQuotedStringTokens(PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        uint8_t c = uint8_t(text.data[i]);
        if (c != '\t' && (c < 0x20 || c == 0x7f))
            return false;
    }
    return true;
}

// Appends the HTTP quoted string at `*at`, which starts with its opening quote, to `out` without its quotes and
// escapes, and moves `*at` past it (fetch/#collect-an-http-quoted-string).
void collectQuoted(PrStringView text, size_t* at, PrTextBuffer* out) {
    ++*at;
    while (*at < text.size) {
        char c = text.data[(*at)++];
        if (c == '"')
            return;
        if (c == '\\') {
            if (*at == text.size) {
                prTextBufferAppendChar(out, '\\');
                return;
            }
            c = text.data[(*at)++];
        }
        prTextBufferAppendChar(out, c);
    }
}

// Appends `text` to `out` in ASCII lowercase.
void appendLower(PrTextBuffer* out, PrStringView text) {
    for (size_t i = 0; i < text.size; ++i)
        prTextBufferAppendChar(out, prAsciiLower(text.data[i]));
}

PrStringView rangeOf(const MimeType* type, uint32_t start, uint32_t size) {
    return PrStringView{type->text.data + start, size};
}

// Returns the index of the parameter `name`, compared without regard to ASCII case, or kArrayMissing.
uint32_t findParameter(const MimeType* type, PrStringView name) {
    for (uint32_t i = 0; i < type->parameters.count; ++i) {
        const TypeParameter& parameter = type->parameters.data[i];
        if (prAsciiEqualsFold(rangeOf(type, parameter.nameStart, parameter.nameSize), name))
            return i;
    }
    return kArrayMissing;
}

// Appends a parameter whose name and value the text does not hold yet. The name is stored in lowercase.
void appendParameter(MimeType* type, PrStringView name, PrStringView value) {
    TypeParameter parameter{.nameStart = type->text.size, .nameSize = uint32_t(name.size)};
    appendLower(&type->text, name);
    parameter.valueStart = type->text.size;
    parameter.valueSize = uint32_t(value.size);
    prTextBufferAppend(&type->text, value);
    type->parameters.push(parameter);
}

// Parses `input` into `type`, which is empty (mimesniff/#parse-a-mime-type). Returns false if `input` is not a MIME
// type.
bool parseMimeType(PrStringView input, MimeType* type) {
    PrStringView text = stringTrimBy(input, prAsciiIsHttpSpace);
    size_t slash = prStringFindByte(text, '/');
    if (slash == text.size)
        return false;
    size_t semicolon = prStringFindFrom(text, ";", slash);
    PrStringView top = prStringSlice(text, 0, slash);
    // Trailing whitespace is removed from the subtype. Leading whitespace remains and fails the token check.
    PrStringView subtype = stringTrimEndBy(prStringSlice(text, slash + 1, semicolon - slash - 1), prAsciiIsHttpSpace);
    if (!isTokens(top) || !isTokens(subtype))
        return false;
    appendLower(&type->text, top);
    prTextBufferAppendChar(&type->text, '/');
    appendLower(&type->text, subtype);
    type->essenceSize = type->text.size;
    PrTextBuffer value = {};
    size_t at = semicolon;
    while (at < text.size) {
        ++at;
        while (at < text.size && prAsciiIsHttpSpace(text.data[at]))
            ++at;
        size_t nameStart = at;
        while (at < text.size && text.data[at] != ';' && text.data[at] != '=')
            ++at;
        PrStringView name = prStringSlice(text, nameStart, at - nameStart);
        if (at < text.size && text.data[at] == ';')
            continue;
        ++at;
        if (at >= text.size)
            break;
        prTextBufferClear(&value);
        if (text.data[at] == '"') {
            collectQuoted(text, &at, &value);
            while (at < text.size && text.data[at] != ';')
                ++at;
        } else {
            size_t valueStart = at;
            while (at < text.size && text.data[at] != ';')
                ++at;
            PrStringView unquoted = prStringSlice(text, valueStart, at - valueStart);
            prTextBufferAppend(&value, stringTrimEndBy(unquoted, prAsciiIsHttpSpace));
            if (value.size == 0)
                continue;
        }
        PrStringView parsed = prTextBufferView(&value);
        if (isTokens(name) && isQuotedStringTokens(parsed) && findParameter(type, name) == kArrayMissing)
            appendParameter(type, name, parsed);
    }
    prTextBufferReset(&value);
    return true;
}

void resetMimeType(MimeType* type) {
    prTextBufferReset(&type->text);
    type->parameters.reset();
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrMimeType : MimeType {};

bool prMimeTypeCreate(PrStringView input, PrMimeType* PR_NULLABLE* PR_NONNULL out) {
    PrMimeType* type = allocZeroed<PrMimeType>();
    if (!parseMimeType(input, type)) {
        prMimeTypeDestroy(type);
        *out = nullptr;
        return false;
    }
    *out = type;
    return true;
}

void prMimeTypeDestroy(PrMimeType* PR_NULLABLE type) {
    if (type == nullptr)
        return;
    resetMimeType(type);
    prMemoryFree(type);
}

PrStringView prMimeTypeEssence(const PrMimeType* type) {
    return rangeOf(type, 0, type->essenceSize);
}

bool prMimeTypeParameter(const PrMimeType* type, PrStringView name, PrStringView* out) {
    uint32_t found = findParameter(type, name);
    if (found == kArrayMissing) {
        *out = PrStringView{nullptr, 0};
        return false;
    }
    const TypeParameter& parameter = type->parameters.data[found];
    *out = rangeOf(type, parameter.valueStart, parameter.valueSize);
    return true;
}

void prMimeTypeSetParameter(PrMimeType* type, PrStringView name, PrStringView value) {
    PR_ASSERT(isTokens(name) && isQuotedStringTokens(value));
    uint32_t found = findParameter(type, name);
    if (found == kArrayMissing) {
        appendParameter(type, name, value);
        return;
    }
    // The text is rebuilt so that it does not grow when the same parameter is set again.
    MimeType rebuilt{};
    prTextBufferAppend(&rebuilt.text, prMimeTypeEssence(type));
    rebuilt.essenceSize = type->essenceSize;
    for (uint32_t i = 0; i < type->parameters.count; ++i) {
        const TypeParameter& parameter = type->parameters.data[i];
        PrStringView kept = rangeOf(type, parameter.valueStart, parameter.valueSize);
        appendParameter(&rebuilt, rangeOf(type, parameter.nameStart, parameter.nameSize), i == found ? value : kept);
    }
    resetMimeType(type);
    *static_cast<MimeType*>(type) = rebuilt;
}

PrRawString prMimeTypeSerialize(const PrMimeType* type) {
    PrTextBuffer serialized{};
    prTextBufferAppend(&serialized, prMimeTypeEssence(type));
    for (const TypeParameter& parameter : type->parameters) {
        prTextBufferAppendChar(&serialized, ';');
        prTextBufferAppend(&serialized, rangeOf(type, parameter.nameStart, parameter.nameSize));
        prTextBufferAppendChar(&serialized, '=');
        PrStringView value = rangeOf(type, parameter.valueStart, parameter.valueSize);
        if (isTokens(value)) {
            prTextBufferAppend(&serialized, value);
            continue;
        }
        prTextBufferAppendChar(&serialized, '"');
        for (size_t at = 0; at < value.size; ++at) {
            if (value.data[at] == '"' || value.data[at] == '\\')
                prTextBufferAppendChar(&serialized, '\\');
            prTextBufferAppendChar(&serialized, value.data[at]);
        }
        prTextBufferAppendChar(&serialized, '"');
    }
    return prTextBufferTake(&serialized);
}

PrStringView prMimeTypeEssenceFromString(PrStringView text) {
    return stringTrimBy(prStringSlice(text, 0, prStringFindByte(text, ';')), prAsciiIsHttpSpace);
}

PrCharset prMimeTypeCharsetFromString(PrStringView text) {
    PrMimeType* parsed = nullptr;
    PrStringView label = {};
    PrCharset charset = PrCharset_None;
    if (prMimeTypeCreate(text, &parsed) && prMimeTypeParameter(parsed, "charset", &label))
        charset = prCharsetFromLabel(label);
    prMimeTypeDestroy(parsed);
    return charset;
}

bool prMimeTypeIsJavaScript(PrStringView essence) {
    for (PrStringView type : kJavaScriptMimeTypes) {
        if (prAsciiEqualsFold(type, essence))
            return true;
    }
    return false;
}

bool prMimeTypeIsJson(PrStringView essence) {
    size_t slash = prStringFindByte(essence, '/');
    if (slash == essence.size || !isTokens(prStringSlice(essence, 0, slash)) ||
            !isTokens(prStringSlice(essence, slash + 1, essence.size - slash - 1)))
        return false;
    return prAsciiEqualsFold(essence, "application/json") || prAsciiEqualsFold(essence, "text/json") ||
        prAsciiEndsWithFold(essence, "+json");
}

bool prMimeTypeIsXml(PrStringView text) {
    PrStringView essence = prMimeTypeEssenceFromString(text);
    return prAsciiEqualsFold(essence, "text/xml") || prAsciiEqualsFold(essence, "application/xml") ||
        prAsciiEndsWithFold(essence, "+xml");
}

PrStringView prMimeTypeMinimize(PrStringView essence) {
    if (prMimeTypeIsJavaScript(essence))
        return "text/javascript";
    if (prMimeTypeIsJson(essence))
        return "application/json";
    if (essence == "image/svg+xml")
        return essence;
    if (prMimeTypeIsXml(essence))
        return "application/xml";
    return essence;
}
