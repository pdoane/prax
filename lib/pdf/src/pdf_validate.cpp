// Validation of a PDF file against the Arlington PDF Model.

#include "pr/pdf_validate.h"

#include "pr/alloc.h"
#include "pr/arena.h"
#include "pr/assert.h"
#include "pr/float.h"
#include "pr/hash_index.h"
#include "pr/integer.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "pdf/src/pdf_model.h"
#include "pdf/src/pdf_model_data.h"

namespace pr_impl {

namespace {

constexpr PrStringView kFindingKindNames[PrPdfFindingKind_Count] = {
    "required-missing", "wrong-type", "wrong-value", "constraint", "must-be-indirect", "must-be-direct",
    "type-conflict", "newer-version", "deprecated", "unknown-key",
};

// The severity of each kind of finding, by kind.
constexpr PrPdfSeverity kFindingKindSeverities[PrPdfFindingKind_Count] = {
    PrPdfSeverity_Error, PrPdfSeverity_Error, PrPdfSeverity_Error, PrPdfSeverity_Error, PrPdfSeverity_Error,
    PrPdfSeverity_Error, PrPdfSeverity_Error, PrPdfSeverity_Warning, PrPdfSeverity_Warning, PrPdfSeverity_Note,
};

// The item that names none.
constexpr uint32_t kItemNone = 0xffffffffu;

// The longest chain that the walk follows of /Parent for inheritance, of a tree's nodes, and of default values that
// name other keys, so that a loop in a file or in the model ends.
constexpr uint32_t kMaxDepth = 64;

// The fonts of the standard 14 (ISO 32000-2, 9.6.2.2).
constexpr PrStringView kStandard14Fonts[] = {
    "Times-Roman", "Times-Bold", "Times-Italic", "Times-BoldItalic", "Helvetica", "Helvetica-Bold",
    "Helvetica-Oblique", "Helvetica-BoldOblique", "Courier", "Courier-Bold", "Courier-Oblique", "Courier-BoldOblique",
    "Symbol", "ZapfDingbats",
};

// The process colorants of DeviceN (ISO 32000-2, 8.6.6.5).
constexpr PrStringView kProcessColorants[] = {"Cyan", "Magenta", "Yellow", "Black"};

// A dictionary, a stream or an array that the walk checks against a type of the model. Its value is never a reference.
struct ValidationItem {
    PrPdfValue value;
    PdfType type;
    uint32_t parent;            // the item that holds it, or kItemNone for the trailer
    PrPdfReference object;      // the nearest indirect object that holds it, or number kPrPdfObjectNone
    PrStringView path;          // from `object`, in the validation's text
};

// An indirect object that the walk reached, and the type that it was checked as.
struct ValidationObject {
    uint32_t number;
    PdfType type;
};

// An indirect object that the walk reached as a type that applies to any dictionary or array, which waits for the walk
// to reach it as a type of its own.
struct ValidationDeferred {
    PrPdfReference object;
    PrPdfValue value;
    PdfType type;
    uint32_t holder;
};

// Where a finding is: a dictionary or an array, and the type that it was checked as.
struct Place {
    PrPdfReference object;
    PrStringView path;
    PrStringView type;
};

struct PdfValidation {
    PrPdfFile* file;
    PrPdfVersion fileVersion;
    PdfModelVersion version;
    PrPdfValue trailer;

    // Every item that the walk reached, in order. The walk checks them in the same order, so its findings follow the
    // file from the trailer outward. Item 0 is the trailer.
    RawArray<ValidationItem> items;

    RawArray<ValidationObject> objects;
    KeyIndex objectIndex;           // positions of `objects`, by number
    RawArray<ValidationDeferred> deferred;
    RawArray<PrPdfFinding> findings;
    Arena text;                     // the paths of the items, and the views of the findings
    PrTextBuffer detail;            // the detail of the finding being written
};

// ---------------------------------------------------------------------------------------------------------------------
// Values

PrPdfValue resolve(PdfValidation& validation, const PrPdfValue& value) {
    return prPdfFileResolve(validation.file, &value);
}

// Returns the value of `key` in a dictionary or a stream's dictionary, resolved, or null if it is absent.
PrPdfValue entry(PdfValidation& validation, const PrPdfValue& dictionary, PrStringView key) {
    const PrPdfValue* found = prPdfDictionaryFind(&dictionary, key);
    return found != nullptr ? resolve(validation, *found) : prPdfValueNull();
}

// The entries of a dictionary or of a stream's dictionary.
const PrPdfValue& entriesOf(const PrPdfValue& value) {
    return value.kind == PrPdfKind_Stream ? value.stream->dictionary : value;
}

bool isDictionary(const PrPdfValue& value) {
    return value.kind == PrPdfKind_Dictionary || value.kind == PrPdfKind_Stream;
}

// Returns true if `value` is an array of `count` numbers.
bool isNumbers(PdfValidation& validation, const PrPdfValue& value, uint32_t count) {
    if (value.kind != PrPdfKind_Array || value.count != count)
        return false;
    for (uint32_t i = 0; i < count; ++i) {
        PrPdfValue item = resolve(validation, value.items[i]);
        if (!prPdfValueIsNumber(&item))
            return false;
    }
    return true;
}

// Returns the value of `key` inherited through the /Parent chain of `dictionary` (ISO 32000-2, 7.7.3.4 and 12.7.4), or
// null. A field's /DA and /Q that no field above it has are the interactive form dictionary's, which holds their
// defaults for the document (ISO 32000-2, 12.7.3, Table 224).
PrPdfValue inherited(PdfValidation& validation, const PrPdfValue& dictionary, PrStringView key) {
    PrPdfValue at = dictionary;
    for (uint32_t depth = 0; depth < kMaxDepth; ++depth) {
        at = entry(validation, at, "Parent");
        if (!isDictionary(at))
            break;
        PrPdfValue found = entry(validation, at, key);
        if (found.kind != PrPdfKind_Null)
            return found;
    }
    if (key != "DA" && key != "Q")
        return prPdfValueNull();
    PrPdfValue form = entry(validation, entry(validation, validation.trailer, "Root"), "AcroForm");
    return entry(validation, form, key);
}

// Returns true if `name` is the name of a key of `type`, not its wildcard.
const PdfModelKey* PR_NULLABLE exactKey(PdfType type, PrStringView name) {
    if (kPdfModelTypes[type].flags & PdfModelTypeFlag_Array)
        return nullptr;
    const PdfModelKey* key = pdfModelFindKey(type, name);
    return key != nullptr && !(key->flags & PdfModelKeyFlag_Wildcard) ? key : nullptr;
}

// Returns true if `type` is an array that lists its elements, each of the same kind or of a group that repeats, with
// none at a fixed position.
bool isList(PdfType type) {
    const PdfModelType& model = kPdfModelTypes[type];
    if (!(model.flags & PdfModelTypeFlag_Array) || model.keyCount == 0)
        return false;
    return (kPdfModelKeys[model.firstKey].flags & (PdfModelKeyFlag_Wildcard | PdfModelKeyFlag_Repeat)) != 0;
}

bool isUniversal(PdfType type) {
    return type == PdfType_UniversalArray || type == PdfType_UniversalDictionary;
}

// The types of field, which the model lists as those that a widget annotation's /Parent may be.
const PdfModelChoice& fieldTypes() {
    const PdfModelKey* parent = pdfModelFindKey(PdfType_AnnotWidget, "Parent");
    PR_ASSERT(parent != nullptr && parent->choiceCount == 1);
    return kPdfModelChoices[parent->firstChoice];
}

bool isFieldType(PdfType type) {
    const PdfModelChoice& fields = fieldTypes();
    for (uint32_t i = 0; i < fields.linkCount; ++i) {
        if (kPdfModelLinks[fields.firstLink + i].type == type)
            return true;
    }
    return false;
}

// ---------------------------------------------------------------------------------------------------------------------
// Findings

void appendVersion(PrTextBuffer* out, PdfModelVersion version) {
    prTextBufferAppend(out, "PDF ");
    prTextBufferAppendU64(out, version / 10, 10);
    prTextBufferAppendChar(out, '.');
    prTextBufferAppendU64(out, version % 10, 10);
}

// Appends a description of `value`: the value itself if it is a number, a name or a boolean, and its type otherwise.
void appendValue(PrTextBuffer* out, const PrPdfValue& value) {
    switch (value.kind) {
        case PrPdfKind_Boolean:
        case PrPdfKind_Integer:
        case PrPdfKind_Real:
        case PrPdfKind_Name:
            prPdfValueWrite(&value, out);
            return;
        case PrPdfKind_Null:
            prTextBufferAppend(out, "null");
            return;
        case PrPdfKind_String:
            prTextBufferAppend(out, "a string");
            return;
        case PrPdfKind_Array:
            prTextBufferAppend(out, "an array");
            return;
        case PrPdfKind_Dictionary:
            prTextBufferAppend(out, "a dictionary");
            return;
        case PrPdfKind_Stream:
            prTextBufferAppend(out, "a stream");
            return;
        case PrPdfKind_Reference:
            prTextBufferAppend(out, "a reference");
            return;
    }
}

PrStringView keep(PdfValidation& validation, PrStringView text) {
    if (text.size == 0)
        return "";
    return PrStringView{validation.text.copy(text.data, uint32_t(text.size)), text.size};
}

Place placeOf(const PdfValidation& validation, uint32_t item) {
    const ValidationItem& at = validation.items.data[item];
    return Place{at.object, at.path, pdfTypeName(at.type)};
}

// Adds a finding of `kind` about `key` of the dictionary or array at `place`, whose detail is the validation's detail
// buffer, and empties the buffer.
void report(PdfValidation& validation, PrPdfFindingKind kind, const Place& place, PrStringView key) {
    PrPdfFinding finding{
        .kind = kind,
        .object = place.object,
        .path = place.path,
        .type = place.type,
        .key = keep(validation, key),
        .detail = keep(validation, prTextBufferView(&validation.detail)),
    };
    validation.findings.push(finding);
    prTextBufferClear(&validation.detail);
}

// Reports a key, a type or a value that `gate` does not allow in the file's version, or that it deprecates. `what`
// names it for the detail.
void reportGate(PdfValidation& validation, PdfModelGate gate, const Place& place, PrStringView key, PrStringView what) {
    PrTextBuffer* out = &validation.detail;
    if (gate.since > validation.version) {
        prTextBufferAppend(out, what);
        prTextBufferAppend(out, " is from ");
        appendVersion(out, gate.since);
        prTextBufferAppend(out, ", later than the file's ");
        appendVersion(out, validation.version);
        report(validation, PrPdfFindingKind_NewerVersion, place, key);
    } else if (gate.before != kPdfModelVersionNone && validation.version >= gate.before) {
        prTextBufferAppend(out, what);
        prTextBufferAppend(out, " is only before ");
        appendVersion(out, gate.before);
        prTextBufferAppend(out, ", and the file is ");
        appendVersion(out, validation.version);
        report(validation, PrPdfFindingKind_NewerVersion, place, key);
    }
    if (gate.deprecated != kPdfModelVersionNone && validation.version >= gate.deprecated) {
        prTextBufferAppend(out, what);
        prTextBufferAppend(out, " is deprecated in ");
        appendVersion(out, gate.deprecated);
        report(validation, PrPdfFindingKind_Deprecated, place, key);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Expressions

// The value of an expression.
struct Term {
    enum : uint8_t { Unknown, Absent, Boolean, Number, Name, String, Object } kind;
    bool boolean;
    bool integer;               // Number: an integer
    bool hex;                   // String: written in hexadecimal
    double number;
    PrByteView bytes;           // Name, String
    PrPdfValue object;          // Object: an array, a dictionary or a stream
};

Term unknown() {
    return Term{.kind = Term::Unknown};
}

Term absent() {
    return Term{.kind = Term::Absent};
}

Term boolean(bool value) {
    return Term{.kind = Term::Boolean, .boolean = value};
}

Term number(double value, bool integer) {
    return Term{.kind = Term::Number, .integer = integer, .number = value};
}

Term termOf(const PrPdfValue& value) {
    switch (value.kind) {
        case PrPdfKind_Null:
        case PrPdfKind_Reference:
            return absent();
        case PrPdfKind_Boolean:
            return boolean(value.boolean);
        case PrPdfKind_Integer:
            return number(double(value.integer), true);
        case PrPdfKind_Real:
            return number(value.real, false);
        case PrPdfKind_Name:
            return Term{
                .kind = Term::Name,
                .bytes = PrByteView{reinterpret_cast<const uint8_t*>(value.name), value.count},
            };
        case PrPdfKind_String:
            return Term{
                .kind = Term::String,
                .hex = (value.flags & PrPdfValueFlag_Hex) != 0,
                .bytes = PrByteView{value.string, value.count},
            };
        case PrPdfKind_Array:
        case PrPdfKind_Dictionary:
        case PrPdfKind_Stream:
            return Term{.kind = Term::Object, .object = value};
    }
    return unknown();
}

// The truth of a term: 0 false, 1 true, 2 unknown. An absent value is false, and a present array or dictionary is true.
uint8_t truthOf(const Term& term) {
    switch (term.kind) {
        case Term::Boolean:
            return term.boolean ? 1 : 0;
        case Term::Absent:
            return 0;
        case Term::Object:
            return 1;
        default:
            return 2;
    }
}

Term truth(uint8_t value) {
    return value == 2 ? unknown() : boolean(value == 1);
}

bool bytesEqual(PrByteView a, PrByteView b) {
    return a.size == b.size && (a.size == 0 || prStringFromBytes(a) == prStringFromBytes(b));
}

// Returns true if two terms are equal, false if not, and unknown if they cannot be compared.
uint8_t equality(const Term& a, const Term& b) {
    if (a.kind != b.kind || a.kind == Term::Unknown || a.kind == Term::Absent || a.kind == Term::Object)
        return 2;
    switch (a.kind) {
        case Term::Boolean:
            return a.boolean == b.boolean;
        case Term::Number:
            return a.number == b.number;
        case Term::Name:
        case Term::String:
            return bytesEqual(a.bytes, b.bytes);
        default:
            return 2;
    }
}

// An expression's scope: the item that holds the key, and the key's value.
struct Scope {
    uint32_t item;
    const PrPdfValue* PR_NULLABLE self; // resolved, or null if the key is absent
    uint32_t depth;                     // of default values within default values
};

Term evaluate(PdfValidation& validation, const Scope& scope, PdfModelExpression expression);

// Where a path leads.
struct PathEnd {
    bool known;                 // false if the path cannot be followed, as through a wildcard or past the trailer
    PrPdfValue value;           // resolved, or null if absent
    uint32_t item;              // the item that the value is, or kItemNone

    // The key of an item's type that the path ends at, if it is absent, for its default.
    const PdfModelKey* PR_NULLABLE key;
};

// Follows `path` from the scope's item. A key that is absent from an item is looked for through the /Parent chain if
// its type makes it inheritable.
PathEnd follow(PdfValidation& validation, const Scope& scope, PdfModelPath path) {
    PathEnd at{.known = true, .value = validation.items.data[scope.item].value, .item = scope.item, .key = nullptr};
    PrStringView rest = pdfModelString(path);
    while (rest.size != 0) {
        size_t split = prStringFind(rest, "::");
        PrStringView step = prStringHead(rest, split);
        rest = split < rest.size ? prStringFrom(rest, split + 2) : "";
        if (step == "parent") {
            // The parent of a dictionary is the object that holds it, past an array that only lists it, as a structure
            // element's /K lists its object references (ISO 32000-2, 14.7.5.3).
            if (at.item == kItemNone || validation.items.data[at.item].parent == kItemNone)
                return PathEnd{.known = false};
            bool dictionary = isDictionary(at.value);
            at.item = validation.items.data[at.item].parent;
            while (dictionary && isList(validation.items.data[at.item].type) &&
                    validation.items.data[at.item].parent != kItemNone)
                at.item = validation.items.data[at.item].parent;
            at.value = validation.items.data[at.item].value;
            continue;
        }
        if (step == "trailer") {
            at.item = 0;
            at.value = validation.trailer;
            continue;
        }
        if (at.value.kind == PrPdfKind_Null)
            return PathEnd{.known = true, .value = prPdfValueNull(), .item = kItemNone};
        if (step == "*") {
            // Any key: the path is present if the container has a key or an element. A stream is not a container: the
            // keys of its dictionary describe its data.
            if (rest.size != 0)
                return PathEnd{.known = false};
            bool container = at.value.kind == PrPdfKind_Array || at.value.kind == PrPdfKind_Dictionary;
            uint32_t count = container ? at.value.count : 0;
            return PathEnd{.known = true, .value = count != 0 ? at.value : prPdfValueNull(), .item = kItemNone};
        }
        PrPdfValue next = prPdfValueNull();
        const PdfModelKey* key = nullptr;
        if (at.value.kind == PrPdfKind_Array) {
            uint64_t index = 0;
            if (prU64Parse(step.data, step.size, &index, 10) && index < at.value.count)
                next = resolve(validation, at.value.items[index]);
        } else if (isDictionary(at.value)) {
            next = entry(validation, at.value, step);
            if (next.kind == PrPdfKind_Null && at.item != kItemNone) {
                key = exactKey(validation.items.data[at.item].type, step);
                if (key != nullptr && (key->flags & PdfModelKeyFlag_Inheritable))
                    next = inherited(validation, at.value, step);
            }
        }
        if (next.kind == PrPdfKind_Null)
            return PathEnd{
                .known = true,
                .value = next,
                .item = rest.size == 0 ? at.item : kItemNone,
                .key = rest.size == 0 ? key : nullptr,
            };
        at.value = next;
        at.item = kItemNone;
    }
    return at;
}

// The value at `path`, or the default value of its key if it is absent.
Term valueAt(PdfValidation& validation, const Scope& scope, PdfModelPath path) {
    PathEnd end = follow(validation, scope, path);
    if (!end.known)
        return unknown();
    if (end.value.kind == PrPdfKind_Null && end.key != nullptr && end.key->defaultValue != kPdfModelExpressionNone &&
            scope.depth < kMaxDepth)
        return evaluate(validation, Scope{end.item, nullptr, scope.depth + 1}, end.key->defaultValue);
    return termOf(end.value);
}

// The value at `path`, resolved, or the value of Self if the path is empty.
PrPdfValue objectAt(PdfValidation& validation, const Scope& scope, PdfModelPath path, bool* known) {
    if (path == 0) {
        *known = scope.self != nullptr;
        return scope.self != nullptr ? *scope.self : prPdfValueNull();
    }
    PathEnd end = follow(validation, scope, path);
    *known = end.known;
    return end.value;
}

// Returns the bits of Self, an integer, from `first` to `last`, counted from 1 for the low bit, or -1 if Self is not an
// integer.
int64_t bitsOf(const Scope& scope, uint32_t first, uint32_t last, uint64_t* bits) {
    if (scope.self == nullptr || scope.self->kind != PrPdfKind_Integer || first < 1 || last > 32 || first > last)
        return -1;
    uint64_t mask = ((uint64_t(1) << (last - first + 1)) - 1) << (first - 1);
    *bits = uint64_t(scope.self->integer) & mask;
    return int64_t(mask);
}

// The number of `names` that `array`, an array of names, holds, or -1 if it is not one.
int32_t colorants(PdfValidation& validation, const PrPdfValue& array, bool process) {
    if (array.kind != PrPdfKind_Array)
        return -1;
    int32_t count = 0;
    for (uint32_t i = 0; i < array.count; ++i) {
        PrPdfValue name = resolve(validation, array.items[i]);
        if (name.kind != PrPdfKind_Name)
            return -1;
        bool isProcess = false;
        for (PrStringView colorant : kProcessColorants)
            isProcess |= prPdfValueIsName(&name, colorant);
        count += isProcess == process;
    }
    return count;
}

Term arithmetic(PdfModelOp op, const Term& a, const Term& b) {
    if (a.kind != Term::Number || b.kind != Term::Number)
        return unknown();
    bool integer = a.integer && b.integer;
    switch (op) {
        case PdfModelOp_Add:
            return number(a.number + b.number, integer);
        case PdfModelOp_Subtract:
            return number(a.number - b.number, integer);
        case PdfModelOp_Multiply:
            return number(a.number * b.number, integer);
        case PdfModelOp_Modulo:
            return b.number == 0 ? unknown() : number(prF64Fmod(a.number, b.number), integer);
        default:
            return unknown();
    }
}

Term compare(PdfModelOp op, const Term& a, const Term& b) {
    if (op == PdfModelOp_Equal || op == PdfModelOp_NotEqual) {
        uint8_t equal = equality(a, b);
        if (equal == 2)
            return unknown();
        return boolean((equal == 1) == (op == PdfModelOp_Equal));
    }
    if (a.kind != Term::Number || b.kind != Term::Number)
        return unknown();
    switch (op) {
        case PdfModelOp_Less:
            return boolean(a.number < b.number);
        case PdfModelOp_LessEqual:
            return boolean(a.number <= b.number);
        case PdfModelOp_Greater:
            return boolean(a.number > b.number);
        case PdfModelOp_GreaterEqual:
            return boolean(a.number >= b.number);
        default:
            return unknown();
    }
}

Term gate(PdfValidation& validation, const Scope& scope, const PdfModelNode& node) {
    PdfModelVersion version = PdfModelVersion(node.a & 0xff);
    bool in = false;
    switch (node.op) {
        case PdfModelOp_SinceVersion:
            in = validation.version >= version;
            break;
        case PdfModelOp_BeforeVersion:
            in = validation.version < version;
            break;
        default:
            in = validation.version == version;
            break;
    }
    if (node.b == kPdfModelExpressionNone)
        return boolean(in);
    if (!in)
        return boolean((node.a & kPdfModelGateOutsideTrue) != 0);
    return evaluate(validation, scope, node.b);
}

Term evaluate(PdfValidation& validation, const Scope& scope, PdfModelExpression expression) {
    const PdfModelNode& node = kPdfModelNodes[expression];
    switch (node.op) {
        case PdfModelOp_Unknown:
            return unknown();
        case PdfModelOp_Boolean:
            return boolean(node.a != 0);
        case PdfModelOp_Null:
            return absent();
        case PdfModelOp_Integer:
            return number(kPdfModelNumbers[node.a], true);
        case PdfModelOp_Real:
            return number(kPdfModelNumbers[node.a], false);
        case PdfModelOp_Name:
        case PdfModelOp_String: {
            PrStringView text = pdfModelString(node.a);
            return Term{.kind = node.op == PdfModelOp_Name ? Term::Name : Term::String, .bytes = prStringBytes(text)};
        }
        case PdfModelOp_Self:
            return scope.self != nullptr ? termOf(*scope.self) : absent();
        case PdfModelOp_Value:
            return valueAt(validation, scope, node.a);
        case PdfModelOp_Present: {
            PathEnd end = follow(validation, scope, node.a);
            return end.known ? boolean(end.value.kind != PrPdfKind_Null) : unknown();
        }
        case PdfModelOp_PresentImplies: {
            PathEnd end = follow(validation, scope, node.a);
            if (!end.known)
                return unknown();
            return end.value.kind == PrPdfKind_Null ? boolean(true) : evaluate(validation, scope, node.b);
        }
        case PdfModelOp_Not: {
            uint8_t a = truthOf(evaluate(validation, scope, node.a));
            return a == 2 ? unknown() : boolean(a == 0);
        }
        case PdfModelOp_And: {
            uint8_t a = truthOf(evaluate(validation, scope, node.a));
            if (a == 0)
                return boolean(false);
            uint8_t b = truthOf(evaluate(validation, scope, node.b));
            return b == 0 ? boolean(false) : truth(a == 1 && b == 1 ? 1 : 2);
        }
        case PdfModelOp_Or: {
            uint8_t a = truthOf(evaluate(validation, scope, node.a));
            if (a == 1)
                return boolean(true);
            uint8_t b = truthOf(evaluate(validation, scope, node.b));
            return b == 1 ? boolean(true) : truth(a == 0 && b == 0 ? 0 : 2);
        }
        case PdfModelOp_Equal:
        case PdfModelOp_NotEqual:
        case PdfModelOp_Less:
        case PdfModelOp_LessEqual:
        case PdfModelOp_Greater:
        case PdfModelOp_GreaterEqual:
            return compare(node.op, evaluate(validation, scope, node.a), evaluate(validation, scope, node.b));
        case PdfModelOp_Add:
        case PdfModelOp_Subtract:
        case PdfModelOp_Multiply:
        case PdfModelOp_Modulo:
            return arithmetic(node.op, evaluate(validation, scope, node.a), evaluate(validation, scope, node.b));
        case PdfModelOp_SinceVersion:
        case PdfModelOp_BeforeVersion:
        case PdfModelOp_IsVersion:
            return gate(validation, scope, node);
        case PdfModelOp_Contains: {
            Term container = evaluate(validation, scope, node.a);
            Term item = evaluate(validation, scope, node.b);
            if (container.kind == Term::Absent)
                return boolean(false);
            if (container.kind == Term::Object && container.object.kind == PrPdfKind_Array) {
                for (uint32_t i = 0; i < container.object.count; ++i) {
                    if (equality(termOf(resolve(validation, container.object.items[i])), item) == 1)
                        return boolean(true);
                }
                return boolean(false);
            }
            return truth(equality(container, item));
        }
        case PdfModelOp_ArrayLength:
        case PdfModelOp_StringLength: {
            bool known = false;
            PrPdfValue value = objectAt(validation, scope, node.a, &known);
            PrPdfKind kind = node.op == PdfModelOp_ArrayLength ? PrPdfKind_Array : PrPdfKind_String;
            return known && value.kind == kind ? number(value.count, true) : unknown();
        }
        case PdfModelOp_RectWidth:
        case PdfModelOp_RectHeight: {
            bool known = false;
            PrPdfValue value = objectAt(validation, scope, node.a, &known);
            if (!known || !isNumbers(validation, value, 4))
                return unknown();
            uint32_t at = node.op == PdfModelOp_RectWidth ? 0 : 1;
            PrPdfValue low = resolve(validation, value.items[at]);
            PrPdfValue high = resolve(validation, value.items[at + 2]);
            return number(prF64Abs(prPdfValueNumber(&high) - prPdfValueNumber(&low)), false);
        }
        case PdfModelOp_BitsClear:
        case PdfModelOp_BitsSet: {
            uint64_t bits = 0;
            int64_t mask = bitsOf(scope, node.a, node.b, &bits);
            if (mask < 0)
                return unknown();
            return boolean(node.op == PdfModelOp_BitsClear ? bits == 0 : bits == uint64_t(mask));
        }
        case PdfModelOp_IsHexString:
            if (scope.self == nullptr || scope.self->kind != PrPdfKind_String)
                return unknown();
            return boolean((scope.self->flags & PrPdfValueFlag_Hex) != 0);
        case PdfModelOp_IsFieldName: {
            // A partial field name does not contain a period (ISO 32000-2, 12.7.4.2).
            Term name = evaluate(validation, scope, node.a);
            if (name.kind != Term::String)
                return unknown();
            return boolean(prStringFindByte(prStringFromBytes(name.bytes), '.') == name.bytes.size);
        }
        case PdfModelOp_ArraySortAscending: {
            bool known = false;
            PrPdfValue array = objectAt(validation, scope, node.a, &known);
            if (!known || array.kind != PrPdfKind_Array || node.b == 0)
                return unknown();
            double previous = 0;
            for (uint32_t i = 0; i < array.count; i += node.b) {
                PrPdfValue item = resolve(validation, array.items[i]);
                if (!prPdfValueIsNumber(&item))
                    return unknown();
                if (i != 0 && prPdfValueNumber(&item) < previous)
                    return boolean(false);
                previous = prPdfValueNumber(&item);
            }
            return boolean(true);
        }
        case PdfModelOp_HasProcessColorants:
        case PdfModelOp_HasSpotColorants: {
            bool known = false;
            PrPdfValue array = objectAt(validation, scope, node.a, &known);
            int32_t count = known ? colorants(validation, array, node.op == PdfModelOp_HasProcessColorants) : -1;
            return count < 0 ? unknown() : boolean(count > 0);
        }
        case PdfModelOp_NotStandard14Font: {
            const PrPdfValue& font = validation.items.data[scope.item].value;
            PrPdfValue subtype = entry(validation, font, "Subtype");
            PrPdfValue base = entry(validation, font, "BaseFont");
            if (!prPdfValueIsName(&subtype, "Type1"))
                return boolean(true);
            if (base.kind != PrPdfKind_Name)
                return unknown();
            for (PrStringView name : kStandard14Fonts) {
                if (prPdfValueIsName(&base, name))
                    return boolean(false);
            }
            return boolean(true);
        }
        case PdfModelOp_IsPdfTagged: {
            PrPdfValue catalog = entry(validation, validation.trailer, "Root");
            PrPdfValue marked = entry(validation, entry(validation, catalog, "MarkInfo"), "Marked");
            return boolean(marked.kind == PrPdfKind_Boolean && marked.boolean);
        }
        case PdfModelOp_InKeyMap: {
            bool known = false;
            PrPdfValue map = objectAt(validation, scope, node.a, &known);
            if (!known || scope.self == nullptr || scope.self->kind != PrPdfKind_Name)
                return unknown();
            return boolean(isDictionary(map) && prPdfDictionaryFind(&map, prPdfValueName(scope.self)) != nullptr);
        }
        case PdfModelOp_FileSize:
            return number(double(prPdfFileSize(validation.file)), true);
        case PdfModelOp_NumberOfPages: {
            PrPdfValue pages = entry(validation, entry(validation, validation.trailer, "Root"), "Pages");
            PrPdfValue count = entry(validation, pages, "Count");
            return count.kind == PrPdfKind_Integer ? number(double(count.integer), true) : unknown();
        }
    }
    return unknown();
}

// Returns true if `expression` is none or does not evaluate to false.
bool holds(PdfValidation& validation, const Scope& scope, PdfModelExpression expression) {
    return expression == kPdfModelExpressionNone || truthOf(evaluate(validation, scope, expression)) != 0;
}

// Returns true if `expression` is none or evaluates to true. A condition that is unknown does not apply.
bool applies(PdfValidation& validation, const Scope& scope, PdfModelExpression expression) {
    return expression == kPdfModelExpressionNone || truthOf(evaluate(validation, scope, expression)) == 1;
}

// Returns true if `expression` is not none and evaluates to true.
bool isTrue(PdfValidation& validation, const Scope& scope, PdfModelExpression expression) {
    return expression != kPdfModelExpressionNone && truthOf(evaluate(validation, scope, expression)) == 1;
}

// ---------------------------------------------------------------------------------------------------------------------
// Types

// The choice of `key` that `value`, resolved, has: the first whose type admits it and whose gate allows the file's
// version, or else the first whose type admits it, or null.
const PdfModelChoice* PR_NULLABLE choiceOf(const PdfModelKey& key, PrPdfKind kind, PdfModelVersion version) {
    const PdfModelChoice* found = nullptr;
    for (uint32_t i = 0; i < key.choiceCount; ++i) {
        const PdfModelChoice& choice = kPdfModelChoices[key.firstChoice + i];
        if (!pdfModelValueTypeAdmits(choice.type, kind))
            continue;
        if (pdfModelGateAllows(choice.gate, version))
            return &choice;
        if (found == nullptr)
            found = &choice;
    }
    return found;
}

// Returns true if every possible value of `choice` is a literal, which a value that matches none of contradicts.
bool hasLiteralValues(const PdfModelChoice& choice) {
    if (choice.valueCount == 0)
        return false;
    for (uint32_t i = 0; i < choice.valueCount; ++i) {
        if (kPdfModelValues[choice.firstValue + i].kind != PdfModelValueKind_Literal)
            return false;
    }
    return true;
}

// Returns the possible value of `choice` that `term` equals, or null.
const PdfModelValue* PR_NULLABLE literalOf(PdfValidation& validation, const Scope& scope, const PdfModelChoice& choice,
        const Term& term) {
    for (uint32_t i = 0; i < choice.valueCount; ++i) {
        const PdfModelValue& value = kPdfModelValues[choice.firstValue + i];
        if (value.kind != PdfModelValueKind_Condition && equality(evaluate(validation, scope, value.value), term) == 1)
            return &value;
    }
    return nullptr;
}

// How well a value fits a type that a link leads to. Lower is better, field by field in order.
struct Fit {
    // The keys whose values contradict a fixed set of values, as a /Subtype of another type. These rule a type out.
    uint32_t mismatches;

    uint32_t misses;            // UINT32_MAX less the keys whose values match a fixed set, as /Type and /Subtype do
    uint32_t conflicts;         // the keys whose values have the wrong type, and the required keys that are absent
    uint32_t unknowns;          // the keys and elements that the type does not define
    uint32_t gated;             // 1 if the link's gate does not allow the file's version
};

bool fitsBetter(const Fit& a, const Fit& b) {
    if (a.mismatches != b.mismatches)
        return a.mismatches < b.mismatches;
    if (a.misses != b.misses)
        return a.misses < b.misses;
    if (a.conflicts != b.conflicts)
        return a.conflicts < b.conflicts;
    if (a.unknowns != b.unknowns)
        return a.unknowns < b.unknowns;
    return a.gated < b.gated;
}

// Scores the value `raw` of `key` of the item `item`. A value that a fixed set of values has matches, one that the set
// does not have mismatches, and so does one that the condition on its values rules out, as /Ff tells the kinds of
// button field apart.
void fitEntry(PdfValidation& validation, uint32_t item, const PdfModelKey& key, const PrPdfValue& raw, Fit& fit) {
    if (key.flags & PdfModelKeyFlag_Wildcard)
        return;
    PrPdfValue value = resolve(validation, raw);
    const PdfModelChoice* choice = choiceOf(key, value.kind, validation.version);
    if (choice == nullptr) {
        ++fit.conflicts;
        return;
    }
    Scope scope{item, &value, 0};
    if (hasLiteralValues(*choice)) {
        if (literalOf(validation, scope, *choice, termOf(value)) != nullptr)
            --fit.misses;
        else
            ++fit.mismatches;
    }
    if (truthOf(evaluate(validation, scope, choice->constraint)) == 0 && choice->constraint != kPdfModelExpressionNone)
        ++fit.mismatches;
}

void fitArray(PdfValidation& validation, uint32_t item, const PrPdfValue& value, PdfType type, Fit& fit) {
    const PdfModelType& model = kPdfModelTypes[type];
    PdfModelElements elements = pdfModelElements(type);
    for (uint32_t i = 0; i < value.count; ++i) {
        const PdfModelKey* key = pdfModelNextElement(&elements, resolve(validation, value.items[i]).kind);
        if (key == nullptr)
            ++fit.unknowns;
        else
            fitEntry(validation, item, *key, value.items[i], fit);
    }
    for (uint32_t i = value.count; i < elements.fixed; ++i) {
        if (kPdfModelKeys[model.firstKey + i].flags & PdfModelKeyFlag_Required)
            ++fit.conflicts;
    }
}

void fitDictionary(PdfValidation& validation, uint32_t item, const PrPdfValue& value, PdfType type, Fit& fit) {
    const PdfModelType& model = kPdfModelTypes[type];
    const PrPdfValue& entries = entriesOf(value);
    for (uint32_t i = 0; i < entries.count; ++i) {
        const PrPdfEntry& at = entries.entries[i];
        if (at.value.kind == PrPdfKind_Null)
            continue;
        const PdfModelKey* key = pdfModelFindKey(type, at.key);
        if (key == nullptr)
            ++fit.unknowns;
        else
            fitEntry(validation, item, *key, at.value, fit);
    }
    // The keys that are absent: an inherited value scores as the key's own, and a required key that has none conflicts.
    for (uint32_t i = 0; i < model.keyCount; ++i) {
        const PdfModelKey& key = kPdfModelKeys[model.firstKey + i];
        PrStringView name = pdfModelString(key.name);
        if ((key.flags & PdfModelKeyFlag_Wildcard) || key.since > validation.version ||
                entry(validation, entries, name).kind != PrPdfKind_Null)
            continue;
        PrPdfValue found = prPdfValueNull();
        if (key.flags & PdfModelKeyFlag_Inheritable)
            found = inherited(validation, value, name);
        if (found.kind != PrPdfKind_Null)
            fitEntry(validation, item, key, found, fit);
        else if (key.flags & PdfModelKeyFlag_Required)
            ++fit.conflicts;
    }
}

// Scores how well `value`, held by the item `holder`, fits `type`. Its conditions are evaluated with the value as a
// provisional item of the walk, which is removed after.
Fit fitOf(PdfValidation& validation, uint32_t holder, const PrPdfValue& value, PdfType type) {
    bool array = (kPdfModelTypes[type].flags & PdfModelTypeFlag_Array) != 0;
    if (array != (value.kind == PrPdfKind_Array))
        return Fit{.mismatches = UINT32_MAX};
    Fit fit{.misses = UINT32_MAX};
    validation.items.push(ValidationItem{value, type, holder, PrPdfReference{kPrPdfObjectNone, 0}, ""});
    uint32_t item = validation.items.count - 1;
    if (array)
        fitArray(validation, item, value, type, fit);
    else
        fitDictionary(validation, item, value, type, fit);
    validation.items.pop();
    return fit;
}

// Returns the link of `choice` that `value`, held by the item `holder`, fits best, or null if the choice has none. The
// first of equal links wins.
const PdfModelLink* PR_NULLABLE linkFor(PdfValidation& validation, uint32_t holder, const PdfModelChoice& choice,
        const PrPdfValue& value) {
    if (choice.linkCount == 0)
        return nullptr;
    const PdfModelLink* best = &kPdfModelLinks[choice.firstLink];
    if (choice.linkCount == 1)
        return best;
    Fit bestFit{};
    for (uint32_t i = 0; i < choice.linkCount; ++i) {
        const PdfModelLink& link = kPdfModelLinks[choice.firstLink + i];
        Fit fit = fitOf(validation, holder, value, link.type);
        fit.gated = pdfModelGateAllows(link.gate, validation.version) ? 0 : 1;
        if (i == 0 || fitsBetter(fit, bestFit)) {
            best = &link;
            bestFit = fit;
        }
    }
    return best;
}

// ---------------------------------------------------------------------------------------------------------------------
// The walk

// Appends `key` of a dictionary to `path`, as /Key, or an array's element, as [index].
PrStringView extend(PdfValidation& validation, PrStringView path, PrStringView key, bool element) {
    PrTextBuffer* out = &validation.detail;
    PR_ASSERT(prTextBufferView(out).size == 0);
    prTextBufferAppend(out, path);
    prTextBufferAppend(out, element ? "[" : "/");
    prTextBufferAppend(out, key);
    if (element)
        prTextBufferAppendChar(out, ']');
    PrStringView kept = keep(validation, prTextBufferView(out));
    prTextBufferClear(out);
    return kept;
}

// Adds the indirect object `object`, whose value is `value`, to the walk as `type`.
void reach(PdfValidation& validation, PrPdfReference object, const PrPdfValue& value, PdfType type, uint32_t holder) {
    validation.objectIndex.insert(object.number, validation.objects.count);
    validation.objects.push(ValidationObject{object.number, type});
    validation.items.push(ValidationItem{value, type, holder, object, ""});
}

// Adds the value `raw` to the walk as `type`, unless it is an indirect object that the walk has reached already. A
// direct value is held by `holder`, as `key` of the dictionary or array at `place`.
void enqueue(PdfValidation& validation, uint32_t holder, const Place& place, PrStringView key, bool element,
        const PrPdfValue& raw, const PrPdfValue& value, PdfType type) {
    if (raw.kind == PrPdfKind_Reference) {
        uint32_t number = raw.reference.number;
        uint32_t found = validation.objectIndex.find(number,
            [&](uint32_t at) { return validation.objects.data[at].number; });
        if (found != kHashMissing) {
            // The object is checked as the type that it was reached as first. It may be another type too, as a field
            // merged with its widget annotation (ISO 32000-2, 12.7.4.1), or a file specification that is both embedded
            // and associated, and conflicts if it does not fit the other: a key contradicts the other's values, has a
            // type that the other does not allow, or is absent and required.
            PdfType before = validation.objects.data[found].type;
            if (before == type || isUniversal(before) || isUniversal(type))
                return;
            Fit fit = fitOf(validation, holder, value, type);
            if (fit.mismatches != 0 || fit.conflicts != 0) {
                PrTextBuffer* out = &validation.detail;
                prTextBufferAppend(out, "links to object ");
                prTextBufferAppendU64(out, number, 10);
                prTextBufferAppend(out, " as ");
                prTextBufferAppend(out, pdfTypeName(type));
                prTextBufferAppend(out, ", which it does not fit, and was checked as ");
                prTextBufferAppend(out, pdfTypeName(before));
                report(validation, PrPdfFindingKind_TypeConflict, place, key);
            }
            return;
        }
        // The model links to any dictionary or array where it does not say what a value is, as a structure element's
        // object reference does (ISO 32000-2, 14.7.5.3). An object reached so is checked as it once the walk has
        // reached everything else, unless a link has given it a type of its own by then.
        if (isUniversal(type)) {
            validation.deferred.push(ValidationDeferred{raw.reference, value, type, holder});
            return;
        }
        reach(validation, raw.reference, value, type, holder);
        return;
    }
    PrStringView path = extend(validation, place.path, key, element);
    validation.items.push(ValidationItem{value, type, holder, place.object, path});
}

// Walks the name tree or number tree whose root is `raw`, the value of `key` of the item `holder`, and checks each of
// its values against `choice`: its links and whether it must be indirect.
void walkTree(PdfValidation& validation, uint32_t holder, PrStringView key, const PrPdfValue& raw, const PdfModelChoice& choice) {
    bool numbers = choice.type == PdfModelValueType_NumberTree;
    PrStringView leaves = numbers ? "Nums" : "Names";
    PrStringView typeName = pdfModelValueTypeName(choice.type);
    Place holderPlace = placeOf(validation, holder);
    Scope scope{holder, nullptr, 0};
    bool indirect =
        choice.reference == PdfModelReference_Indirect && applies(validation, scope, choice.referenceCondition);
    bool direct = choice.reference == PdfModelReference_Direct && applies(validation, scope, choice.referenceCondition);

    // The nodes to walk, each with where it is, and the objects of the nodes reached, so that a loop ends.
    struct Node {
        PrPdfValue value;
        Place place;
        uint32_t depth;
    };
    RawArray<Node> stack;
    RawArray<uint32_t> reached;
    Place rootPlace{raw.reference, "", typeName};
    if (raw.kind != PrPdfKind_Reference)
        rootPlace = Place{holderPlace.object, extend(validation, holderPlace.path, key, false), typeName};
    stack.push(Node{resolve(validation, raw), rootPlace, 0});
    while (stack.count != 0) {
        Node node = stack.data[stack.count - 1];
        stack.pop();
        if (!isDictionary(node.value) || node.depth >= kMaxDepth)
            continue;
        PrPdfValue kids = entry(validation, node.value, "Kids");
        if (kids.kind == PrPdfKind_Array) {
            for (uint32_t i = 0; i < kids.count; ++i) {
                const PrPdfValue& kid = kids.items[i];
                if (kid.kind != PrPdfKind_Reference) {
                    prTextBufferAppend(&validation.detail, "a tree's kid is not an indirect reference");
                    report(validation, PrPdfFindingKind_MustBeIndirect, node.place, "Kids");
                    continue;
                }
                bool seen = false;
                for (uint32_t k = 0; k < reached.count; ++k)
                    seen |= reached.data[k] == kid.reference.number;
                if (seen)
                    continue;
                reached.push(kid.reference.number);
                stack.push(Node{resolve(validation, kid), Place{kid.reference, "", typeName}, node.depth + 1});
            }
        } else if (kids.kind != PrPdfKind_Null) {
            prTextBufferAppend(&validation.detail, "is not an array");
            report(validation, PrPdfFindingKind_WrongType, node.place, "Kids");
        }
        PrPdfValue pairs = entry(validation, node.value, leaves);
        if (pairs.kind != PrPdfKind_Array) {
            if (pairs.kind != PrPdfKind_Null) {
                prTextBufferAppend(&validation.detail, "is not an array");
                report(validation, PrPdfFindingKind_WrongType, node.place, leaves);
            }
            continue;
        }
        Place pairsPlace{node.place.object, PrStringView{}, typeName};
        for (uint32_t i = 1; i < pairs.count; i += 2) {
            const PrPdfValue& leaf = pairs.items[i];
            char digits[kPrU64TextMaxBytes];
            PrStringView index{digits, prU64Format(i, digits, 10)};
            if (pairsPlace.path.data == nullptr)
                pairsPlace.path = extend(validation, node.place.path, leaves, false);
            bool isReference = leaf.kind == PrPdfKind_Reference;
            if (indirect && !isReference) {
                prTextBufferAppend(&validation.detail, "a value of the tree must be an indirect reference");
                report(validation, PrPdfFindingKind_MustBeIndirect, pairsPlace, index);
            } else if (direct && isReference) {
                prTextBufferAppend(&validation.detail, "a value of the tree must be direct");
                report(validation, PrPdfFindingKind_MustBeDirect, pairsPlace, index);
            }
            PrPdfValue value = resolve(validation, leaf);
            if (value.kind != PrPdfKind_Array && !isDictionary(value))
                continue;
            const PdfModelLink* link = linkFor(validation, holder, choice, value);
            if (link != nullptr)
                enqueue(validation, holder, pairsPlace, index, true, leaf, value, link->type);
        }
    }
    stack.reset();
    reached.reset();
}

// Appends the names of the types of `key`'s choices, separated by commas.
void appendTypes(PrTextBuffer* out, const PdfModelKey& key) {
    for (uint32_t i = 0; i < key.choiceCount; ++i) {
        if (i != 0)
            prTextBufferAppend(out, ", ");
        prTextBufferAppend(out, pdfModelValueTypeName(kPdfModelChoices[key.firstChoice + i].type));
    }
}

// Checks a value against the possible values of its choice.
void checkValues(PdfValidation& validation, const Scope& scope, const PdfModelChoice& choice, const Place& place,
        PrStringView name) {
    if (choice.valueCount == 0)
        return;
    const PrPdfValue& value = *scope.self;
    Term term = termOf(value);
    // A value that a condition requires must be that value.
    for (uint32_t i = 0; i < choice.valueCount; ++i) {
        const PdfModelValue& required = kPdfModelValues[choice.firstValue + i];
        if (required.kind != PdfModelValueKind_Required || !pdfModelGateAllows(required.gate, validation.version) ||
                !isTrue(validation, scope, required.condition))
            continue;
        if (equality(evaluate(validation, scope, required.value), term) == 0) {
            appendValue(&validation.detail, value);
            prTextBufferAppend(&validation.detail, " is not the value that the model requires here");
            report(validation, PrPdfFindingKind_WrongValue, place, name);
        }
        return;
    }
    const PdfModelValue* literal = literalOf(validation, scope, choice, term);
    if (literal != nullptr) {
        PrTextBuffer* out = &validation.detail;
        appendValue(out, value);
        PrStringView what = keep(validation, prTextBufferView(out));
        prTextBufferClear(out);
        reportGate(validation, literal->gate, place, name, what);
        return;
    }
    bool anyLiteral = false;
    for (uint32_t i = 0; i < choice.valueCount; ++i) {
        const PdfModelValue& possible = kPdfModelValues[choice.firstValue + i];
        if (possible.kind != PdfModelValueKind_Condition) {
            anyLiteral = true;
            continue;
        }
        if (holds(validation, scope, possible.value))
            return;
    }
    appendValue(&validation.detail, value);
    prTextBufferAppend(&validation.detail, anyLiteral ? " is not one of the values that the model allows" :
        " is outside the range that the model allows");
    report(validation, PrPdfFindingKind_WrongValue, place, name);
}

// Returns true if `text` is a date (ISO 32000-2, 7.9.4): D: and a year, then optional fields, each only after the one
// before it. The apostrophe that PDF 1.7 put after the minutes of the offset is allowed.
bool isDate(PrByteView bytes) {
    PrStringView text = prStringFromBytes(bytes);
    if (!prStringStartsWith(text, "D:"))
        return false;
    size_t at = 2;
    auto digits = [&](size_t count, uint32_t low, uint32_t high) {
        if (at + count > text.size)
            return false;
        uint32_t value = 0;
        for (size_t i = 0; i < count; ++i) {
            char c = text.data[at + i];
            if (c < '0' || c > '9')
                return false;
            value = value * 10 + uint32_t(c - '0');
        }
        at += count;
        return value >= low && value <= high;
    };
    if (!digits(4, 0, 9999))
        return false;
    // Month, day, hour, minute and second.
    constexpr uint32_t kLow[] = {1, 1, 0, 0, 0};
    constexpr uint32_t kHigh[] = {12, 31, 23, 59, 59};
    for (uint32_t field = 0; field < 5 && at < text.size && text.data[at] >= '0' && text.data[at] <= '9'; ++field) {
        if (!digits(2, kLow[field], kHigh[field]))
            return false;
    }
    if (at == text.size)
        return true;
    char sign = text.data[at++];
    if (sign != '+' && sign != '-' && sign != 'Z')
        return false;
    if (at == text.size)
        return true;
    if (!digits(2, 0, 23))
        return false;
    if (at == text.size)
        return true;
    if (text.data[at++] != '\'')
        return false;
    if (at == text.size)
        return true;
    if (!digits(2, 0, 59))
        return false;
    if (at < text.size && text.data[at] == '\'')
        ++at;
    return at == text.size;
}

// Checks what the type of `choice` restricts beyond its basic type.
void checkRestriction(PdfValidation& validation, const PdfModelChoice& choice, const PrPdfValue& value,
        const Place& place, PrStringView name) {
    PrTextBuffer* out = &validation.detail;
    switch (choice.type) {
        case PdfModelValueType_Rectangle:
        case PdfModelValueType_Matrix: {
            uint32_t count = choice.type == PdfModelValueType_Rectangle ? 4 : 6;
            if (!isNumbers(validation, value, count)) {
                prTextBufferAppend(out, "is not an array of ");
                prTextBufferAppendU64(out, count, 10);
                prTextBufferAppend(out, " numbers, as a ");
                prTextBufferAppend(out, pdfModelValueTypeName(choice.type));
                prTextBufferAppend(out, " is");
                report(validation, PrPdfFindingKind_WrongType, place, name);
            }
            return;
        }
        case PdfModelValueType_Date:
            if (!isDate(PrByteView{value.string, value.count})) {
                prTextBufferAppend(out, "is not a date (ISO 32000-2, 7.9.4)");
                report(validation, PrPdfFindingKind_WrongValue, place, name);
            }
            return;
        case PdfModelValueType_StringAscii:
            for (uint32_t i = 0; i < value.count; ++i) {
                if (value.string[i] >= 0x80) {
                    prTextBufferAppend(out, "is not a string of ASCII bytes");
                    report(validation, PrPdfFindingKind_WrongValue, place, name);
                    return;
                }
            }
            return;
        default:
            return;
    }
}

// Checks the value `raw` of `name`, a key or an element of the item `holder`, against `key`, and adds what it links to
// to the walk.
void checkEntry(PdfValidation& validation, uint32_t holder, PrStringView name, bool element, const PrPdfValue& raw,
        const PdfModelKey& key) {
    Place place = placeOf(validation, holder);
    bool isReference = raw.kind == PrPdfKind_Reference;
    PrPdfValue value = isReference ? resolve(validation, raw) : raw;
    // A null value of a dictionary, or a reference to an object that is not there, is the same as an absent key (ISO
    // 32000-2, 7.3.7 and 7.3.10).
    if (value.kind == PrPdfKind_Null && !element)
        return;
    Scope scope{holder, &value, 0};
    if (isTrue(validation, scope, key.ignore))
        return;
    reportGate(validation, PdfModelGate{key.since, kPdfModelVersionNone, key.deprecated}, place, name,
        element ? "the element" : "the key");
    const PdfModelChoice* choice = choiceOf(key, value.kind, validation.version);
    if (choice == nullptr) {
        PrTextBuffer* out = &validation.detail;
        prTextBufferAppend(out, "is ");
        appendValue(out, value);
        prTextBufferAppend(out, ", and the model allows ");
        appendTypes(out, key);
        report(validation, PrPdfFindingKind_WrongType, place, name);
        return;
    }
    if (choice->gate.since != kPdfModelVersionNone || choice->gate.before != kPdfModelVersionNone ||
            choice->gate.deprecated != kPdfModelVersionNone) {
        PrTextBuffer* out = &validation.detail;
        prTextBufferAppend(out, "a ");
        prTextBufferAppend(out, pdfModelValueTypeName(choice->type));
        PrStringView what = keep(validation, prTextBufferView(out));
        prTextBufferClear(out);
        reportGate(validation, choice->gate, place, name, what);
    }
    checkRestriction(validation, *choice, value, place, name);
    bool tree = choice->type == PdfModelValueType_NameTree || choice->type == PdfModelValueType_NumberTree;
    if (!tree && choice->reference != PdfModelReference_Any && applies(validation, scope, choice->referenceCondition)) {
        if (choice->reference == PdfModelReference_Indirect && !isReference) {
            prTextBufferAppend(&validation.detail, "must be an indirect reference");
            report(validation, PrPdfFindingKind_MustBeIndirect, place, name);
        } else if (choice->reference == PdfModelReference_Direct && isReference) {
            prTextBufferAppend(&validation.detail, "must be a direct object");
            report(validation, PrPdfFindingKind_MustBeDirect, place, name);
        }
    }
    checkValues(validation, scope, *choice, place, name);
    if (!holds(validation, scope, choice->constraint)) {
        prTextBufferAppend(&validation.detail, "does not meet the model's condition on its value");
        report(validation, PrPdfFindingKind_Constraint, place, name);
    }
    if (tree) {
        if (choice->linkCount != 0 || choice->reference != PdfModelReference_Any)
            walkTree(validation, holder, name, raw, *choice);
        return;
    }
    const PdfModelLink* link = linkFor(validation, holder, *choice, value);
    if (link == nullptr)
        return;
    reportGate(validation, link->gate, place, name, pdfTypeName(link->type));
    enqueue(validation, holder, place, name, element, raw, value, link->type);
}

// Checks a key that the model gives no type, which may still be one that any dictionary may have: a metadata stream
// (ISO 32000-2, 14.3.2, Table 348).
void checkUnknown(PdfValidation& validation, uint32_t holder, PrStringView name, bool element, const PrPdfValue& raw) {
    Place place = placeOf(validation, holder);
    if (!element && name == "Metadata") {
        PrPdfValue value = resolve(validation, raw);
        if (value.kind == PrPdfKind_Null)
            return;
        reportGate(validation, PdfModelGate{14, kPdfModelVersionNone, kPdfModelVersionNone}, place, name, "the key");
        if (value.kind != PrPdfKind_Stream || raw.kind != PrPdfKind_Reference) {
            prTextBufferAppend(&validation.detail, "is not an indirect reference to a metadata stream");
            report(validation, PrPdfFindingKind_WrongType, place, name);
            return;
        }
        enqueue(validation, holder, place, name, false, raw, value, PdfType_Metadata);
        return;
    }
    if (!element && resolve(validation, raw).kind == PrPdfKind_Null)
        return;
    prTextBufferAppend(&validation.detail, element ? "is past the elements that the model defines" :
        "is not a key that the model defines");
    report(validation, PrPdfFindingKind_UnknownKey, place, name);
}

// Reports `key` of the item `holder` if it is required and absent.
void checkRequired(PdfValidation& validation, uint32_t holder, PrStringView name, const PdfModelKey& key) {
    if (key.since > validation.version)
        return;
    Scope scope{holder, nullptr, 0};
    bool required = (key.flags & PdfModelKeyFlag_Required) || isTrue(validation, scope, key.required);
    if (!required || isTrue(validation, scope, key.ignore))
        return;
    const ValidationItem& item = validation.items.data[holder];
    if ((key.flags & PdfModelKeyFlag_Inheritable) && inherited(validation, item.value, name).kind != PrPdfKind_Null)
        return;
    prTextBufferAppend(&validation.detail, key.flags & PdfModelKeyFlag_Inheritable ? "is required, and not inherited" :
        "is required");
    report(validation, PrPdfFindingKind_RequiredMissing, placeOf(validation, holder), name);
}

// Returns the type that the dictionary item `index` also has, or kPdfTypeNone. A field that has one widget annotation
// may be one dictionary with it (ISO 32000-2, 12.7.4.1), which the model describes as two types: a field's type whose
// dictionary is a widget, or a widget whose dictionary has a key of the field's type that a widget does not.
PdfType companionOf(PdfValidation& validation, uint32_t index) {
    ValidationItem item = validation.items.data[index];
    const PrPdfValue& entries = entriesOf(item.value);
    if (isFieldType(item.type)) {
        PrPdfValue subtype = entry(validation, entries, "Subtype");
        return prPdfValueIsName(&subtype, "Widget") ? PdfType_AnnotWidget : kPdfTypeNone;
    }
    if (item.type != PdfType_AnnotWidget)
        return kPdfTypeNone;
    const PdfModelLink* link = linkFor(validation, item.parent, fieldTypes(), item.value);
    PR_ASSERT(link != nullptr);
    for (uint32_t i = 0; i < entries.count; ++i) {
        PrStringView name = entries.entries[i].key;
        if (exactKey(PdfType_AnnotWidget, name) == nullptr && exactKey(link->type, name) != nullptr)
            return link->type;
    }
    return kPdfTypeNone;
}

void checkDictionary(PdfValidation& validation, uint32_t index) {
    ValidationItem item = validation.items.data[index];
    const PrPdfValue& entries = entriesOf(item.value);
    PdfType companion = companionOf(validation, index);
    for (uint32_t i = 0; i < entries.count; ++i) {
        const PrPdfEntry& at = entries.entries[i];
        const PdfModelKey* key = pdfModelFindKey(item.type, at.key);
        if ((key == nullptr || (key->flags & PdfModelKeyFlag_Wildcard)) && companion != kPdfTypeNone) {
            const PdfModelKey* other = exactKey(companion, at.key);
            key = other != nullptr ? other : key;
        }
        if (key != nullptr)
            checkEntry(validation, index, at.key, false, at.value, *key);
        else
            checkUnknown(validation, index, at.key, false, at.value);
    }
    PdfType types[] = {item.type, companion};
    for (PdfType at : types) {
        if (at == kPdfTypeNone)
            continue;
        const PdfModelType& type = kPdfModelTypes[at];
        for (uint32_t i = 0; i < type.keyCount; ++i) {
            const PdfModelKey& key = kPdfModelKeys[type.firstKey + i];
            PrStringView name = pdfModelString(key.name);
            if (key.flags & PdfModelKeyFlag_Wildcard || entry(validation, entries, name).kind != PrPdfKind_Null)
                continue;
            if (at == companion && exactKey(item.type, name) != nullptr)
                continue;
            checkRequired(validation, index, name, key);
        }
    }
}

void checkArray(PdfValidation& validation, uint32_t index) {
    ValidationItem item = validation.items.data[index];
    const PdfModelType& type = kPdfModelTypes[item.type];
    char digits[kPrU64TextMaxBytes];
    PdfModelElements elements = pdfModelElements(item.type);
    for (uint32_t i = 0; i < item.value.count; ++i) {
        PrStringView name{digits, prU64Format(i, digits, 10)};
        const PdfModelKey* key = pdfModelNextElement(&elements, resolve(validation, item.value.items[i]).kind);
        if (key != nullptr)
            checkEntry(validation, index, name, true, item.value.items[i], *key);
        else
            checkUnknown(validation, index, name, true, item.value.items[i]);
    }
    // The rows that are past the end: the fixed ones, and the rest of a group that the array starts and does not end.
    uint32_t row = item.value.count;
    uint32_t end = elements.fixed;
    if (item.value.count >= elements.fixed) {
        row = elements.fixed + elements.at;
        end = elements.at != 0 ? type.keyCount : row;
    }
    for (uint32_t at = item.value.count; row < end; ++row, ++at) {
        PrStringView name{digits, prU64Format(at, digits, 10)};
        checkRequired(validation, index, name, kPdfModelKeys[type.firstKey + row]);
    }
}

void checkItem(PdfValidation& validation, uint32_t index) {
    const ValidationItem& item = validation.items.data[index];
    bool array = (kPdfModelTypes[item.type].flags & PdfModelTypeFlag_Array) != 0;
    if (array != (item.value.kind == PrPdfKind_Array)) {
        appendValue(&validation.detail, item.value);
        prTextBufferAppend(&validation.detail, array ? " is not an array" : " is not a dictionary");
        report(validation, PrPdfFindingKind_WrongType, placeOf(validation, index), "");
        return;
    }
    if (array)
        checkArray(validation, index);
    else
        checkDictionary(validation, index);
}

// The version of the model to validate `version` as: the latest that the model names at or before it.
PdfModelVersion modelVersion(PrPdfVersion version) {
    if (version.major >= 2)
        return 20;
    if (version.major == 1)
        return PdfModelVersion(10 + (version.minor <= 7 ? version.minor : 7));
    return 10;
}

// The file's own version: its header's, or its catalog's /Version if that is later (ISO 32000-2, 7.7.2).
PrPdfVersion effectiveVersion(PdfValidation& validation) {
    PrPdfVersion version = prPdfFileVersion(validation.file);
    PrPdfValue name = entry(validation, entry(validation, validation.trailer, "Root"), "Version");
    PrStringView text = prPdfValueName(&name);
    if (text.size == 3 && text.data[0] >= '1' && text.data[0] <= '9' && text.data[1] == '.' && text.data[2] >= '0' &&
            text.data[2] <= '9') {
        PrPdfVersion catalog{uint8_t(text.data[0] - '0'), uint8_t(text.data[2] - '0')};
        if (catalog.major > version.major || (catalog.major == version.major && catalog.minor > version.minor))
            version = catalog;
    }
    return version;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrPdfValidation : PdfValidation {};

PrStringView prPdfFindingKindName(PrPdfFindingKind kind) {
    PR_ASSERT(kind < PrPdfFindingKind_Count);
    return kFindingKindNames[kind];
}

PrPdfSeverity prPdfFindingKindSeverity(PrPdfFindingKind kind) {
    PR_ASSERT(kind < PrPdfFindingKind_Count);
    return kFindingKindSeverities[kind];
}

PrPdfValidationOptions prPdfValidationOptionsDefault(void) {
    return PrPdfValidationOptions{};
}

PrPdfValidation* prPdfValidationCreate(PrPdfFile* file, const PrPdfValidationOptions* PR_NULLABLE options) {
    PrPdfValidation* validation = allocZeroed<PrPdfValidation>();
    validation->file = file;
    validation->trailer = prPdfFileTrailer(file);
    PrPdfVersion version = options != nullptr ? options->version : PrPdfVersion{};
    validation->fileVersion = version.major != 0 ? version : effectiveVersion(*validation);
    validation->version = modelVersion(validation->fileVersion);
    validation->items.push(ValidationItem{
        validation->trailer, PdfType_FileTrailer, kItemNone,
        PrPdfReference{kPrPdfObjectNone, 0}, "",
    });
    uint32_t next = 0;
    while (true) {
        for (; next < validation->items.count; ++next)
            checkItem(*validation, next);
        if (validation->deferred.count == 0)
            break;
        // The objects that only a type for any dictionary or array reached. Checking them may reach more.
        RawArray<ValidationDeferred> deferred = validation->deferred;
        validation->deferred = RawArray<ValidationDeferred>{};
        for (uint32_t i = 0; i < deferred.count; ++i) {
            const ValidationDeferred& at = deferred.data[i];
            uint32_t number = at.object.number;
            if (validation->objectIndex.find(number, [&](uint32_t k) { return validation->objects.data[k].number; }) ==
                    kHashMissing)
                reach(*validation, at.object, at.value, at.type, at.holder);
        }
        deferred.reset();
    }
    return validation;
}

void prPdfValidationDestroy(PrPdfValidation* PR_NULLABLE validation) {
    if (validation == nullptr)
        return;
    validation->items.reset();
    validation->objects.reset();
    validation->objectIndex.reset();
    validation->deferred.reset();
    validation->findings.reset();
    validation->text.reset();
    prTextBufferReset(&validation->detail);
    prMemoryFree(validation);
}

PrPdfVersion prPdfValidationVersion(const PrPdfValidation* validation) {
    return validation->fileVersion;
}

uint32_t prPdfValidationFindingCount(const PrPdfValidation* validation) {
    return validation->findings.count;
}

PrPdfFinding prPdfValidationFinding(const PrPdfValidation* validation, uint32_t index) {
    PR_ASSERT(index < validation->findings.count);
    return validation->findings.data[index];
}

PrStringView prPdfValidationObjectType(const PrPdfValidation* validation, PrPdfReference object) {
    uint32_t found = validation->objectIndex.find(object.number,
        [&](uint32_t at) { return validation->objects.data[at].number; });
    if (found == kHashMissing)
        return PrStringView{nullptr, 0};
    return pdfTypeName(validation->objects.data[found].type);
}
