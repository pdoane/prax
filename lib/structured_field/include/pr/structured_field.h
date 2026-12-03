// Structured field values (RFC 9651): the items, lists and dictionaries in which HTTP fields such as
// Cross-Origin-Opener-Policy are written.
//
// A field is parsed as the type that its specification gives it. A value that does not parse is treated as absent, and
// the specification of each field says what follows, usually that the field is ignored.
//
// RFC 9651 - https://www.rfc-editor.org/rfc/rfc9651

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The type of a field's top-level value (RFC 9651 3).
enum {
    PrStructuredFieldKind_Item,
    PrStructuredFieldKind_List,
    PrStructuredFieldKind_Dictionary,
};
typedef uint8_t PrStructuredFieldKind;

// The type of a bare item (RFC 9651 3.3), and the member of PrStructuredFieldBareItem that holds its value.
enum {
    PrStructuredFieldBareItemType_Integer,          // in integer
    PrStructuredFieldBareItemType_Decimal,          // in decimal
    PrStructuredFieldBareItemType_String,           // in text: ASCII, unescaped, without quotes
    PrStructuredFieldBareItemType_Token,            // in text
    PrStructuredFieldBareItemType_ByteSequence,     // in bytes, decoded from base64
    PrStructuredFieldBareItemType_Boolean,          // in boolean
    PrStructuredFieldBareItemType_Date,             // in integer: seconds since the Unix epoch
    PrStructuredFieldBareItemType_DisplayString,    // in text: UTF-8, percent-decoded
};
typedef uint8_t PrStructuredFieldBareItemType;

// A bare item: an integer, a decimal, a string, a token, a byte sequence, a boolean, a date or a display string.
typedef struct PrStructuredFieldBareItem {
    PrStructuredFieldBareItemType type;
    bool boolean;
    int64_t integer;    // magnitude at most 999,999,999,999,999
    double decimal;     // at most 12 integer digits and 3 fractional digits
    PrStringView text;
    PrByteView bytes;
} PrStructuredFieldBareItem;

// A parameter of an item or an inner list. The key is lowercase. A parameter written without a value has the Boolean
// value true.
typedef struct PrStructuredFieldParameter {
    PrStringView key;
    PrStructuredFieldBareItem value;
} PrStructuredFieldParameter;

// A bare item and its parameters. The parameters are in the order in which their keys first appear. A repeated key has
// the value of its last appearance.
typedef struct PrStructuredFieldItem {
    PrStructuredFieldBareItem value;
    const PrStructuredFieldParameter* PR_NULLABLE parameters;
    uint32_t parameterCount;
} PrStructuredFieldItem;

// A member of a list or a dictionary: an item, or an inner list of items with its own parameters. A dictionary member
// has a lowercase key, and a list member has the empty key.
typedef struct PrStructuredFieldMember {
    PrStringView key;
    bool innerList;
    PrStructuredFieldItem item;

    // The items and parameters of an inner list. Used if `innerList` is true.
    const PrStructuredFieldItem* PR_NULLABLE items;
    uint32_t itemCount;
    const PrStructuredFieldParameter* PR_NULLABLE parameters;
    uint32_t parameterCount;
} PrStructuredFieldMember;

// A parsed field value. It owns the storage that its members, items and parameters point to.
typedef struct PrStructuredField PrStructuredField;

// Parses `text` as a field of `kind` (RFC 9651 4.2) and writes the value to `*out`. `text` is the field value, with the
// values of repeated field lines joined by commas. The caller handles an absent field before calling. Returns
// InvalidData, and writes null, if `text` does not parse as `kind`.
PrStatus prStructuredFieldCreate(PrStringView text, PrStructuredFieldKind kind,
    PrStructuredField* PR_NULLABLE* PR_NONNULL out);
void prStructuredFieldDestroy(PrStructuredField* PR_NULLABLE field);

// Returns the item of a field created as an Item.
const PrStructuredFieldItem* prStructuredFieldItem(const PrStructuredField* field);

// The members of a field created as a List or a Dictionary, in the field's order, valid while the field lives. A
// repeated dictionary key keeps the position of its first appearance and the value of its last.
uint32_t prStructuredFieldMemberCount(const PrStructuredField* field);
const PrStructuredFieldMember* PR_NULLABLE prStructuredFieldMembers(const PrStructuredField* field);

// Returns the parameter of `parameters` with the key `key`, or null for none.
const PrStructuredFieldParameter* PR_NULLABLE prStructuredFieldParameter(
    const PrStructuredFieldParameter* PR_NULLABLE parameters, uint32_t count, PrStringView key);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
