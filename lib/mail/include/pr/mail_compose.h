// Drafts: the start of a new message, a reply, a reply to all or a forward, from the message that it answers, and the
// message that a finished draft sends. A client shows a draft's fields for the user to edit, and writes the message
// from what the fields hold when the user sends it.

#pragma once

#include "pr/base.h"
#include "pr/date_time.h"
#include "pr/mime_header.h"
#include "pr/mime_message.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The kinds of draft.
enum {
    PrMailCompose_New,
    PrMailCompose_Reply,            // to the sender, or to the message's Reply-To address
    PrMailCompose_ReplyAll,         // to the sender and every recipient but the user
    PrMailCompose_Forward,          // quotes the message's header fields and text, and includes its attachments
    PrMailCompose_Continue,         // a saved draft, as it was: its fields, text, attachments and Message-ID
};
typedef uint8_t PrMailCompose;

// The fields of a draft. The address fields are comma-separated lists of mailboxes, formatted as an address field is
// (RFC 5322 section 3.4). A reply's In-Reply-To and References continue the thread of the message that it answers (RFC
// 5322 section 3.6.4).
typedef struct PrMailDraftDesc {
    PrStringView to;
    PrStringView cc;
    PrStringView bcc;
    PrStringView subject;
    PrStringView inReplyTo;                     // a Message-ID, or empty
    const PrStringView* PR_NULLABLE references; // the thread's Message-IDs, oldest first
    uint32_t referenceCount;
    PrStringView text;                      // the message's text, with lines that end in line feeds
    const PrMimeAttachment* PR_NULLABLE attachments;
    uint32_t attachmentCount;
    PrStringView messageId;                 // the draft's own Message-ID, which its saves and the message share
} PrMailDraftDesc;

// The start of a draft: its fields, which it holds.
typedef struct PrMailDraftStart PrMailDraftStart;

// Starts a draft of `kind` that answers `original`, which is null for a new message. `text` is the original's text,
// which a reply quotes after a line that says who wrote it and when, and which a forward includes after the original's
// header fields. A forward also includes the original's attachments. A reply leaves out `own`, the user's own address,
// so a reply to the user's own message goes to the message's recipients, as a reply to all does. The start copies what
// it keeps, so the original may be destroyed once it returns.
PrMailDraftStart* prMailDraftStartCreate(PrMailCompose kind, const PrMimeMessage* PR_NULLABLE original, PrStringView text,
    PrStringView own);

// Destroys the start.
void prMailDraftStartDestroy(PrMailDraftStart* PR_NULLABLE start);

// Returns the fields of the start. Their views remain valid as long as the start.
const PrMailDraftDesc* prMailDraftStartFields(const PrMailDraftStart* start);

// What keeps a draft from being written.
enum {
    PrMailDraftProblem_None,
    PrMailDraftProblem_NoRecipient,         // its To, Cc and Bcc hold no address
    PrMailDraftProblem_To,                  // its To holds something that is no address that can take mail
    PrMailDraftProblem_Cc,
    PrMailDraftProblem_Bcc,
};
typedef uint8_t PrMailDraftProblem;

// What a draft is written for.
enum {
    PrMailDraftUse_Send,            // a Submit handoff (prMailStoreHandoff), with its Bcc field, which its sender
                                    // leaves out of what it sends (pr/mail_send.h)
    PrMailDraftUse_Save,            // a copy to keep, which may lack recipients yet and keeps its Bcc field
};
typedef uint8_t PrMailDraftUse;

// A written draft: its message's bytes, and the addresses of its recipients.
typedef struct PrMailDraftMessage PrMailDraftMessage;

// Creates an empty message, for prMailDraftWrite to fill.
PrMailDraftMessage* prMailDraftMessageCreate(void);

// Writes the message of `draft` for `use`, from `from`, dated `date`, with the draft's Message-ID, or a new one in
// `domain` if it has none, into `out`, replacing what it held. Returns the problem that keeps the draft from being
// written, and leaves `out` empty then. A draft to save is written whatever its recipients, with those that parse.
PrMailDraftProblem prMailDraftWrite(const PrMailDraftDesc* draft, PrMailDraftUse use, const PrMimeAddress* from,
    PrDateTime date, PrStringView domain, PrMailDraftMessage* out);

// Destroys the message.
void prMailDraftMessageDestroy(PrMailDraftMessage* PR_NULLABLE message);

// Returns the bytes of the message, which remain valid as long as the message.
PrByteView prMailDraftMessageBytes(const PrMailDraftMessage* message);

// Returns the number of the message's recipients, and the address of each, To, Cc and Bcc, once each. The views remain
// valid as long as the message.
uint32_t prMailDraftMessageRecipientCount(const PrMailDraftMessage* message);
const PrStringView* PR_NULLABLE prMailDraftMessageRecipients(const PrMailDraftMessage* message);

// Writes a new Message-ID in `domain`, for a draft that keeps one across its saves, to `out`.
void prMailDraftNewMessageId(PrStringView domain, PrTextBuffer* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
