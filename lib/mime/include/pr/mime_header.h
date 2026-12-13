// Header field values (RFC 5322 and MIME): reading them into UTF-8 and writing them from it. The values are
// unstructured text, address lists, message identifiers, dates, parameters such as those of Content-Type, and
// Authentication-Results.
//
// Each reader takes the value as it appears after the field's colon, including any folded lines. Reading is lenient,
// because real mail often breaks the rules. It accepts the obsolete syntax of RFC 5322 section 4, encoded words in
// places where RFC 2047 does not allow them, and 8-bit text, which it reads as UTF-8. Reading never fails. Bytes that
// are invalid in their charset become U+FFFD, and a charset that the Encoding Standard does not define is read as
// UTF-8.
//
// rfc5322 - https://www.rfc-editor.org/rfc/rfc5322
// rfc2047 - https://www.rfc-editor.org/rfc/rfc2047
// rfc2231 - https://www.rfc-editor.org/rfc/rfc2231
// rfc8601 - https://www.rfc-editor.org/rfc/rfc8601

#pragma once

#include "pr/base.h"
#include "pr/date_time.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Text

// Decodes `value`, the value of an unstructured field such as Subject, and appends it to `out` as UTF-8. Folded lines
// are joined and encoded words are decoded (RFC 2047 section 6). Whitespace between two encoded words is dropped.
// Adjacent encoded words in the same charset are decoded together, so that a character split across them comes out
// whole.
void prMimeHeaderDecodeText(PrStringView value, PrTextBuffer* out);

// Encodes `text`, which is UTF-8, as the value of an unstructured field and appends it to `out`. `used` is the number
// of characters that the field's name and colon take on the first line. ASCII text is written unchanged. Other text is
// written as UTF-8 encoded words (RFC 2047 section 4.1). Long values are folded at whitespace to keep lines within 78
// characters where possible.
void prMimeHeaderEncodeText(PrStringView text, uint32_t used, PrTextBuffer* out);

// ---------------------------------------------------------------------------------------------------------------------
// Addresses

// A mailbox in an address list. `name` and `group` are decoded to UTF-8.
typedef struct PrMimeAddress {
    PrStringView name;      // the display name, or an empty view if there is none
    PrStringView address;   // the addr-spec, such as "user@example.com", without comments or folding whitespace
    PrStringView group;     // the display name of the group that contains the mailbox, or an empty view if none
} PrMimeAddress;

// The mailboxes of an address list, such as the value of a From, To or Cc field.
typedef struct PrMimeAddressList PrMimeAddressList;

// Parses the address list in `value` (RFC 5322 section 3.4). For a mailbox without angle brackets, a comment after the
// address supplies the display name, as in "user@example.com (User)". An empty group contributes no mailboxes.
PrMimeAddressList* prMimeAddressListCreate(PrStringView value);

// Frees the list and its mailboxes.
void prMimeAddressListDestroy(PrMimeAddressList* PR_NULLABLE list);

// Returns the number of mailboxes in the list.
uint32_t prMimeAddressListCount(const PrMimeAddressList* list);

// Returns the mailboxes of the list in order, or null if it has none. They are valid until the list is destroyed.
const PrMimeAddress* PR_NULLABLE prMimeAddressListItems(const PrMimeAddressList* list);

// Encodes the `count` mailboxes in `addresses` as the value of an address field and appends them to `out`. `used` is
// the number of characters that the field's name and colon take on the first line. A mailbox is written as its address
// alone, or as its display name followed by its address in angle brackets. A non-ASCII display name is written as
// encoded words (RFC 2047 section 5). An address is written as an addr-spec that names the same mailbox: a local part
// that an atom cannot hold, as "john smith", is quoted, and a domain literal is kept. Control characters are left out,
// and so is what could end the address or open what swallows the addresses after it, from an address without an "@" or
// a domain that is neither a dot-atom nor a domain literal. An address longer than any line can hold, which no server
// could deliver to, is left out. Groups are not written. Lines are folded between mailboxes.
void prMimeHeaderEncodeAddresses(const PrMimeAddress* PR_NULLABLE addresses, uint32_t count, uint32_t used,
    PrTextBuffer* out);

// How to format a mailbox for display.
enum {
    PrMimeAddressShow_Name,     // the display name, or the address if there is no display name
    PrMimeAddressShow_Full,     // the display name followed by the address in angle brackets, or the address alone if
                                // there is no display name to show (prMimeAddressShownName)
};
typedef uint8_t PrMimeAddressShow;

// Appends the mailboxes of the address list in `value` to `out`, formatted for display as `show` says and separated by
// commas.
void prMimeHeaderAppendShown(PrStringView value, PrMimeAddressShow show, PrTextBuffer* out);

// Returns the display name to show beside the address of `address`, with any single quotes that the sender put around
// it removed. Returns an empty view if there is no display name, or if it only repeats the address. The view points
// into the display name.
PrStringView prMimeAddressShownName(const PrMimeAddress* address);

// Appends the address of the first mailbox in the address list `value` to `out` and returns true. Returns false if the
// list has no mailboxes.
bool prMimeHeaderFirstAddress(PrStringView value, PrTextBuffer* out);

// Returns the domain of the addr-spec `address`: the part after its last "@", or an empty view if it has no "@". The
// view points into `address`.
PrStringView prMimeAddressDomain(PrStringView address);

// ---------------------------------------------------------------------------------------------------------------------
// Message identifiers

// Reads the next message identifier from `*rest`, which holds what remains of a Message-ID, In-Reply-To or References
// field. Writes the identifier to `*out` without angle brackets, and advances `*rest` past it. Some mailers omit the
// angle brackets, so a bare word that contains "@" is also read as an identifier. Returns false and writes the null
// view when no identifier remains. The view points into the field's value.
bool prMimeHeaderNextMessageId(PrStringView* rest, PrStringView* out);

// Appends a new message identifier, without angle brackets, to `out`: random letters and digits, then "@" and `domain`.
void prMimeHeaderNewMessageId(PrStringView domain, PrTextBuffer* out);

// Appends the URL that names identifier `id`, without angle brackets, to `out` (RFC 2392): `scheme`, "mid" for a
// message's Message-ID or "cid" for a part's Content-ID, then ":" and the identifier, with each byte that a URL's path
// cannot hold, and "%", percent-encoded.
void prMimeHeaderAppendIdUrl(PrStringView scheme, PrStringView id, PrTextBuffer* out);

// Appends the identifier that `url` names to `out`, without angle brackets and percent-decoded, and returns true, if
// `url` is a URL of `scheme`, "mid" or "cid", in any case (RFC 2392). Otherwise returns false and appends nothing.
// Identifiers are compared as they are: two that differ in case name different messages or parts.
bool prMimeHeaderIdOfUrl(PrStringView url, PrStringView scheme, PrTextBuffer* out);

// ---------------------------------------------------------------------------------------------------------------------
// Dates

// Parses `value`, the value of a Date field (RFC 5322 section 3.3), into `*out`, ignoring comments and folding
// whitespace. Returns false and leaves `*out` unchanged if `value` is not a valid date.
bool prMimeHeaderDate(PrStringView value, PrDateTime* out);

// ---------------------------------------------------------------------------------------------------------------------
// Parameters

// A parameter of a field. `name` is in ASCII lowercase and `value` is UTF-8.
typedef struct PrMimeParameter {
    PrStringView name;
    PrStringView value;
} PrMimeParameter;

// The value of a field that consists of a word and its parameters, such as Content-Type or Content-Disposition (RFC
// 2045 section 5.1).
typedef struct PrMimeParameterList PrMimeParameterList;

// Parses the word and the parameters in `value`. A parameter's value is a token or a quoted string. If a mailer left
// spaces in it without quoting it, the value runs to the next semicolon. Parameters that are split into sections or
// encoded with a charset are joined and decoded (RFC 2231 sections 3 and 4). The encoded form takes precedence over a
// plain parameter of the same name. Encoded words in a plain value are also decoded, because many mailers encode file
// names that way.
PrMimeParameterList* prMimeParameterListCreate(PrStringView value);

// Frees the list and its parameters.
void prMimeParameterListDestroy(PrMimeParameterList* PR_NULLABLE list);

// Returns the word before the parameters, such as "text/plain" or "attachment", in ASCII lowercase and without
// whitespace or comments.
PrStringView prMimeParameterListValue(const PrMimeParameterList* list);

// Returns the number of parameters in the list.
uint32_t prMimeParameterListCount(const PrMimeParameterList* list);

// Returns the parameters in the order in which their first sections appear, or null if there are none. They remain
// valid until the list is destroyed.
const PrMimeParameter* PR_NULLABLE prMimeParameterListItems(const PrMimeParameterList* list);

// Returns the value of the parameter `name`, matched without regard to ASCII case, or the null view if there is no such
// parameter. The view remains valid until the list is destroyed.
PrStringView prMimeParameterListFind(const PrMimeParameterList* list, PrStringView name);

// Appends `; name=value` to `out`, folding the line before the parameter. `value` is UTF-8. It is written as a token if
// it is one, as a quoted string if it is other ASCII, and otherwise encoded with its charset (RFC 2231 section 4).
void prMimeHeaderEncodeParameter(PrStringView name, PrStringView value, PrTextBuffer* out);

// ---------------------------------------------------------------------------------------------------------------------
// Authentication results

// A property of an authentication result (RFC 8601 section 2.2): something that its method checked. For example,
// `header.from=example.com` has type "header", name "from" and value "example.com". The type and the name are in ASCII
// lowercase.
typedef struct PrMimeAuthProperty {
    PrStringView type;
    PrStringView name;
    PrStringView value;
} PrMimeAuthProperty;

// The result of one method by which a server checked a message, such as `dmarc=pass header.from=example.com`. The
// method and the result are in ASCII lowercase. `reason` is the text of the result's reason, or the null view if there
// is none.
typedef struct PrMimeAuthResult {
    PrStringView method;
    PrStringView result;
    PrStringView reason;
    const PrMimeAuthProperty* PR_NULLABLE properties;
    uint32_t propertyCount;
} PrMimeAuthResult;

// The parsed value of an Authentication-Results field: the server that checked the message, and the results of its
// checks.
typedef struct PrMimeAuthResults PrMimeAuthResults;

// Parses the value of an Authentication-Results field (RFC 8601 section 2.2), ignoring comments. A value of `none` has
// no results, and results that cannot be parsed are skipped.
PrMimeAuthResults* prMimeAuthResultsCreate(PrStringView value);

// Frees the results.
void prMimeAuthResultsDestroy(PrMimeAuthResults* PR_NULLABLE results);

// Returns the identifier of the server that checked the message (its authserv-id) in ASCII lowercase, or an empty view.
PrStringView prMimeAuthResultsServer(const PrMimeAuthResults* results);

// Returns the number of results.
uint32_t prMimeAuthResultsCount(const PrMimeAuthResults* results);

// Returns the results in the order that the field lists them, or null if there are none. They remain valid until the
// results are destroyed.
const PrMimeAuthResult* PR_NULLABLE prMimeAuthResultsItems(const PrMimeAuthResults* results);

// Returns the value of the property `type`.`name` of `result`, matched without regard to ASCII case, or the null view
// if there is no such property.
PrStringView prMimeAuthResultProperty(const PrMimeAuthResult* result, PrStringView type, PrStringView name);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
