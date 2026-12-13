// Courier's drafts: starting a new message, a reply, a reply to all or a forward, and building the message to send.

#pragma once

#include "pr/array.h"
#include "pr/date_time.h"
#include "pr/mail_compose.h"
#include "pr/mail_store.h"
#include "pr/mime_header.h"
#include "pr/mime_message.h"
#include "pr/string.h"

PR_ASSUME_NONNULL_BEGIN

namespace courier {

using namespace pr;

// A draft written as a message (draftWrite): the envelope's sender and recipients, and the message's bytes.
struct WrittenDraft {
    String from;
    Array<String> recipients;
    String bytes;
};

// A file attached to a draft.
struct Attachment {
    String filename;
    String type;
    String bytes;
};

// A message being written, whose fields the user edits. The address fields are comma-separated lists, formatted as in a
// To field (PrMailDraftDesc).
struct Draft {
    PrMailAccountId account = 0;    // the account that the message is from, and that sends it
    String to;
    String cc;
    String bcc;
    String subject;
    String inReplyTo;               // the Message-ID of the message replied to, or empty
    Array<String> references;       // the thread's Message-IDs, oldest first
    Array<Attachment> attachments;
    String body;                    // the draft's initial text
    String messageId;               // the Message-ID that every save of the draft and its message share
    PrDateTime date{};              // the date of its saves, which a continued draft keeps; zero until one is set
};

// Returns a draft of `kind` that answers `original`, which is null for a new message, with the fields that lib/mail
// starts it with (prMailDraftStartCreate).
Draft draftFrom(PrMailCompose kind, const PrMimeMessage* PR_NULLABLE original, PrStringView text, PrStringView own);

// Builds the message for `draft` with text `body` for `use`, from `from`, dated `date`, with the draft's Message-ID, or
// one in `domain` if it has none, into `*out` (prMailDraftWrite). Returns false, and writes the reason to `*error`, if
// the draft to send has no recipient or an address field does not parse.
bool draftWrite(const Draft& draft, PrStringView body, PrMailDraftUse use, const PrMimeAddress& from, PrDateTime date,
    PrStringView domain, WrittenDraft* out, String* error);

} // namespace courier

PR_ASSUME_NONNULL_END
