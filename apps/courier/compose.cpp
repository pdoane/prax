// Courier's drafts (compose.h), over lib/mail's (pr/mail_compose.h).

#include "apps/courier/compose.h"

#include "pr/string_ops.h"
#include "pr/text_buffer.h"

namespace courier {

Draft draftFrom(PrMailCompose kind, const PrMimeMessage* PR_NULLABLE original, PrStringView text, PrStringView own) {
    PrMailDraftStart* start = prMailDraftStartCreate(kind, original, text, own);
    const PrMailDraftDesc& fields = *prMailDraftStartFields(start);
    Draft draft;
    draft.to = fields.to;
    draft.cc = fields.cc;
    draft.bcc = fields.bcc;
    draft.subject = fields.subject;
    draft.inReplyTo = fields.inReplyTo;
    for (uint32_t i = 0; i < fields.referenceCount; ++i)
        draft.references.push(String(fields.references[i]));
    for (uint32_t i = 0; i < fields.attachmentCount; ++i) {
        const PrMimeAttachment& attachment = fields.attachments[i];
        draft.attachments.push(Attachment{
            .filename = attachment.filename,
            .type = attachment.type,
            .bytes = prStringFromBytes(attachment.bytes),
        });
    }
    draft.body = fields.text;
    draft.messageId = fields.messageId;
    // A continued draft keeps the date of its saves, so that one unchanged writes the bytes that the server holds.
    if (kind == PrMailCompose_Continue && original != nullptr && prMimeMessagePartCount(original) != 0)
        prMimeHeaderDate(prMimePartField(&prMimeMessageParts(original)[0], "date"), &draft.date);
    prMailDraftStartDestroy(start);
    return draft;
}

bool draftWrite(const Draft& draft, PrStringView body, PrMailDraftUse use, const PrMimeAddress& from, PrDateTime date,
        PrStringView domain, WrittenDraft* out, String* error) {
    Array<PrStringView> references;
    for (const String& reference : draft.references)
        references.push(reference.view());
    Array<PrMimeAttachment> attachments;
    for (const Attachment& attachment : draft.attachments) {
        attachments.push(PrMimeAttachment{
            .filename = attachment.filename,
            .type = attachment.type,
            .bytes = prStringBytes(attachment.bytes),
        });
    }
    PrMailDraftDesc desc{
        .to = draft.to,
        .cc = draft.cc,
        .bcc = draft.bcc,
        .subject = draft.subject,
        .inReplyTo = draft.inReplyTo,
        .references = references.data(),
        .referenceCount = references.count(),
        .text = body,
        .attachments = attachments.data(),
        .attachmentCount = attachments.count(),
        .messageId = draft.messageId,
    };
    PrMailDraftMessage* message = prMailDraftMessageCreate();
    PrMailDraftProblem problem = prMailDraftWrite(&desc, use, &from, date, domain, message);
    switch (problem) {
        case PrMailDraftProblem_None:
            break;
        case PrMailDraftProblem_NoRecipient:
            *error = "the message has no recipient";
            break;
        case PrMailDraftProblem_To:
            *error = "To has no address that Courier can read";
            break;
        case PrMailDraftProblem_Cc:
            *error = "Cc has no address that Courier can read";
            break;
        case PrMailDraftProblem_Bcc:
            *error = "Bcc has no address that Courier can read";
            break;
        default:
            *error = "the message cannot be written";
            break;
    }
    if (problem != PrMailDraftProblem_None) {
        prMailDraftMessageDestroy(message);
        return false;
    }
    out->from = from.address;
    out->recipients = Array<String>();
    const PrStringView* recipients = prMailDraftMessageRecipients(message);
    for (uint32_t i = 0; i < prMailDraftMessageRecipientCount(message); ++i)
        out->recipients.push(String(recipients[i]));
    out->bytes = prStringFromBytes(prMailDraftMessageBytes(message));
    prMailDraftMessageDestroy(message);
    return true;
}

} // namespace courier
