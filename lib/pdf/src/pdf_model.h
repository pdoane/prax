// The Arlington PDF Model (pdf-association/arlington-pdf-model) as tables: each object type of ISO 32000-2, its keys or
// array elements, the types and values that each may hold, and the types that its links lead to. tools/gen/gen_pdf.py
// writes the tables (pdf/src/pdf_model_data.h), and its docstring says how it reads the model's predicates. The
// validator checks a file against them, and the document model finds the keys of its objects through them.

#pragma once

#include "pr/base.h"
#include "pr/pdf.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// An object type of the model, such as PdfType_Catalog (pdf/src/pdf_model_data.h), or kPdfTypeNone.
typedef uint16_t PdfType;
constexpr PdfType kPdfTypeNone = 0xffff;

// A string of the model: a type's name, a key, a name or string that a value may be, or a path of keys.
typedef uint16_t PdfModelString;

// A node of an expression of the model, or kPdfModelExpressionNone.
typedef uint16_t PdfModelExpression;
constexpr PdfModelExpression kPdfModelExpressionNone = 0;

// A version of PDF as major * 10 + minor, as 17 for PDF 1.7, or kPdfModelVersionNone.
typedef uint8_t PdfModelVersion;
constexpr PdfModelVersion kPdfModelVersionNone = 0;

// The types of value that the model distinguishes. The ones after Stream are restrictions of the basic types of ISO
// 32000-2, 7.3, which the model names apart.
enum : uint8_t {
    PdfModelValueType_Array,
    PdfModelValueType_Boolean,
    PdfModelValueType_Dictionary,
    PdfModelValueType_Integer,
    PdfModelValueType_Name,
    PdfModelValueType_Null,
    PdfModelValueType_Number,       // an integer or a real
    PdfModelValueType_Stream,
    PdfModelValueType_String,
    PdfModelValueType_Bitmask,      // an integer whose bits are flags
    PdfModelValueType_Date,         // a string of a date (ISO 32000-2, 7.9.4)
    PdfModelValueType_Matrix,       // an array of six numbers
    PdfModelValueType_NameTree,     // a name tree (ISO 32000-2, 7.9.6), whose values the links describe
    PdfModelValueType_NumberTree,   // a number tree (ISO 32000-2, 7.9.7), whose values the links describe
    PdfModelValueType_Rectangle,    // an array of four numbers
    PdfModelValueType_StringAscii,  // a string of ASCII bytes
    PdfModelValueType_StringByte,   // a string of bytes, which is not text
    PdfModelValueType_StringText,   // a text string (ISO 32000-2, 7.9.2.2)
    PdfModelValueType_Count,
};
typedef uint8_t PdfModelValueType;

// The operations of an expression. Each node takes up to two operands, `a` and `b`, whose meaning the operation gives:
// a node is an expression, a string, a version, a number of kPdfModelNumbers, or a count.
//
// An expression evaluates to a value, or to unknown if the model's predicate is one that the validator does not
// evaluate or a value that it needs is absent. Not, And and Or follow three-valued logic, and a comparison with an
// unknown operand is unknown.
enum : uint8_t {
    PdfModelOp_Unknown,             // a predicate that is not evaluated
    PdfModelOp_Boolean,             // a: 0 or 1
    PdfModelOp_Null,
    PdfModelOp_Integer,             // a: the number
    PdfModelOp_Real,                // a: the number
    PdfModelOp_Name,                // a: the string
    PdfModelOp_String,              // a: the string
    PdfModelOp_Self,                // the value of the key or element that the expression belongs to
    PdfModelOp_Value,               // a: the path of a value (PdfModelPath), which is absent if no such value is there
    PdfModelOp_Present,             // a: the path; true if a value is there
    PdfModelOp_PresentImplies,      // a: the path, b: an expression that must hold if a value is there
    PdfModelOp_Not,                 // a
    PdfModelOp_And,                 // a and b
    PdfModelOp_Or,
    PdfModelOp_Equal,
    PdfModelOp_NotEqual,
    PdfModelOp_Less,
    PdfModelOp_LessEqual,
    PdfModelOp_Greater,
    PdfModelOp_GreaterEqual,
    PdfModelOp_Add,
    PdfModelOp_Subtract,
    PdfModelOp_Multiply,
    PdfModelOp_Modulo,

    // Version gates. a: the version, with kPdfModelGateOutsideTrue added if a gate whose version does not match is true
    // rather than false. b: the expression that the gate applies to, or none for the gate alone. A gate that applies a
    // statement, such as fn:SinceVersion(1.6,X), says that X holds in those versions and says nothing about the others.
    // The outside value is what "nothing" means to the field that holds it: not required, or no constraint.
    PdfModelOp_SinceVersion,        // the version or later
    PdfModelOp_BeforeVersion,       // earlier than the version
    PdfModelOp_IsVersion,           // the version alone

    PdfModelOp_Contains,            // a: an array or a value, b: a value; true if the value or an element equals b
    PdfModelOp_ArrayLength,         // a: the path of an array
    PdfModelOp_StringLength,        // a: the path of a string
    PdfModelOp_RectWidth,           // a: the path of a rectangle
    PdfModelOp_RectHeight,
    PdfModelOp_BitsClear,           // a, b: the first and last bits of Self, from 1 for the low bit, all clear
    PdfModelOp_BitsSet,             // the same, all set
    PdfModelOp_IsHexString,         // true if Self is a string written in hexadecimal
    PdfModelOp_IsFieldName,         // a: a value; true if it is a string that is a partial field name (12.7.4.2)
    PdfModelOp_ArraySortAscending,  // a: the path of an array, b: the step between the elements compared
    PdfModelOp_HasProcessColorants, // a: the path of an array of names, one of them a process colorant
    PdfModelOp_HasSpotColorants,    // a: the path of an array of names, of which one is not a process colorant
    PdfModelOp_NotStandard14Font,   // true if the object is not a font of the standard 14 (ISO 32000-2, 9.6.2.2)
    PdfModelOp_IsPdfTagged,         // true if the catalog's /MarkInfo has /Marked true
    PdfModelOp_InKeyMap,            // a: the path of a dictionary that has Self, a name, as a key
    PdfModelOp_FileSize,            // the size of the file in bytes
    PdfModelOp_NumberOfPages,       // the /Count of the page tree's root
    PdfModelOp_Count,
};
typedef uint8_t PdfModelOp;

// Added to a version gate's version if the gate is true outside its versions.
constexpr uint16_t kPdfModelGateOutsideTrue = 0x100;

// A node of an expression.
struct PdfModelNode {
    PdfModelOp op;
    uint8_t _pad;
    uint16_t a;
    uint16_t b;
};

// A path of values, as the model writes it: keys and array indices separated by "::", from the object that holds the
// expression. "parent" steps to the object that holds that object, "trailer" starts at the file's trailer, and "*" is
// any key. A path is a string of the model.
typedef PdfModelString PdfModelPath;

// The versions in which a part of the model holds: from `since`, before `before`, and deprecated from `deprecated`,
// each kPdfModelVersionNone if it has no such bound.
struct PdfModelGate {
    PdfModelVersion since;
    PdfModelVersion before;
    PdfModelVersion deprecated;
};

// What a possible value of a choice is.
enum : uint8_t {
    PdfModelValueKind_Literal,      // the value, a literal expression
    PdfModelValueKind_Condition,    // a value for which the expression holds
    PdfModelValueKind_Required,     // the literal value, which the value must be if the condition holds
};
typedef uint8_t PdfModelValueKind;

// One of the values that a choice allows.
struct PdfModelValue {
    PdfModelExpression value;
    PdfModelExpression condition;   // Required: when the value must be this one
    PdfModelGate gate;
    PdfModelValueKind kind;
};

// A type that a choice's link leads to.
struct PdfModelLink {
    PdfType type;
    PdfModelGate gate;
    uint8_t _pad;
};

// Whether a value must be an indirect reference.
enum : uint8_t {
    PdfModelReference_Any,
    PdfModelReference_Indirect,     // an indirect reference (ISO 32000-2, 7.3.10)
    PdfModelReference_Direct,       // a direct object
};
typedef uint8_t PdfModelReference;

// One type that a key's value may have, with what the model says of a value of that type. The links of an array, a
// dictionary or a stream lead to the types that the value may be, and those of a name tree or a number tree to the
// types of the tree's values.
struct PdfModelChoice {
    uint16_t firstLink;             // kPdfModelLinks[firstLink, firstLink + linkCount)
    uint16_t firstValue;            // kPdfModelValues[firstValue, firstValue + valueCount)

    // The value must be as `reference` says if the condition holds, or always if it is none. Of a tree, this is what
    // the tree's values must be.
    PdfModelExpression referenceCondition;

    PdfModelExpression constraint;  // a condition that a value of the choice must meet, or none
    uint8_t linkCount;
    uint8_t valueCount;             // zero if any value of the type is allowed
    PdfModelValueType type;
    PdfModelReference reference;
    PdfModelGate gate;
    uint8_t _pad;
};

// Facts about a key.
enum : uint8_t {
    PdfModelKeyFlag_Required = 1u << 0,     // always required, or required if `required` holds
    PdfModelKeyFlag_Inheritable = 1u << 1,  // inherited from the /Parent chain if absent (ISO 32000-2, 7.7.3.4)
    PdfModelKeyFlag_Wildcard = 1u << 2,     // any key, or any array element
    PdfModelKeyFlag_Repeat = 1u << 3,       // an array element of the group that repeats to the array's end
    PdfModelKeyFlag_Extension = 1u << 4,    // defined by an extension of PDF, not by ISO 32000
};
typedef uint8_t PdfModelKeyFlags;

// A key of a dictionary, or an element of an array.
struct PdfModelKey {
    PdfModelString name;             // the key, or the array index in decimal
    uint16_t firstChoice;            // kPdfModelChoices[firstChoice, firstChoice + choiceCount)
    PdfModelExpression required;     // the condition under which the key is required, if the flag is not set
    PdfModelExpression ignore;       // a condition under which the model ignores the key, or none
    PdfModelExpression defaultValue; // the value of an absent key, a literal or a path, or none
    uint8_t choiceCount;
    PdfModelKeyFlags flags;
    PdfModelVersion since;          // the version that introduced the key
    PdfModelVersion deprecated;     // the version that deprecated it, or kPdfModelVersionNone
};

// Facts about an object type.
enum : uint8_t {
    PdfModelTypeFlag_Array = 1u << 0,       // an array, whose keys are its elements in order
    PdfModelTypeFlag_Wildcard = 1u << 1,    // the last key is a wildcard, which matches any other key or element
};
typedef uint8_t PdfModelTypeFlags;

// An object type. A dictionary's keys are sorted by name, apart from a wildcard, which is last. An array's keys are its
// elements in order: the fixed elements, then the group that repeats (PdfModelKeyFlag_Repeat) or the wildcard.
struct PdfModelType {
    PdfModelString name;
    uint16_t firstKey;              // kPdfModelKeys[firstKey, firstKey + keyCount)
    uint8_t keyCount;
    PdfModelTypeFlags flags;
};

// Returns the text of `string`.
PrStringView pdfModelString(PdfModelString string);

// Returns the type named `name`, or kPdfTypeNone.
PdfType pdfTypeFromName(PrStringView name);

// The name of `type`.
PrStringView pdfTypeName(PdfType type);

// Returns the key of the dictionary type `type` named `name`, or its wildcard, or null if it has neither.
const PdfModelKey* PR_NULLABLE pdfModelFindKey(PdfType type, PrStringView name);

// The rows of an array type that the elements of an array match, in order: the fixed rows, and then the wildcard or the
// group that repeats. An optional row of the group that an element is not of a type of is passed over, as the revision
// number that may follow each attribute object of a structure element (ISO 32000-2, 14.7.6.3).
struct PdfModelElements {
    PdfType type;
    uint32_t fixed;             // the rows before the wildcard or the group
    uint32_t next;              // the element that comes next
    uint32_t at;                // the row of the group that the next element starts at, from `fixed`
};

// Returns the cursor at the first element of an array of the array type `type`.
PdfModelElements pdfModelElements(PdfType type);

// Returns the row that the next element, a value of `kind` once resolved, matches, and moves past it. Returns null if
// the type has no row for the element.
const PdfModelKey* PR_NULLABLE pdfModelNextElement(PdfModelElements* elements, PrPdfKind kind);

// Returns true if one of the choices of `key` admits a value of `kind` (pdfModelValueTypeAdmits).
bool pdfModelKeyAdmits(const PdfModelKey& key, PrPdfKind kind);

// The version of `version`, which is kPdfModelVersionNone if the model does not name it.
PdfModelVersion pdfModelVersionFrom(PrPdfVersion version);

// Returns true if `gate` allows `version`: it is at or after `since` and before `before`. Deprecation does not
// disallow.
bool pdfModelGateAllows(PdfModelGate gate, PdfModelVersion version);

// Returns true if a value of `kind`, resolved, is of the basic type that `type` restricts. Whether it meets the
// restriction, such as a rectangle's four numbers, is for the caller to check.
bool pdfModelValueTypeAdmits(PdfModelValueType type, PrPdfKind kind);

// The name that the model gives `type`, as "string-text".
PrStringView pdfModelValueTypeName(PdfModelValueType type);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
