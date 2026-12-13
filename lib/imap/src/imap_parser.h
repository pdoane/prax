// IMAP response syntax (RFC 9051 section 9): framing responses, including their literals, and parsing their values into
// a tree of atoms, strings, NILs and lists.

#pragma once

#include "pr/arena.h"
#include "pr/raw_array.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

// The index that means no value.
constexpr uint32_t kImapValueNone = 0xffffffffu;

// Value kinds.
enum {
    ImapValueKind_Atom,         // an atom or number, such as "FLAGS", "12" or "BODY[1.2]<0>"
    ImapValueKind_String,       // a quoted string without quotes and escapes, or a literal's bytes
    ImapValueKind_Nil,          // the atom NIL, in any case, which keeps its text for an astring (imapAstring)
    ImapValueKind_List,         // its children start at `child`
};
typedef uint8_t ImapValueKind;

// A parsed response value. The values of a list are linked through `next`.
struct ImapValue {
    ImapValueKind kind;
    PrStringView text;          // the text of an atom or string
    uint32_t child;             // a list's first value, or kImapValueNone
    uint32_t next;              // the next value in the same list or response, or kImapValueNone
};

// Frames the responses that arrive on a connection. It remembers where the first response's current line starts and how
// far it has looked for that line's end, so each call scans only the bytes that arrived since, and it counts the bytes
// of the response's lines without their literals.
struct ImapFramer {
    size_t lineStart;
    size_t searched;
    size_t text;                // the bytes of the response's whole lines so far, without its literals
};

// Returns the size of the first complete response at the start of `bytes`, including its final line break, or zero if
// more bytes are needed. A line that ends with a literal size, such as "{12}" or "~{12}", continues after the literal's
// bytes, unless it is the line of a continuation request or a status response, whose text is free text. Reset the
// framer to zero once the response is consumed.
size_t imapFrame(ImapFramer* framer, PrStringView bytes);

// Returns the bytes of the first response's lines that have arrived, without its literals: its text, which parsing
// turns into values. `bytes` are those that imapFrame was last given.
size_t imapFramedText(const ImapFramer* framer, PrStringView bytes);

// Parses the values in `text`, the rest of a response after the part that the caller has read, into `values`, and sets
// `*first` to the index of the first value, or kImapValueNone if there are none. A quoted string with escapes is
// unescaped into `arena`. Returns false if `text` does not parse, which includes lists nested too deeply.
bool imapParseValues(PrStringView text, Arena* arena, RawArray<ImapValue>* values, uint32_t* first);

// Returns the atom `value` as a number, or `fallback` if it is not a number that fits in 64 bits.
uint64_t imapNumber(const ImapValue& value, uint64_t fallback);

// Returns the text of a string or atom, or the null view for NIL or a list, as when reading an nstring.
PrStringView imapString(const ImapValue& value);

// Returns the text of a string or atom, NIL's own text among them, or the null view for a list, as when reading an atom
// or an astring: a mailbox named "Nil" or a keyword NIL is that text, never NIL (RFC 9051 section 4.5).
PrStringView imapAstring(const ImapValue& value);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
