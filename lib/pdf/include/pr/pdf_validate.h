// Validation of a PDF file against the Arlington PDF Model (pdf-association/arlington-pdf-model), which describes each
// object of ISO 32000-2 as data: its keys or array elements, the types and values that each may hold, whether it is
// required, inheritable or indirect, and the versions that introduced and deprecated it.
//
// Validation walks the file's objects from its trailer through the links of the model, and gives each object it reaches
// a type of the model, such as Catalog or PageObject. Where a link leads to several types, the object takes the one it
// fits best: the one whose keys with fixed values, such as /Type and /Subtype, and whose conditions on values its
// values meet, then the one whose required keys it has, own or inherited, then the one that defines the most of its
// keys. Each object is checked against its type, and what it breaks is a finding. An indirect object is checked once,
// as the first type that reached it, except that a type for any dictionary or array yields to one that reaches it
// later. A field merged with its widget annotation is checked as both.
//
// Validation reads the file as pr/pdf_file.h reads it, and changes nothing of it. What the model's predicates say is
// checked where it depends on the file alone and costs little; tools/gen/gen_pdf.py says which.

#pragma once

#include "pr/base.h"
#include "pr/pdf.h"
#include "pr/pdf_file.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What a finding says of a value.
enum {
    PrPdfFindingKind_RequiredMissing,   // a required key or array element is absent, and not inherited
    PrPdfFindingKind_WrongType,         // a value of a type that the model does not allow there
    PrPdfFindingKind_WrongValue,        // a value outside the values that the model allows there
    PrPdfFindingKind_Constraint,        // a value that breaks a rule that relates it to other values
    PrPdfFindingKind_MustBeIndirect,    // a direct value that must be an indirect reference
    PrPdfFindingKind_MustBeDirect,      // an indirect reference to a value that must be direct
    PrPdfFindingKind_TypeConflict,      // an object that a link gives a type that it does not fit, besides its own
    PrPdfFindingKind_NewerVersion,      // a key, type or value that a version later than the file's introduced
    PrPdfFindingKind_Deprecated,        // a key, type or value that the file's version deprecates
    PrPdfFindingKind_UnknownKey,        // a key or array element that the model does not define
    PrPdfFindingKind_Count,
};
typedef uint8_t PrPdfFindingKind;

// How much a finding matters.
enum {
    PrPdfSeverity_Error,    // the file breaks a requirement of ISO 32000
    PrPdfSeverity_Warning,  // the file uses what its version does not have, or what it deprecates
    PrPdfSeverity_Note,     // the file holds what the model does not describe, as private data (Annex E)
};
typedef uint8_t PrPdfSeverity;

// Returns the name of `kind`, in lower case with words separated by hyphens, as "required-missing".
PrStringView prPdfFindingKindName(PrPdfFindingKind kind);

// Returns the severity of a finding of `kind`.
PrPdfSeverity prPdfFindingKindSeverity(PrPdfFindingKind kind);

// One finding, about a key or an element of a dictionary or an array. The views are valid until the validation is
// destroyed.
typedef struct PrPdfFinding {
    PrPdfFindingKind kind;

    // The nearest indirect object that holds the dictionary or array, or number kPrPdfObjectNone for the trailer.
    PrPdfReference object;

    // The keys and indices from `object` to the dictionary or array, as "/Resources/Font" or "/Kids[0]", or the empty
    // view if it is the object itself.
    PrStringView path;

    PrStringView type;          // the type of the model that the dictionary or array has, as "PageObject"
    PrStringView key;           // the key or the array index in decimal, or the empty view for the whole object
    PrStringView detail;        // what was found, for a person
} PrPdfFinding;

// How a file is validated.
typedef struct PrPdfValidationOptions {
    // The version to validate against, or 0.0 for the file's own: the version of its header, or of its catalog's
    // /Version if that is later (ISO 32000-2, 7.7.2).
    PrPdfVersion version;
} PrPdfValidationOptions;

// The file's own version.
PrPdfValidationOptions prPdfValidationOptionsDefault(void);

// The findings of a file's validation, and the type of each object that it reached.
typedef struct PrPdfValidation PrPdfValidation;

// Validates `file`, which must outlive the validation. A null `options` means the defaults. Every object that the walk
// reaches is resolved, so the cost is that of reading the file whole.
PrPdfValidation* prPdfValidationCreate(PrPdfFile* file, const PrPdfValidationOptions* PR_NULLABLE options);

// Frees the validation.
void prPdfValidationDestroy(PrPdfValidation* PR_NULLABLE validation);

// The version that the file was validated against.
PrPdfVersion prPdfValidationVersion(const PrPdfValidation* validation);

// Read the findings by count and index, in the order found.
uint32_t prPdfValidationFindingCount(const PrPdfValidation* validation);
PrPdfFinding prPdfValidationFinding(const PrPdfValidation* validation, uint32_t index);

// The type of the model that validation gave the indirect object `object`, or the null view if the walk did not reach
// it. The view is valid for the life of the program.
PrStringView prPdfValidationObjectType(const PrPdfValidation* validation, PrPdfReference object);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
