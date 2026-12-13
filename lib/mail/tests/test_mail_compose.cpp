#include "pr/mail_compose.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

constexpr PrStringView kOriginal = "From: Ann <ann@example.com>\r\n"
    "Reply-To: Ann Lists <ann.lists@example.com>\r\n"
    "To: user@example.com, \"Bo, B\" <bo@example.com>\r\n"
    "Cc: cat@example.com, User <USER@example.com>\r\n"
    "Subject: Plans\r\n"
    "Date: Tue, 1 Dec 2026 10:00:00 +0000\r\n"
    "Message-ID: <plans@example.com>\r\n"
    "References: <root@example.com>\r\n"
    "Content-Type: multipart/mixed; boundary=b\r\n"
    "\r\n"
    "--b\r\n"
    "Content-Type: text/plain\r\n\r\n"
    "Line one\r\n\r\n> earlier\r\n"
    "--b\r\n"
    "Content-Type: application/pdf\r\n"
    "Content-Disposition: attachment; filename=plan.pdf\r\n"
    "Content-Transfer-Encoding: base64\r\n\r\n"
    "JVBERg==\r\n"
    "--b--\r\n";

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("mail compose");

TEST_CASE("a reply goes to the Reply-To, quotes the text, and continues the thread, and a forward includes it whole") {
    PrMimeMessage* original = prMimeMessageCreate(kOriginal);
    PrMailDraftStart* start =
        prMailDraftStartCreate(PrMailCompose_Reply, original, "Line one\r\n\r\n> earlier\r\n", "user@example.com");
    const PrMailDraftDesc* reply = prMailDraftStartFields(start);
    CHECK(reply->to == "Ann Lists <ann.lists@example.com>");
    CHECK(reply->cc.isEmpty());
    CHECK(reply->subject == "Re: Plans");
    CHECK(reply->inReplyTo == "plans@example.com");
    REQUIRE(reply->referenceCount == 2);
    CHECK(reply->references[0] == "root@example.com");
    CHECK(reply->references[1] == "plans@example.com");
    CHECK(reply->text == "\n\nOn Tue, 1 Dec 2026 10:00:00 +0000, Ann wrote:\n> Line one\n>\n>> earlier\n");
    prMailDraftStartDestroy(start);

    // A reply to all goes to every recipient but the user, whose address may differ in case.
    start = prMailDraftStartCreate(PrMailCompose_ReplyAll, original, "", "user@example.com");
    const PrMailDraftDesc* all = prMailDraftStartFields(start);
    CHECK(all->to == "Ann Lists <ann.lists@example.com>, \"Bo, B\" <bo@example.com>");
    CHECK(all->cc == "cat@example.com");
    prMailDraftStartDestroy(start);

    start = prMailDraftStartCreate(PrMailCompose_Forward, original, "Line one\r\n", "user@example.com");
    // The original need not outlive the start.
    prMimeMessageDestroy(original);
    const PrMailDraftDesc* forward = prMailDraftStartFields(start);
    CHECK(forward->to.isEmpty());
    CHECK(forward->subject == "Fwd: Plans");
    CHECK(prStringStartsWith(forward->text, "\n\n---------- Forwarded message ----------\nFrom: Ann <ann@example.com>\n"));
    CHECK(prStringEndsWith(forward->text, "\nLine one\n"));
    REQUIRE(forward->attachmentCount == 1);
    CHECK(forward->attachments[0].filename == "plan.pdf");
    CHECK(prStringFromBytes(forward->attachments[0].bytes) == "%PDF");
    prMailDraftStartDestroy(start);

    start = prMailDraftStartCreate(PrMailCompose_New, nullptr, "", "user@example.com");
    CHECK(prMailDraftStartFields(start)->subject.isEmpty());
    prMailDraftStartDestroy(start);
}

TEST_CASE("a reply to the user's own message goes to its recipients, not back to the user") {
    PrMimeMessage* original = prMimeMessageCreate("From: User <USER@example.com>\r\nTo: Ann <ann@example.com>, "
        "user@example.com\r\nCc: bo@example.com\r\nSubject: Plans\r\n\r\ntext\r\n");
    PrMailDraftStart* start = prMailDraftStartCreate(PrMailCompose_Reply, original, "text\r\n", "user@example.com");
    CHECK(prMailDraftStartFields(start)->to == "Ann <ann@example.com>");
    CHECK(prMailDraftStartFields(start)->cc.isEmpty());
    prMailDraftStartDestroy(start);
    start = prMailDraftStartCreate(PrMailCompose_ReplyAll, original, "text\r\n", "user@example.com");
    CHECK(prMailDraftStartFields(start)->to == "Ann <ann@example.com>");
    CHECK(prMailDraftStartFields(start)->cc == "bo@example.com");
    prMailDraftStartDestroy(start);
    prMimeMessageDestroy(original);
}

TEST_CASE("a reply to a message from no one, or from no address, goes to none of the message's other recipients") {
    const char* const kOriginals[] = {
        "From: <>\r\nTo: victim@example.com, user@example.com\r\nSubject: s\r\n\r\ntext\r\n",
        "From: nobody\r\nTo: victim@example.com\r\nSubject: s\r\n\r\ntext\r\n",
        "From: ann@example.com\r\nReply-To: undisclosed-recipients:;\r\nTo: victim@example.com\r\n\r\ntext\r\n",
    };
    for (const char* text : kOriginals) {
        CAPTURE(text);
        PrMimeMessage* original = prMimeMessageCreate(text);
        PrMailDraftStart* start = prMailDraftStartCreate(PrMailCompose_Reply, original, "text\r\n", "user@example.com");
        PrStringView to = prMailDraftStartFields(start)->to;
        CHECK(prStringFind(to, "victim") == to.size);
        prMailDraftStartDestroy(start);
        prMimeMessageDestroy(original);
    }
    // A Reply-To that names no mailbox leaves the reply to the sender.
    PrMimeMessage* original = prMimeMessageCreate(kOriginals[2]);
    PrMailDraftStart* start = prMailDraftStartCreate(PrMailCompose_Reply, original, "text\r\n", "user@example.com");
    CHECK(prMailDraftStartFields(start)->to == "ann@example.com");
    prMailDraftStartDestroy(start);
    prMimeMessageDestroy(original);
}

TEST_CASE("a reply keeps the thread's Message-IDs apart, and leaves out one that holds a space") {
    PrMimeMessage* original = prMimeMessageCreate("From: ann@example.com\r\nMessage-ID: <plans@example.com>\r\n"
        "References: <root@example.com> <a b@example.com> <mid@example.com>\r\n\r\ntext\r\n");
    PrMailDraftStart* start = prMailDraftStartCreate(PrMailCompose_Reply, original, "text\r\n", "user@example.com");
    const PrMailDraftDesc* reply = prMailDraftStartFields(start);
    REQUIRE(reply->referenceCount == 3);
    CHECK(reply->references[0] == "root@example.com");
    CHECK(reply->references[1] == "mid@example.com");
    CHECK(reply->references[2] == "plans@example.com");
    prMailDraftStartDestroy(start);
    prMimeMessageDestroy(original);
}

TEST_CASE("a reply to a message without References continues the thread from its In-Reply-To, if that names one") {
    PrMimeMessage* original = prMimeMessageCreate("From: ann@example.com\r\nMessage-ID: <plans@example.com>\r\n"
        "In-Reply-To: <root@example.com>\r\n\r\ntext\r\n");
    PrMailDraftStart* start = prMailDraftStartCreate(PrMailCompose_Reply, original, "text\r\n", "user@example.com");
    const PrMailDraftDesc* reply = prMailDraftStartFields(start);
    REQUIRE(reply->referenceCount == 2);
    CHECK(reply->references[0] == "root@example.com");
    CHECK(reply->references[1] == "plans@example.com");
    prMailDraftStartDestroy(start);
    prMimeMessageDestroy(original);

    // An In-Reply-To that names several messages does not say which one the thread continues.
    original = prMimeMessageCreate("From: ann@example.com\r\nMessage-ID: <plans@example.com>\r\n"
        "In-Reply-To: <a@example.com> <b@example.com>\r\n\r\ntext\r\n");
    start = prMailDraftStartCreate(PrMailCompose_Reply, original, "text\r\n", "user@example.com");
    reply = prMailDraftStartFields(start);
    REQUIRE(reply->referenceCount == 1);
    CHECK(reply->references[0] == "plans@example.com");
    prMailDraftStartDestroy(start);
    prMimeMessageDestroy(original);
}

TEST_CASE("a draft writes a message to send for its recipients, which keeps the blind copies for its sender's record") {
    PrStringView references[] = {"plans@example.com"};
    PrMailDraftDesc draft{
        .to = "Ann <ann@example.com>",
        .cc = "bo@example.com",
        .bcc = "secret@example.com, ANN@example.com",
        .subject = "Caf\xC3\xA9",
        .inReplyTo = "plans@example.com",
        .references = references,
        .referenceCount = 1,
        .text = "Hello\n",
    };
    PrMimeAddress from = {.name = "User", .address = "user@example.com", .group = ""};
    PrDateTime date = {.year = 2026, .month = 12, .day = 3, .hour = 12};
    PrMailDraftMessage* message = prMailDraftMessageCreate();
    REQUIRE(prMailDraftWrite(&draft, PrMailDraftUse_Send, &from, date, "example.com", message) ==
        PrMailDraftProblem_None);
    REQUIRE(prMailDraftMessageRecipientCount(message) == 3);
    CHECK(prMailDraftMessageRecipients(message)[0] == "ann@example.com");
    CHECK(prMailDraftMessageRecipients(message)[1] == "bo@example.com");
    CHECK(prMailDraftMessageRecipients(message)[2] == "secret@example.com");
    PrMimeMessage* written = prMimeMessageCreate(prStringFromBytes(prMailDraftMessageBytes(message)));
    const PrMimePart& root = prMimeMessageParts(written)[0];
    // The sender strips the field from what it sends, and the copy for the sent folder keeps it.
    CHECK(prMimePartField(&root, "bcc") == "secret@example.com, ANN@example.com");
    CHECK(prMimePartField(&root, "in-reply-to") == "<plans@example.com>");
    CHECK(prStringEndsWith(prMimePartField(&root, "message-id"), "@example.com>"));
    prMimeMessageDestroy(written);

    // A draft that cannot be written leaves the message empty.
    PrMailDraftDesc empty{};
    CHECK(prMailDraftWrite(&empty, PrMailDraftUse_Send, &from, date, "example.com", message) ==
        PrMailDraftProblem_NoRecipient);
    PrMailDraftDesc garbled{.to = "ann@example.com", .cc = "<>"};
    CHECK(prMailDraftWrite(&garbled, PrMailDraftUse_Send, &from, date, "example.com", message) ==
        PrMailDraftProblem_Cc);
    CHECK(prMailDraftMessageBytes(message).size == 0);
    CHECK(prMailDraftMessageRecipientCount(message) == 0);
    // A name with no address, or a word without a domain, is no address to send to, even beside one that is.
    PrMailDraftDesc named{.to = "John Smith"};
    CHECK(prMailDraftWrite(&named, PrMailDraftUse_Send, &from, date, "example.com", message) == PrMailDraftProblem_To);
    PrMailDraftDesc partly{.to = "ann@example.com, bob"};
    CHECK(prMailDraftWrite(&partly, PrMailDraftUse_Send, &from, date, "example.com", message) == PrMailDraftProblem_To);
    // A word after an address, with no comma between them, is part of no address, and not run into the domain.
    PrMailDraftDesc unseparated{.to = "ann@example.com bob"};
    CHECK(prMailDraftWrite(&unseparated, PrMailDraftUse_Send, &from, date, "example.com", message) ==
        PrMailDraftProblem_To);
    // Nor is an address longer than SMTP carries.
    String local;
    for (uint32_t i = 0; i < 250; ++i)
        local.append('a');
    String tooLong = format("ann@example.com, {}@example.com", local);
    PrMailDraftDesc overlong{.to = tooLong};
    CHECK(prMailDraftWrite(&overlong, PrMailDraftUse_Send, &from, date, "example.com", message) ==
        PrMailDraftProblem_To);
    // Nor is one that an SMTP envelope cannot hold, as a quoted local part with an angle bracket in it.
    PrMailDraftDesc bracketed{.to = "\"x>y\"@example.com"};
    CHECK(prMailDraftWrite(&bracketed, PrMailDraftUse_Send, &from, date, "example.com", message) ==
        PrMailDraftProblem_To);
    // Semicolons separate addresses as commas do, as a user may type them.
    PrMailDraftDesc semicolons{.to = "ann@example.com; \"Bo; B\" <bo@example.com>"};
    REQUIRE(prMailDraftWrite(&semicolons, PrMailDraftUse_Send, &from, date, "example.com", message) ==
        PrMailDraftProblem_None);
    REQUIRE(prMailDraftMessageRecipientCount(message) == 2);
    CHECK(prMailDraftMessageRecipients(message)[0] == "ann@example.com");
    CHECK(prMailDraftMessageRecipients(message)[1] == "bo@example.com");
    prMailDraftMessageDestroy(message);
}

TEST_CASE("a draft saved with its Message-ID keeps its Bcc and needs no recipient, and continues as it was") {
    PrStringView references[] = {"first@example.com", "plans@example.com"};
    PrMimeAttachment attachment{.filename = "notes.txt", .type = "text/plain", .bytes = prStringBytes("notes")};
    PrMailDraftDesc draft{
        .to = "Ann <ann@example.com>",
        .bcc = "secret@example.com",
        .subject = "Caf\xC3\xA9",
        .inReplyTo = "plans@example.com",
        .references = references,
        .referenceCount = 2,
        .text = "Hello\n",
        .attachments = &attachment,
        .attachmentCount = 1,
        .messageId = "draft-1@example.com",
    };
    PrMimeAddress from = {.name = "User", .address = "user@example.com", .group = ""};
    PrDateTime date = {.year = 2026, .month = 12, .day = 3, .hour = 12};
    PrMailDraftMessage* message = prMailDraftMessageCreate();
    REQUIRE(prMailDraftWrite(&draft, PrMailDraftUse_Save, &from, date, "example.com", message) ==
        PrMailDraftProblem_None);
    PrMimeMessage* saved = prMimeMessageCreate(prStringFromBytes(prMailDraftMessageBytes(message)));
    const PrMimePart& root = prMimeMessageParts(saved)[0];
    CHECK(prMimePartField(&root, "message-id") == "<draft-1@example.com>");
    CHECK(prMimePartField(&root, "bcc") == "secret@example.com");

    // Continued, the draft is what was saved.
    PrMailDraftStart* start = prMailDraftStartCreate(PrMailCompose_Continue, saved, "Hello\r\n", "user@example.com");
    const PrMailDraftDesc* fields = prMailDraftStartFields(start);
    CHECK(fields->to == "Ann <ann@example.com>");
    CHECK(fields->bcc == "secret@example.com");
    CHECK(fields->subject == "Caf\xC3\xA9");
    CHECK(fields->inReplyTo == "plans@example.com");
    REQUIRE(fields->referenceCount == 2);
    CHECK(fields->references[1] == "plans@example.com");
    CHECK(fields->text == "Hello\n");
    CHECK(fields->messageId == "draft-1@example.com");
    REQUIRE(fields->attachmentCount == 1);
    CHECK(fields->attachments[0].filename == "notes.txt");
    prMailDraftStartDestroy(start);
    prMimeMessageDestroy(saved);

    // Another client's draft writes its identifiers with comments and folds, which are no part of them.
    PrMimeMessage* theirs = prMimeMessageCreate("Message-ID: <draft-3@example.com> (saved)\r\nIn-Reply-To:\r\n "
        "<plans@example.com>\r\nReferences: <root@example.com> (first)\r\n <plans@example.com>\r\n\r\ntext\r\n");
    start = prMailDraftStartCreate(PrMailCompose_Continue, theirs, "text\r\n", "user@example.com");
    fields = prMailDraftStartFields(start);
    CHECK(fields->messageId == "draft-3@example.com");
    CHECK(fields->inReplyTo == "plans@example.com");
    REQUIRE(fields->referenceCount == 2);
    CHECK(fields->references[0] == "root@example.com");
    prMailDraftStartDestroy(start);
    prMimeMessageDestroy(theirs);

    // A field that its user has not finished is saved as typed, which its mailboxes would lose part of, and the draft
    // continues with it as it was. A finished field beside it is saved as mailboxes.
    const char* typed[] = {"Bob Smith", "Bob <", "(note to self)", "ann@example.com, bo", "a@example.com; M\xC3\xBCller"};
    for (const char* text : typed) {
        CAPTURE(text);
        PrMailDraftDesc unfinished{
            .to = text,
            .cc = "Cy <cy@example.com>",
            .bcc = text,
            .subject = "later",
            .messageId = "draft-4@example.com",
        };
        REQUIRE(prMailDraftWrite(&unfinished, PrMailDraftUse_Save, &from, date, "example.com", message) ==
            PrMailDraftProblem_None);
        PrMimeMessage* kept = prMimeMessageCreate(prStringFromBytes(prMailDraftMessageBytes(message)));
        start = prMailDraftStartCreate(PrMailCompose_Continue, kept, "", "user@example.com");
        fields = prMailDraftStartFields(start);
        CHECK(fields->to == text);
        CHECK(fields->cc == "Cy <cy@example.com>");
        CHECK(fields->bcc == text);
        prMailDraftStartDestroy(start);
        prMimeMessageDestroy(kept);
    }

    // A draft with no recipient yet is saved all the same.
    PrMailDraftDesc empty{.subject = "later", .messageId = "draft-2@example.com"};
    CHECK(prMailDraftWrite(&empty, PrMailDraftUse_Save, &from, date, "example.com", message) ==
        PrMailDraftProblem_None);
    CHECK(prMailDraftMessageBytes(message).size != 0);
    CHECK(prMailDraftMessageRecipientCount(message) == 0);
    prMailDraftMessageDestroy(message);
}

TEST_SUITE_END();
