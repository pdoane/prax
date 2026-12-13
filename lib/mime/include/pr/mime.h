// MIME types (mimesniff): parsed types, their essences and parameters, and the groups that an essence places a type in.

#pragma once

#include "pr/base.h"
#include "pr/charset_names.h"
#include "pr/raw_string.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A parsed MIME type (mimesniff/#mime-type). The type, the subtype and the parameter names are in ASCII lowercase, each
// name has one parameter, and each value is unescaped.
typedef struct PrMimeType PrMimeType;

// Parses `input` as a MIME type (mimesniff/#parse-a-mime-type) and writes the new type to `*out`. If several parameters
// have the same name, compared without regard to ASCII case, the first is kept. Returns false, and writes null, if
// `input` is not a MIME type.
bool prMimeTypeCreate(PrStringView input, PrMimeType* PR_NULLABLE* PR_NONNULL out);

// Frees the type.
void prMimeTypeDestroy(PrMimeType* PR_NULLABLE type);

// The type's essence (mimesniff/#mime-type-essence): the type and the subtype, separated by a slash. The view is valid
// until the type changes.
PrStringView prMimeTypeEssence(const PrMimeType* type);

// Writes the value of the parameter `name`, compared without regard to ASCII case, to `*out`, and returns true. Returns
// false, and writes the null view, if the type has no such parameter. The view is valid until the type changes.
bool prMimeTypeParameter(const PrMimeType* type, PrStringView name, PrStringView* out);

// Sets the parameter `name` to `value`. A parameter of that name, compared without regard to ASCII case, keeps its
// position, and a new one follows the others. `name` must be a nonempty token, and `value` must consist of HTTP
// quoted-string token code points.
void prMimeTypeSetParameter(PrMimeType* type, PrStringView name, PrStringView value);

// Returns the serialization of the type (mimesniff/#serialize-a-mime-type). A value is quoted unless it is a nonempty
// string of HTTP token code points. The caller releases the string with prRawStringReset.
PrRawString prMimeTypeSerialize(const PrMimeType* type);

// Returns the essence of the MIME type that `text` spells: the text before the first semicolon, without the HTTP
// whitespace around it and in its original case. The text is not parsed, so the result need not be an essence of a
// valid type. The view is a part of `text`.
PrStringView prMimeTypeEssenceFromString(PrStringView text);

// Returns the charset named by the charset parameter of the MIME type in `text` (fetch/#legacy-extract-an-encoding).
// Returns PrCharset_None if the type does not parse, has no charset parameter, or names an unknown charset.
PrCharset prMimeTypeCharsetFromString(PrStringView text);

// Returns true if `essence` is a JavaScript MIME type essence (mimesniff/#javascript-mime-type-essence-match), without
// regard to ASCII case.
bool prMimeTypeIsJavaScript(PrStringView essence);

// Returns true if `essence` is the essence of a JSON MIME type (mimesniff/#json-mime-type), without regard to ASCII
// case. An essence that does not parse as a type and a subtype is not one.
bool prMimeTypeIsJson(PrStringView essence);

// Returns true if the MIME type that `text` spells is an XML MIME type (mimesniff/#xml-mime-type).
bool prMimeTypeIsXml(PrStringView text);

// Returns the minimized form of a lowercase essence (mimesniff/#minimize-a-supported-mime-type), which reveals only
// what kind of resource it names. The view is `essence` itself or a literal.
PrStringView prMimeTypeMinimize(PrStringView essence);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
