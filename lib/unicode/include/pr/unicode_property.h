// The sets of code points that Unicode properties name, by the names that ECMAScript's property escapes read: a binary
// property, a General_Category value, or a value of Script or Script_Extensions
// (ecma262/#sec-runtime-semantics-unicodematchproperty-p,
// ecma262/#sec-runtime-semantics-unicodematchpropertyvalue-p-v).
//
// tools/gen/gen_unicode.py takes the sets from the Unicode Character Database.

#pragma once

#include "pr/base.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The code points from `first` to `last`, both included.
typedef struct PrUnicodeRange {
    uint32_t first;
    uint32_t last;
} PrUnicodeRange;

// A set of code points that a property names.
typedef uint16_t PrUnicodePropertySet;

// Finds the set that `name` and `value` name, each matched exactly, as `\p{name=value}` reads them: `name` is
// General_Category, Script or Script_Extensions, or its alias, and `value` is one of its values' names or aliases in
// PropertyValueAliases.txt. With the null view for `value`, as `\p{name}` reads it, `name` is a binary property of
// ECMAScript's table or its alias, a General_Category value, or a property of strings
// (ecma262/#table-binary-unicode-properties-of-strings), which only the v flag reads. Returns false for any other
// names.
bool prUnicodePropertyFind(PrStringView name, PrStringView value, PrUnicodePropertySet* out);

// Finds the set of the Script value that Scripts.txt lists whose long name in PropertyValueAliases.txt is `name`,
// matched exactly, as "Greek" is and "Grek" is not.
bool prUnicodeScriptFind(PrStringView name, PrUnicodePropertySet* out);

// Writes the set's code points to `out` as ranges, in order, none overlapping or adjacent, up to `capacity`, and
// returns how many there are.
uint32_t prUnicodePropertyRanges(PrUnicodePropertySet set, PrUnicodeRange* PR_NULLABLE out, uint32_t capacity);

// Returns true if the set is a property of strings, which holds strings of more than one code point besides the code
// points that prUnicodePropertyRanges writes.
bool prUnicodePropertyHasStrings(PrUnicodePropertySet set);

// Writes the set's strings of more than one code point to `out`, each as its count of code points and then the code
// points, up to `capacity` values, and returns how many values there are.
uint32_t prUnicodePropertyStrings(PrUnicodePropertySet set, uint32_t* PR_NULLABLE out, uint32_t capacity);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
