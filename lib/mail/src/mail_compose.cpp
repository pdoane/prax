// Drafts (pr/mail_compose.h).

#include "pr/mail_compose.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/smtp.h"
#include "pr/string_ops.h"

namespace pr_impl {

// The start of a draft. Its texts hold the fields' strings, which `desc` views once they no longer grow.
struct MailDraftStart {
    PrTextBuffer to;
    PrTextBuffer cc;
    PrTextBuffer bcc;
    PrTextBuffer messageId;
    PrTextBuffer subject;
    PrTextBuffer inReplyTo;
    PrTextBuffer text;
    PrTextBuffer references;                // the Message-IDs, each followed by a space
    RawArray<PrStringView> referenceViews;
    RawArray<PrRawString> attachmentTexts;  // each attachment's name, type and bytes, in turn
    RawArray<PrMimeAttachment> attachments;
    PrMailDraftDesc desc;
};

// A written draft. Its recipients view `addresses`, which no longer grows once they are made.
struct MailDraftMessage {
    PrTextBuffer bytes;
    PrTextBuffer addresses;
    RawArray<PrStringView> recipients;
};

namespace {

// The mailboxes of an address field: a list that the caller destroys.
PrMimeAddressList* mailboxesOf(PrStringView value) {
    return prMimeAddressListCreate(value);
}

// The mailboxes of an address field of a draft, as its user typed them: a list that the caller destroys. A field that
// holds no group, whose name a colon ends, may separate its addresses with semicolons too, as many clients allow.
PrMimeAddressList* typedMailboxesOf(PrStringView value) {
    bool quoted = false;
    bool group = false;
    for (char c : value) {
        quoted = c == '"' ? !quoted : quoted;
        group = group || (c == ':' && !quoted);
    }
    if (group)
        return mailboxesOf(value);
    PrTextBuffer separated = {};
    quoted = false;
    for (char c : value) {
        quoted = c == '"' ? !quoted : quoted;
        prTextBufferAppendChar(&separated, c == ';' && !quoted ? ',' : c);
    }
    PrMimeAddressList* list = mailboxesOf(prTextBufferView(&separated));
    prTextBufferReset(&separated);
    return list;
}

// Returns true if `address` can take mail: a local part, an at sign and a domain, with no space in it, of at most 254
// bytes, the longest that SMTP carries (RFC 5321 section 4.5.3.1.3), that an SMTP envelope can hold
// (prSmtpAddressIsValid).
bool deliverable(PrStringView address) {
    size_t at = prStringFindLastByte(address, '@');
    return address.size <= 254 && at != address.size && at != 0 && at + 1 < address.size &&
        prStringFindByte(address, ' ') == address.size && prSmtpAddressIsValid(address);
}

// The addresses already in a draft's address fields, which are not added again. Returns true, and remembers `address`,
// if `seen` does not hold it yet.
bool see(RawArray<PrRawString>* seen, PrStringView address) {
    for (const PrRawString& held : *seen) {
        if (prAsciiEqualsFold(prRawStringView(&held), address))
            return false;
    }
    seen->push(prRawStringCopy(address));
    return true;
}

// Appends the Message-ID `id` to the reference list `out`, each followed by a space. An id that holds whitespace, which
// RFC 5322 does not allow (section 3.6.4), and which the list could not keep apart, is left out.
void appendReference(PrTextBuffer* out, PrStringView id) {
    for (char c : id) {
        if (prAsciiIsSpace(c))
            return;
    }
    prTextBufferAppend(out, id);
    prTextBufferAppendChar(out, ' ');
}

// Returns true if `from` names mailboxes, each of which is the user's address `own`.
bool fromOwn(PrStringView from, PrStringView own) {
    PrMimeAddressList* list = mailboxesOf(from);
    uint32_t count = prMimeAddressListCount(list);
    bool ownOnly = count != 0 && own.size != 0;
    for (uint32_t i = 0; i < count && ownOnly; ++i)
        ownOnly = prAsciiEqualsFold(prMimeAddressListItems(list)[i].address, own);
    prMimeAddressListDestroy(list);
    return ownOnly;
}

void resetSeen(RawArray<PrRawString>* seen) {
    for (PrRawString& address : *seen)
        prRawStringReset(&address);
    seen->reset();
}

// Appends the mailboxes of `list` that are not seen to the address list `out`.
void appendMailboxes(PrTextBuffer* out, RawArray<PrRawString>* seen, const PrMimeAddressList* list);

// Appends `mailbox` to the address list `out`, formatted as in an address field, unless its address is seen.
void appendMailbox(PrTextBuffer* out, RawArray<PrRawString>* seen, const PrMimeAddress& mailbox) {
    if (!see(seen, mailbox.address))
        return;
    if (out->size != 0)
        prTextBufferAppend(out, ", ");
    if (mailbox.name.size == 0) {
        prTextBufferAppend(out, mailbox.address);
        return;
    }
    // A name that holds characters with special meaning in an address field is quoted.
    constexpr PrStringView kSpecials = ",;<>@:\"()\\[]";
    bool quote = false;
    for (char c : mailbox.name)
        quote = quote || prStringFindByte(kSpecials, c) != kSpecials.size;
    if (quote)
        prTextBufferAppendChar(out, '"');
    for (char c : mailbox.name) {
        if (quote && (c == '"' || c == '\\'))
            prTextBufferAppendChar(out, '\\');
        prTextBufferAppendChar(out, c);
    }
    if (quote)
        prTextBufferAppendChar(out, '"');
    prTextBufferAppend(out, " <");
    prTextBufferAppend(out, mailbox.address);
    prTextBufferAppendChar(out, '>');
}

void appendMailboxes(PrTextBuffer* out, RawArray<PrRawString>* seen, const PrMimeAddressList* list) {
    for (uint32_t i = 0; i < prMimeAddressListCount(list); ++i)
        appendMailbox(out, seen, prMimeAddressListItems(list)[i]);
}

// Returns true if `value`, an address field whose mailboxes are `list`, holds nothing, or only mailboxes that can take
// mail: a field to send to, rather than a name alone or what its user is still typing.
bool soundField(PrStringView value, const PrMimeAddressList* list) {
    uint32_t held = prMimeAddressListCount(list);
    bool sound = held != 0 || prStringTrim(value).size == 0;
    for (uint32_t m = 0; m < held && sound; ++m)
        sound = deliverable(prMimeAddressListItems(list)[m].address);
    return sound;
}

// Appends the address field `value` of a saved draft to `out`: its mailboxes, formatted as in an address field, or its
// text, decoded, if it is not sound, as a draft saves a field that its user had not finished (prMailDraftWrite).
void appendField(PrTextBuffer* out, PrStringView value) {
    PrMimeAddressList* list = typedMailboxesOf(value);
    if (soundField(value, list)) {
        RawArray<PrRawString> seen{};
        appendMailboxes(out, &seen, list);
        resetSeen(&seen);
    } else {
        prMimeHeaderDecodeText(value, out);
    }
    prMimeAddressListDestroy(list);
}

// Appends `subject`, decoded, with `prefix`, such as "Re:", unless it starts with that prefix already.
void appendSubject(PrTextBuffer* out, PrStringView subject, PrStringView prefix) {
    PrTextBuffer decoded = {};
    prMimeHeaderDecodeText(subject, &decoded);
    PrStringView trimmed = prStringTrim(prTextBufferView(&decoded));
    if (!prAsciiStartsWithFold(trimmed, prefix)) {
        prTextBufferAppend(out, prefix);
        prTextBufferAppendChar(out, ' ');
    }
    prTextBufferAppend(out, trimmed);
    prTextBufferReset(&decoded);
}

// Appends `text` with each line quoted by "> ", or by ">" for a line that is empty or quoted already, with line feeds
// for line breaks.
void appendQuoted(PrTextBuffer* out, PrStringView text) {
    for (size_t at = 0; at < text.size;) {
        size_t end = at + prStringFindByte(prStringFrom(text, at), '\n');
        PrStringView line = prStringTrimEndByte(prStringSlice(text, at, end - at), '\r');
        prTextBufferAppend(out, line.size == 0 || line.data[0] == '>' ? ">" : "> ");
        prTextBufferAppend(out, line);
        prTextBufferAppendChar(out, '\n');
        at = end + 1;
    }
}

// Appends a header line of a forwarded message, `name: value`, to `out`.
void appendHeaderLine(PrTextBuffer* out, PrStringView name, PrStringView value) {
    prTextBufferAppend(out, name);
    prTextBufferAppend(out, ": ");
    prTextBufferAppend(out, value);
    prTextBufferAppendChar(out, '\n');
}

// Starts a forward of the message whose root part is `root`.
void startForward(MailDraftStart* start, const PrMimeMessage* original, PrStringView text) {
    const PrMimePart& root = prMimeMessageParts(original)[0];
    PrStringView subject = prMimePartField(&root, "subject");
    appendSubject(&start->subject, subject, "Fwd:");
    PrTextBuffer* body = &start->text;
    prTextBufferAppend(body, "\n\n---------- Forwarded message ----------\n");
    PrTextBuffer field = {};
    appendField(&field, prMimePartField(&root, "from"));
    appendHeaderLine(body, "From", prTextBufferView(&field));
    appendHeaderLine(body, "Date", prStringTrim(prMimePartField(&root, "date")));
    prTextBufferResize(&field, 0);
    prMimeHeaderDecodeText(subject, &field);
    appendHeaderLine(body, "Subject", prStringTrim(prTextBufferView(&field)));
    prTextBufferResize(&field, 0);
    appendField(&field, prMimePartField(&root, "to"));
    appendHeaderLine(body, "To", prTextBufferView(&field));
    prTextBufferResize(&field, 0);
    appendField(&field, prMimePartField(&root, "cc"));
    if (field.size != 0)
        appendHeaderLine(body, "Cc", prTextBufferView(&field));
    prTextBufferReset(&field);
    prTextBufferAppendChar(body, '\n');
    for (char c : text) {
        if (c != '\r')
            prTextBufferAppendChar(body, c);
    }
    // A forward includes the attachments.
    const PrMimePart* parts = prMimeMessageParts(original);
    for (uint32_t i = 0; i < prMimeMessagePartCount(original); ++i) {
        if (parts[i].disposition != PrMimeDisposition_Attachment)
            continue;
        PrTextBuffer bytes = {};
        prMimePartDecode(&parts[i], &bytes);
        start->attachmentTexts.push(prRawStringCopy(parts[i].filename));
        start->attachmentTexts.push(prRawStringCopy(parts[i].type));
        start->attachmentTexts.push(prRawStringCopy(prTextBufferView(&bytes)));
        prTextBufferReset(&bytes);
    }
}

// Starts a draft from `saved`, a copy of a draft: its fields, its text, its attachments and its Message-ID.
void startContinue(MailDraftStart* start, const PrMimeMessage* saved, PrStringView text) {
    const PrMimePart& root = prMimeMessageParts(saved)[0];
    appendField(&start->to, prMimePartField(&root, "to"));
    appendField(&start->cc, prMimePartField(&root, "cc"));
    appendField(&start->bcc, prMimePartField(&root, "bcc"));
    prMimeHeaderDecodeText(prMimePartField(&root, "subject"), &start->subject);
    // The identifiers as RFC 5322 reads them (section 3.6.4), as a reply reads them, so that the draft's saves keep the
    // Message-ID that its earlier saves have.
    PrStringView rest = prMimePartField(&root, "message-id");
    PrStringView id = {};
    if (prMimeHeaderNextMessageId(&rest, &id))
        prTextBufferAppend(&start->messageId, id);
    rest = prMimePartField(&root, "in-reply-to");
    if (prMimeHeaderNextMessageId(&rest, &id))
        prTextBufferAppend(&start->inReplyTo, id);
    rest = prMimePartField(&root, "references");
    while (prMimeHeaderNextMessageId(&rest, &id))
        appendReference(&start->references, id);
    for (char c : text) {
        if (c != '\r')
            prTextBufferAppendChar(&start->text, c);
    }
    const PrMimePart* parts = prMimeMessageParts(saved);
    for (uint32_t i = 0; i < prMimeMessagePartCount(saved); ++i) {
        if (parts[i].disposition != PrMimeDisposition_Attachment)
            continue;
        PrTextBuffer bytes = {};
        prMimePartDecode(&parts[i], &bytes);
        start->attachmentTexts.push(prRawStringCopy(parts[i].filename));
        start->attachmentTexts.push(prRawStringCopy(parts[i].type));
        start->attachmentTexts.push(prRawStringCopy(prTextBufferView(&bytes)));
        prTextBufferReset(&bytes);
    }
}

// Starts a reply, or a reply to all, to the message whose root part is `root`.
void startReply(MailDraftStart* start, PrMailCompose kind, const PrMimePart& root, PrStringView text, PrStringView own) {
    // A reply goes to the message's Reply-To address, or else to its sender. A reply to the user's own message, which
    // answers only the user, goes on to whom that message went, as the user would write to them again. A message from
    // no one, or from whom it does not say, gets no recipients: whom else it went to is not whom it came from.
    RawArray<PrRawString> seen{};
    see(&seen, own);
    PrStringView from = prMimePartField(&root, "from");
    PrStringView replyTo = prMimePartField(&root, "reply-to");
    // A Reply-To that names no mailbox, such as an empty group, names no one to reply to instead of the sender.
    PrMimeAddressList* list = mailboxesOf(replyTo.isNull() ? from : replyTo);
    if (!replyTo.isNull() && prMimeAddressListCount(list) == 0) {
        prMimeAddressListDestroy(list);
        list = mailboxesOf(from);
    }
    appendMailboxes(&start->to, &seen, list);
    prMimeAddressListDestroy(list);
    if (start->to.size == 0 && kind == PrMailCompose_Reply && fromOwn(from, own)) {
        list = mailboxesOf(prMimePartField(&root, "to"));
        appendMailboxes(&start->to, &seen, list);
        prMimeAddressListDestroy(list);
    }
    if (kind == PrMailCompose_ReplyAll) {
        list = mailboxesOf(prMimePartField(&root, "to"));
        appendMailboxes(&start->to, &seen, list);
        prMimeAddressListDestroy(list);
        list = mailboxesOf(prMimePartField(&root, "cc"));
        appendMailboxes(&start->cc, &seen, list);
        prMimeAddressListDestroy(list);
    }
    resetSeen(&seen);
    appendSubject(&start->subject, prMimePartField(&root, "subject"), "Re:");
    // The thread's Message-IDs, oldest first, then the message's own. A message without References that answers one
    // message names it in In-Reply-To instead (RFC 5322 section 3.6.4).
    PrStringView rest = prMimePartField(&root, "references");
    PrStringView id = {};
    while (prMimeHeaderNextMessageId(&rest, &id))
        appendReference(&start->references, id);
    rest = prMimePartField(&root, "in-reply-to");
    PrStringView parent = {};
    if (start->references.size == 0 && prMimeHeaderNextMessageId(&rest, &parent) && !prMimeHeaderNextMessageId(&rest, &id))
        appendReference(&start->references, parent);
    rest = prMimePartField(&root, "message-id");
    if (prMimeHeaderNextMessageId(&rest, &id)) {
        prTextBufferAppend(&start->inReplyTo, id);
        appendReference(&start->references, id);
    }
    // The text quotes the message after a line that says who wrote it, and when.
    PrStringView date = prStringTrim(prMimePartField(&root, "date"));
    PrMimeAddressList* senders = mailboxesOf(from);
    PrStringView who = "someone";
    if (prMimeAddressListCount(senders) != 0) {
        const PrMimeAddress& sender = prMimeAddressListItems(senders)[0];
        who = sender.name.size != 0 ? sender.name : sender.address;
    }
    prTextBufferAppend(&start->text, "\n\nOn ");
    prTextBufferAppend(&start->text, date.size != 0 ? date : PrStringView("an earlier day"));
    prTextBufferAppend(&start->text, ", ");
    prTextBufferAppend(&start->text, who);
    prTextBufferAppend(&start->text, " wrote:\n");
    prMimeAddressListDestroy(senders);
    appendQuoted(&start->text, text);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrMailDraftStart : MailDraftStart {};
struct PrMailDraftMessage : MailDraftMessage {};

PrMailDraftStart* prMailDraftStartCreate(PrMailCompose kind, const PrMimeMessage* PR_NULLABLE original, PrStringView text,
        PrStringView own) {
    PrMailDraftStart* start = allocZeroed<PrMailDraftStart>();
    if (kind == PrMailCompose_Continue && original != nullptr)
        startContinue(start, original, text);
    else if (kind == PrMailCompose_Forward && original != nullptr)
        startForward(start, original, text);
    else if (kind != PrMailCompose_New && original != nullptr)
        startReply(start, kind, prMimeMessageParts(original)[0], text, own);
    // The views point into the texts once they no longer grow.
    PrStringView references = prTextBufferView(&start->references);
    for (size_t at = 0; at < references.size;) {
        size_t end = at + prStringFindByte(prStringFrom(references, at), ' ');
        start->referenceViews.push(prStringSlice(references, at, end - at));
        at = end + 1;
    }
    for (uint32_t i = 0; i + 2 < start->attachmentTexts.count; i += 3) {
        start->attachments.push(PrMimeAttachment{
            .filename = prRawStringView(&start->attachmentTexts.data[i]),
            .type = prRawStringView(&start->attachmentTexts.data[i + 1]),
            .bytes = prStringBytes(prRawStringView(&start->attachmentTexts.data[i + 2])),
        });
    }
    start->desc = PrMailDraftDesc{
        .to = prTextBufferView(&start->to),
        .cc = prTextBufferView(&start->cc),
        .bcc = prTextBufferView(&start->bcc),
        .subject = prTextBufferView(&start->subject),
        .inReplyTo = prTextBufferView(&start->inReplyTo),
        .references = start->referenceViews.data,
        .referenceCount = start->referenceViews.count,
        .text = prTextBufferView(&start->text),
        .attachments = start->attachments.data,
        .attachmentCount = start->attachments.count,
        .messageId = prTextBufferView(&start->messageId),
    };
    return start;
}

void prMailDraftStartDestroy(PrMailDraftStart* PR_NULLABLE start) {
    if (start == nullptr)
        return;
    prTextBufferReset(&start->to);
    prTextBufferReset(&start->cc);
    prTextBufferReset(&start->bcc);
    prTextBufferReset(&start->messageId);
    prTextBufferReset(&start->subject);
    prTextBufferReset(&start->inReplyTo);
    prTextBufferReset(&start->text);
    prTextBufferReset(&start->references);
    start->referenceViews.reset();
    for (PrRawString& held : start->attachmentTexts)
        prRawStringReset(&held);
    start->attachmentTexts.reset();
    start->attachments.reset();
    prMemoryFree(start);
}

const PrMailDraftDesc* prMailDraftStartFields(const PrMailDraftStart* start) {
    return &start->desc;
}

PrMailDraftMessage* prMailDraftMessageCreate(void) {
    return allocZeroed<PrMailDraftMessage>();
}

PrMailDraftProblem prMailDraftWrite(const PrMailDraftDesc* draft, PrMailDraftUse use, const PrMimeAddress* from,
        PrDateTime date, PrStringView domain, PrMailDraftMessage* out) {
    prTextBufferResize(&out->bytes, 0);
    prTextBufferResize(&out->addresses, 0);
    out->recipients.clear();
    PrMimeAddressList* fields[] = {
        typedMailboxesOf(draft->to),
        typedMailboxesOf(draft->cc),
        typedMailboxesOf(draft->bcc),
    };
    PrStringView values[] = {draft->to, draft->cc, draft->bcc};
    constexpr PrMailDraftProblem kProblems[] = {PrMailDraftProblem_To, PrMailDraftProblem_Cc, PrMailDraftProblem_Bcc};
    // A field that holds something holds addresses, each of which can take mail, rather than a name alone.
    PrMailDraftProblem problem = PrMailDraftProblem_None;
    uint32_t count = 0;
    bool sound[3];
    for (uint32_t i = 0; i < 3; ++i) {
        count += prMimeAddressListCount(fields[i]);
        sound[i] = soundField(values[i], fields[i]);
        if (problem == PrMailDraftProblem_None && !sound[i])
            problem = kProblems[i];
    }
    if (problem == PrMailDraftProblem_None && count == 0)
        problem = PrMailDraftProblem_NoRecipient;
    // A draft to keep is kept as far as it goes.
    if (use == PrMailDraftUse_Save)
        problem = PrMailDraftProblem_None;
    if (problem != PrMailDraftProblem_None) {
        for (PrMimeAddressList* field : fields)
            prMimeAddressListDestroy(field);
        return problem;
    }
    PrMailDraftMessage* message = out;
    RawArray<PrRawString> seen{};
    RawArray<uint32_t> ends{};
    for (const PrMimeAddressList* field : fields) {
        for (uint32_t i = 0; i < prMimeAddressListCount(field); ++i) {
            PrStringView address = prMimeAddressListItems(field)[i].address;
            if (!see(&seen, address))
                continue;
            prTextBufferAppend(&message->addresses, address);
            ends.push(uint32_t(message->addresses.size));
        }
    }
    resetSeen(&seen);
    PrStringView addresses = prTextBufferView(&message->addresses);
    for (uint32_t i = 0, start = 0; i < ends.count; start = ends.data[i++])
        message->recipients.push(prStringSlice(addresses, start, ends.data[i] - start));
    ends.reset();
    PrTextBuffer id = {};
    if (draft->messageId.size != 0)
        prTextBufferAppend(&id, draft->messageId);
    else
        prMimeHeaderNewMessageId(domain, &id);
    // A saved draft keeps a field that is not sound as its user typed it, which its mailboxes would lose part of, as a
    // name with no address yet; it continues as it was (appendField). A sent message has only sound fields.
    PrMimeAddressField written[3];
    for (uint32_t i = 0; i < 3; ++i) {
        written[i] = PrMimeAddressField{
            .addresses = prMimeAddressListItems(fields[i]),
            .count = prMimeAddressListCount(fields[i]),
            .text = sound[i] ? PrStringView{} : values[i],
        };
    }
    PrMimeMessageDesc desc = {
        .from = *from,
        .to = written[0],
        .cc = written[1],
        .bcc = written[2],
        .subject = draft->subject,
        .date = date,
        .messageId = prTextBufferView(&id),
        .inReplyTo = draft->inReplyTo,
        .references = draft->references,
        .referenceCount = draft->referenceCount,
        .text = draft->text,
        .attachments = draft->attachments,
        .attachmentCount = draft->attachmentCount,
    };
    prMimeMessageWrite(&desc, &message->bytes);
    prTextBufferReset(&id);
    for (PrMimeAddressList* field : fields)
        prMimeAddressListDestroy(field);
    return PrMailDraftProblem_None;
}

void prMailDraftMessageDestroy(PrMailDraftMessage* PR_NULLABLE message) {
    if (message == nullptr)
        return;
    prTextBufferReset(&message->bytes);
    prTextBufferReset(&message->addresses);
    message->recipients.reset();
    prMemoryFree(message);
}

PrByteView prMailDraftMessageBytes(const PrMailDraftMessage* message) {
    return prStringBytes(prTextBufferView(&message->bytes));
}

uint32_t prMailDraftMessageRecipientCount(const PrMailDraftMessage* message) {
    return message->recipients.count;
}

const PrStringView* PR_NULLABLE prMailDraftMessageRecipients(const PrMailDraftMessage* message) {
    return message->recipients.data;
}

void prMailDraftNewMessageId(PrStringView domain, PrTextBuffer* out) {
    prMimeHeaderNewMessageId(domain, out);
}
