// Parsing IMAP responses into the types that pr/imap_response.h declares.

#pragma once

#include "pr/arena.h"
#include "pr/imap_response.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

// Response line kinds.
enum {
    ImapLineKind_Untagged,      // "* ..."
    ImapLineKind_Tagged,        // "<tag> ..."
    ImapLineKind_Continuation,  // "+ ..."
};
typedef uint8_t ImapLineKind;

// A framed response split at its tag: its kind, its tag, and the text after the tag and its space, without the final
// line break.
struct ImapLine {
    ImapLineKind kind;
    PrStringView tag;
    PrStringView rest;
};

// Splits the framed `response` at its tag. Returns false if it has no tag.
bool imapSplitLine(PrStringView response, ImapLine* out);

// Parses a status response from `text`, which starts with the status, as in "OK [UIDNEXT 4] Predicted next UID".
// Returns false if `text` does not start with a status. The result's views point into `text` or `arena`.
bool imapReadStatus(PrStringView text, Arena* arena, PrImapStatusResponse* out);

// Parses the untagged response in `text`, the part after "* ", into `*out`, whose views point into `text` or `arena`. A
// response kind that the client does not parse is reported as Other. Returns false if a response that the client parses
// is malformed.
bool imapReadResponse(PrStringView text, Arena* arena, PrImapResponse* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
