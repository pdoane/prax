#include "pr/mime_message.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

using namespace pr;

// Returns the text of `buffer` and frees the buffer.
String take(PrTextBuffer* buffer) {
    String text = prTextBufferView(buffer);
    prTextBufferReset(buffer);
    return text;
}

// A message parsed from its text, which it keeps alive.
struct Read {
    String bytes;
    PrMimeMessage* message;

    explicit Read(PrStringView text) : bytes(text), message(prMimeMessageCreate(bytes.view())) {}
    ~Read() { prMimeMessageDestroy(message); }
    Read(const Read&) = delete;
    Read& operator=(const Read&) = delete;

    uint32_t count() const { return prMimeMessagePartCount(message); }
    const PrMimePart& operator[](uint32_t index) const { return prMimeMessageParts(message)[index]; }
};

String decoded(const PrMimePart& part) {
    PrTextBuffer out = {};
    prMimePartDecode(&part, &out);
    return take(&out);
}

String text(const PrMimePart& part) {
    PrTextBuffer out = {};
    prMimePartText(&part, &out);
    return take(&out);
}

String headerText(PrStringView value) {
    PrTextBuffer out = {};
    prMimeHeaderDecodeText(value, &out);
    return take(&out);
}

constexpr PrStringView kAlternative = "From: Sender <sender@example.com>\r\n"
    "To: rcpt@example.com\r\n"
    "Subject: =?utf-8?Q?Caf=C3=A9?=\r\n"
    " menu\r\n"
    "MIME-Version: 1.0\r\n"
    "Content-Type: multipart/mixed; boundary=\"outer\"\r\n"
    "\r\n"
    "This is the preamble.\r\n"
    "--outer\r\n"
    "Content-Type: multipart/alternative; boundary=inner\r\n"
    "\r\n"
    "--inner\r\n"
    "Content-Type: text/plain; charset=iso-8859-1\r\n"
    "Content-Transfer-Encoding: quoted-printable\r\n"
    "\r\n"
    "Caf=E9 menu\r\n"
    "--inner\r\n"
    "Content-Type: text/html; charset=utf-8\r\n"
    "\r\n"
    "<p>Caf\xC3\xA9 <img src=\"cid:logo@example.com\"></p>\r\n"
    "--inner--\r\n"
    "--outer\r\n"
    "Content-Type: image/png; name=\"logo.png\"\r\n"
    "Content-ID: <logo@example.com>\r\n"
    "Content-Disposition: inline\r\n"
    "Content-Transfer-Encoding: base64\r\n"
    "\r\n"
    "iVBORw0K\r\n"
    "--outer\r\n"
    "Content-Type: application/pdf\r\n"
    "Content-Disposition: attachment; filename*=utf-8''%E2%82%AC.pdf\r\n"
    "Content-Transfer-Encoding: base64\r\n"
    "\r\n"
    "JVBERg==\r\n"
    "--outer--\r\n"
    "This is the epilogue.\r\n";

// Writes `desc` and returns the message, checking that no line is longer than 998 characters or only whitespace.
String writtenWithin(const PrMimeMessageDesc& desc) {
    PrTextBuffer out = {};
    prMimeMessageWrite(&desc, &out);
    String written = take(&out);
    PrStringView rest = written.view();
    for (size_t at = 0; at < rest.size;) {
        size_t end = at + prStringFind(prStringFrom(rest, at), "\r\n");
        PrStringView line = prStringSlice(rest, at, end - at);
        CHECK(line.size <= 998);
        if (line.size != 0)
            CHECK(prStringTrim(line).size != 0);
        at = end + 2;
    }
    return written;
}
} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a message reads its fields, unfolded on request, and its body") {
    Read read("Received: from a\r\n\tby b\r\nSubject:  Hello\r\nX-Empty:\r\n\r\nBody line\r\nsecond\r\n");
    REQUIRE(read.count() == 1);
    const PrMimePart& part = read[0];
    CHECK(part.fieldCount == 3);
    CHECK(part.fields[0].name == "Received");
    CHECK(part.fields[0].value == "from a\r\n\tby b");
    CHECK(prMimePartField(&part, "subject") == "Hello");
    CHECK(prMimePartField(&part, "x-empty") == "");
    CHECK(prMimePartField(&part, "missing").isNull());
    CHECK(part.type == "text/plain");
    CHECK(part.charset.isNull());
    CHECK(part.parent == kPrMimePartNone);
    CHECK(part.end == 1);
    CHECK(part.body == "Body line\r\nsecond\r\n");
    CHECK(prMimeMessageFindText(read.message, "text/plain") == 0);
    CHECK(prMimeMessageFindText(read.message, "text/html") == kPrMimePartNone);
}

TEST_CASE("a message reads lines that end in LF alone, skips lines that are not fields, and may have no body") {
    Read read("From someone Mon Jan 1\nSubject: lf\nContent-Type: text/plain; charset=utf-8\n\nbody\n");
    CHECK(read[0].fieldCount == 2);
    CHECK(prMimePartField(&read[0], "subject") == "lf");
    CHECK(read[0].charset == "utf-8");
    CHECK(read[0].body == "body\n");
    Read headersOnly("Subject: none");
    CHECK(headersOnly[0].fieldCount == 1);
    CHECK(headersOnly[0].body == "");
    Read bodyOnly("\r\njust a body");
    CHECK(bodyOnly[0].fieldCount == 0);
    CHECK(bodyOnly[0].body == "just a body");
}

TEST_CASE("a multipart message reads its parts in depth-first order, without the preamble and the epilogue") {
    Read read(kAlternative);
    REQUIRE(read.count() == 6);
    CHECK(headerText(prMimePartField(&read[0], "subject")) == "Caf\xC3\xA9 menu");
    CHECK(read[0].type == "multipart/mixed");
    CHECK(read[0].end == 6);
    CHECK(read[1].type == "multipart/alternative");
    CHECK(read[1].parent == 0);
    CHECK(read[1].end == 4);
    CHECK(read[2].type == "text/plain");
    CHECK(read[2].parent == 1);
    CHECK(read[2].body == "Caf=E9 menu");
    CHECK(read[3].type == "text/html");
    CHECK(read[3].body == "<p>Caf\xC3\xA9 <img src=\"cid:logo@example.com\"></p>");
    CHECK(read[4].parent == 0);
    CHECK(read[4].contentId == "logo@example.com");
    CHECK(read[4].disposition == PrMimeDisposition_Inline);
    CHECK(read[4].filename == "logo.png");
    CHECK(decoded(read[4]) == "\x89PNG\r\n");
    CHECK(read[5].disposition == PrMimeDisposition_Attachment);
    CHECK(read[5].filename == "\xE2\x82\xAC.pdf");
    CHECK(decoded(read[5]) == "%PDF");
}

TEST_CASE("the text of a message is decoded from its transfer encoding and its charset") {
    Read read(kAlternative);
    CHECK(prMimeMessageFindText(read.message, "text/plain") == 2);
    CHECK(prMimeMessageFindText(read.message, "TEXT/HTML") == 3);
    CHECK(text(read[2]) == "Caf\xC3\xA9 menu");
    CHECK(text(read[3]) == "<p>Caf\xC3\xA9 <img src=\"cid:logo@example.com\"></p>");
}

TEST_CASE("a multipart body without its closing delimiter ends where the message does") {
    Read read("Content-Type: multipart/mixed; boundary=b\n\n--b\n\nfirst\n--b \nContent-Type: text/html\n\nsecond\n");
    REQUIRE(read.count() == 3);
    CHECK(read[1].body == "first");
    CHECK(read[2].type == "text/html");
    CHECK(read[2].body == "second\n");
    // A line that merely starts with the boundary is not a delimiter.
    Read longer("Content-Type: multipart/mixed; boundary=b\n\n--b\n\n--bx\n--b--\n");
    REQUIRE(longer.count() == 2);
    CHECK(longer[1].body == "--bx");
}

TEST_CASE("a multipart body with no delimiter, or no boundary, has no parts") {
    Read noDelimiter("Content-Type: multipart/mixed; boundary=b\n\nno parts here\n");
    CHECK(noDelimiter.count() == 1);
    Read noBoundary("Content-Type: multipart/mixed\n\n--b\n\nx\n--b--\n");
    CHECK(noBoundary.count() == 1);
}

TEST_CASE("a message that a message holds is a part of its own, and its text is not the outer message's") {
    Read read("Content-Type: multipart/mixed; boundary=b\r\n\r\n"
        "--b\r\n"
        "Content-Type: message/rfc822\r\n\r\n"
        "Subject: inner\r\n"
        "Content-Type: text/plain\r\n\r\n"
        "inner text\r\n"
        "--b--\r\n");
    REQUIRE(read.count() == 3);
    CHECK(read[1].type == "message/rfc822");
    CHECK(read[1].end == 3);
    CHECK(read[2].parent == 1);
    CHECK(prMimePartField(&read[2], "subject") == "inner");
    CHECK(read[2].body == "inner text");
    CHECK(prMimeMessageFindText(read.message, "text/plain") == kPrMimePartNone);
}

TEST_CASE("a message that a message holds in base64 is read from its decoding") {
    Read read("Content-Type: message/rfc822\r\nContent-Transfer-Encoding: base64\r\n\r\n"
        "U3ViamVjdDogaW5uZXINCg0KYm9keQ0K\r\n");
    REQUIRE(read.count() == 2);
    CHECK(prMimePartField(&read[1], "subject") == "inner");
    CHECK(read[1].body == "body\r\n");
}

TEST_CASE("the parts of multipart/digest are messages unless they say otherwise") {
    Read read("Content-Type: multipart/digest; boundary=d\n\n--d\n\nSubject: one\n\nfirst\n--d\n"
        "Content-Type: text/plain\n\nnot a message\n--d--\n");
    REQUIRE(read.count() == 4);
    CHECK(read[1].type == "message/rfc822");
    CHECK(prMimePartField(&read[2], "subject") == "one");
    CHECK(read[3].type == "text/plain");
}

TEST_CASE("a message has no more parts than the limit, however many delimiters its body holds") {
    String text("Content-Type: multipart/mixed; boundary=b\r\n\r\n");
    for (uint32_t i = 0; i < 20000; ++i)
        text.append("--b\r\n");
    text.append("last\r\n--b--\r\n");
    PrMimeMessage* message = prMimeMessageCreate(text);
    // The rest of the body is the last part's.
    CHECK(prMimeMessagePartCount(message) == 4096);
    prMimeMessageDestroy(message);
}

TEST_CASE("parts nest no deeper than the limit") {
    String nested;
    for (uint32_t i = 0; i < 100; ++i)
        nested.append("Content-Type: message/rfc822\n\n");
    nested.append("innermost");
    Read read(nested.view());
    CHECK(read.count() == 65);
}

TEST_CASE("a written message reads back its fields, its text and its attachments") {
    PrMimeAddress to[] = {
        {.name = "Ren\xC3\xA9", .address = "rene@example.com", .group = ""},
        {.name = "", .address = "plain@example.com", .group = ""},
    };
    PrMimeAddress cc[] = {{.name = "Copy, Person", .address = "cc@example.com", .group = ""}};
    PrStringView references[] = {"first@example.com", "second@example.com"};
    String binary;
    for (uint32_t i = 0; i < 300; ++i)
        binary.append(char(i));
    PrMimeAttachment attachments[] = {
        {.filename = "\xE2\x82\xAC rates.bin", .type = "", .bytes = prStringBytes(binary.view())},
        {.filename = "notes.txt", .type = "text/plain", .bytes = prStringBytes("notes")},
    };
    PrMimeMessageDesc desc = {
        .from = {.name = "Sender", .address = "sender@example.com", .group = ""},
        .to = {.addresses = to, .count = 2},
        .cc = {.addresses = cc, .count = 1},
        .subject = "Caf\xC3\xA9 plans",
        .date = {
            .year = 2026,
            .month = 12,
            .day = 3,
            .hour = 9,
            .minute = 30,
            .second = 0,
            .weekday = 0,
            .nanosecond = 0,
            .offset = -8 * 3600,
        },
        .messageId = "new@example.com",
        .inReplyTo = "second@example.com",
        .references = references,
        .referenceCount = 2,
        .text = "Hello Ren\xC3\xA9,\n\n.see you there\n",
        .attachments = attachments,
        .attachmentCount = 2,
    };
    PrTextBuffer out = {};
    prMimeMessageWrite(&desc, &out);
    String written = take(&out);
    PrStringView view = written.view();
    for (size_t i = 0; i < view.size; ++i) {
        if (view.data[i] == '\n')
            REQUIRE(view.data[i - 1] == '\r');
    }
    // The same message writes the same bytes, so a draft saved again unchanged is seen to be unchanged; one whose
    // attachment changed has another boundary. The boundary tells nothing of the Bcc recipients, which a sent message
    // leaves out of the bytes that it shares with its kept copy.
    prMimeMessageWrite(&desc, &out);
    CHECK(take(&out) == written);
    PrMimeAddress bcc[] = {{.name = "", .address = "hidden@example.com", .group = ""}};
    PrMimeMessageDesc copied = desc;
    copied.bcc = {.addresses = bcc, .count = 1};
    prMimeMessageWrite(&copied, &out);
    String kept = take(&out);
    size_t at = prStringFind(view, "boundary=");
    REQUIRE(at != view.size);
    CHECK(prStringContains(kept.view(), prStringHead(prStringFrom(view, at), 36)));
    copied.attachmentCount = 1;
    prMimeMessageWrite(&copied, &out);
    CHECK(!prStringContains(take(&out).view(), prStringHead(prStringFrom(view, at), 36)));

    Read read(view);
    REQUIRE(read.count() == 4);
    const PrMimePart& root = read[0];
    CHECK(root.type == "multipart/mixed");
    CHECK(prMimePartField(&root, "date") == "Thu, 03 Dec 2026 09:30:00 -0800");
    CHECK(headerText(prMimePartField(&root, "subject")) == "Caf\xC3\xA9 plans");
    CHECK(prMimePartField(&root, "message-id") == "<new@example.com>");
    CHECK(prMimePartField(&root, "in-reply-to") == "<second@example.com>");
    CHECK(prMimePartField(&root, "mime-version") == "1.0");
    PrMimeAddressList* recipients = prMimeAddressListCreate(prMimePartField(&root, "to"));
    REQUIRE(prMimeAddressListCount(recipients) == 2);
    CHECK(prMimeAddressListItems(recipients)[0].name == "Ren\xC3\xA9");
    CHECK(prMimeAddressListItems(recipients)[1].address == "plain@example.com");
    prMimeAddressListDestroy(recipients);
    PrMimeAddressList* copies = prMimeAddressListCreate(prMimePartField(&root, "cc"));
    CHECK(prMimeAddressListItems(copies)[0].name == "Copy, Person");
    prMimeAddressListDestroy(copies);
    PrStringView rest = prMimePartField(&root, "references");
    PrStringView id = {};
    CHECK((prMimeHeaderNextMessageId(&rest, &id) && id == "first@example.com"));
    CHECK((prMimeHeaderNextMessageId(&rest, &id) && id == "second@example.com"));

    uint32_t body = prMimeMessageFindText(read.message, "text/plain");
    REQUIRE(body == 1);
    CHECK(read[1].encoding == PrMimeTransferEncoding_QuotedPrintable);
    CHECK(text(read[1]) == "Hello Ren\xC3\xA9,\r\n\r\n.see you there\r\n");
    CHECK(read[2].disposition == PrMimeDisposition_Attachment);
    CHECK(read[2].type == "application/octet-stream");
    CHECK(read[2].filename == "\xE2\x82\xAC rates.bin");
    CHECK(decoded(read[2]) == binary.view());
    CHECK(read[3].type == "text/plain");
    CHECK(read[3].filename == "notes.txt");
    CHECK(decoded(read[3]) == "notes");
}

TEST_CASE("a written header leaves out an address that no line could hold, and keeps the others") {
    String local;
    for (uint32_t i = 0; i < 2000; ++i)
        local.append('a');
    String huge = format("{}@example.com", local);
    PrMimeAddress to[] = {
        {.name = "", .address = "ann@example.com", .group = ""},
        {.name = "", .address = huge, .group = ""},
        {.name = "Bo", .address = "bo@example.com", .group = ""},
    };
    PrMimeMessageDesc desc = {
        .from = {.name = "", .address = "a@example.com", .group = ""},
        .to = {.addresses = to, .count = 3},
        .subject = "s",
        .date = {.year = 2026, .month = 1, .day = 2},
        .messageId = "id@example.com",
        .text = "text",
    };
    PrTextBuffer out = {};
    prMimeMessageWrite(&desc, &out);
    String written = take(&out);
    for (PrStringView rest = written.view(); !rest.isEmpty();) {
        size_t end = prStringFind(rest, "\r\n");
        CHECK(end <= 998);
        rest = prStringFrom(rest, end + 2);
    }
    CHECK(prStringContains(written.view(), "To: ann@example.com, Bo <bo@example.com>\r\n"));
}

TEST_CASE("a message holds at most 4096 parts, however its multiparts nest") {
    // A multipart of 4094 parts, then a chain of multiparts nested as deep as reading goes, each of several parts.
    String text = "Content-Type: multipart/mixed; boundary=top\r\n\r\n";
    for (uint32_t i = 0; i < 4094; ++i)
        text.append("--top\r\n\r\nx\r\n");
    text.append("--top\r\n");
    for (uint32_t level = 0; level < 60; ++level)
        text.append(format("Content-Type: multipart/mixed; boundary=b{}\r\n\r\n--b{}\r\n\r\ny\r\n--b{}\r\n\r\nz\r\n--b{}\r\n",
            level, level, level, level));
    text.append("\r\nleaf\r\n");
    for (uint32_t level = 60; level-- > 0;)
        text.append(format("--b{}\r\n\r\nw\r\n--b{}--\r\n", level, level));
    text.append("--top\r\n\r\nafter\r\n--top--\r\n");
    PrMimeMessage* message = prMimeMessageCreate(text.view());
    CHECK(prMimeMessagePartCount(message) <= 4096);
    CHECK(prMimeMessagePartCount(message) > 4000);
    prMimeMessageDestroy(message);
}

TEST_CASE("a written message of short ASCII lines is one part in 7bit") {
    PrMimeMessageDesc desc = {
        .from = {.name = "", .address = "a@example.com", .group = ""},
        .subject = "plain",
        .date = {
            .year = 2026,
            .month = 1,
            .day = 2,
            .hour = 0,
            .minute = 0,
            .second = 0,
            .weekday = 0,
            .nanosecond = 0,
            .offset = 0,
        },
        .messageId = "id@example.com",
        .inReplyTo = "",
        .references = nullptr,
        .referenceCount = 0,
        .text = "line one\nline two",
        .attachments = nullptr,
        .attachmentCount = 0,
    };
    PrTextBuffer out = {};
    prMimeMessageWrite(&desc, &out);
    String written = take(&out);
    Read read(written.view());
    REQUIRE(read.count() == 1);
    CHECK(prMimePartField(&read[0], "to").isNull());
    CHECK(read[0].encoding == PrMimeTransferEncoding_SevenBit);
    CHECK(read[0].charset == "utf-8");
    CHECK(read[0].body == "line one\r\nline two\r\n");
}

TEST_CASE("a written message of ASCII lines that start with \".\" or \"From \" is quoted-printable") {
    constexpr PrStringView kTexts[] = {"Hi\nFrom here on, no.\n", ".\nThe end"};
    for (PrStringView text : kTexts) {
        PrMimeMessageDesc desc = {
            .from = {.name = "", .address = "a@example.com", .group = ""},
            .subject = "plain",
            .date = {.year = 2026, .month = 1, .day = 2},
            .messageId = "id@example.com",
            .text = text,
        };
        PrTextBuffer out = {};
        prMimeMessageWrite(&desc, &out);
        String written = take(&out);
        Read read(written.view());
        REQUIRE(read.count() == 1);
        CHECK(read[0].encoding == PrMimeTransferEncoding_QuotedPrintable);
        CHECK(!prStringContains(written.view(), "\r\nFrom "));
        CHECK(!prStringContains(written.view(), "\r\n.\r\n"));
    }
}

TEST_CASE("a written message's address field may hold text in place of mailboxes, which reads back as it was") {
    PrMimeAddress cc = {.name = "", .address = "cc@example.com", .group = ""};
    PrMimeMessageDesc desc = {
        .from = {.name = "", .address = "a@example.com", .group = ""},
        .to = {.text = "Bob Smith, M\xC3\xBCller <"},
        .cc = {.addresses = &cc, .count = 1, .text = "line\r\nBcc: x@evil.example"},
        .subject = "s",
        .date = {.year = 2026, .month = 1, .day = 2},
        .messageId = "id@example.com",
        .text = "text",
    };
    PrTextBuffer out = {};
    prMimeMessageWrite(&desc, &out);
    String written = take(&out);
    Read read(written.view());
    REQUIRE(read.count() == 1);
    CHECK(headerText(prMimePartField(&read[0], "to")) == "Bob Smith, M\xC3\xBCller <");
    // The text takes the mailboxes' place, and cannot end its field.
    CHECK(headerText(prMimePartField(&read[0], "cc")) == "line\r\nBcc: x@evil.example");
    CHECK(prMimePartField(&read[0], "bcc").isNull());
}

TEST_CASE("a written message keeps hostile ids, addresses and types inside their own fields") {
    PrMimeAddress to = {.name = "", .address = "b@example.com>\r\nBcc: <x@evil.example", .group = ""};
    PrStringView references[] = {"one@example.com>\r\nX-Injected: 1"};
    PrMimeAttachment attachment = {
        .filename = "a.txt",
        .type = "text/plain\r\nX-Injected: 2",
        .bytes = prStringBytes("hi"),
    };
    PrMimeMessageDesc desc = {
        .from = {.name = "", .address = "a@example.com", .group = ""},
        .to = {.addresses = &to, .count = 1},
        .subject = "s",
        .date = {.year = 2026, .month = 1, .day = 2},
        .messageId = "id@example.com>\r\nX-Injected: 3",
        .inReplyTo = "",
        .references = references,
        .referenceCount = 1,
        .text = "text",
        .attachments = &attachment,
        .attachmentCount = 1,
    };
    PrTextBuffer out = {};
    prMimeMessageWrite(&desc, &out);
    String written = take(&out);
    CHECK(prStringFind(written.view(), "\r\nX-Injected") == written.view().size);
    CHECK(prStringFind(written.view(), "\r\nBcc") == written.view().size);
    // The address loses its line break, and what an atom cannot hold is quoted.
    CHECK(prStringFind(written.view(), "To: \"b@example.com>Bcc: <x\"@evil.example\r\n") != written.view().size);
    CHECK(prStringFind(written.view(), "Message-ID: <id@example.comX-Injected: 3>\r\n") != written.view().size);
}

TEST_CASE("a body part whose first line is not a field has no header, and keeps that line in its body") {
    Read read("Content-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\nhello world\r\n--b\r\n"
        "Content-Type: text/html\r\n\r\n<p>hi</p>\r\n--b--\r\n");
    REQUIRE(read.count() == 3);
    CHECK(read[1].type == "text/plain");
    CHECK(read[1].body == "hello world");
    CHECK(read[2].type == "text/html");
    CHECK(read[2].body == "<p>hi</p>");
}

TEST_CASE("a written address cannot open a quoted string, comment or group that swallows the addresses after it") {
    PrMimeAddress to[] = {
        {.name = "", .address = "x\"@evil.example", .group = ""},
        {.name = "", .address = "alice@corp.example", .group = ""},
    };
    PrMimeMessageDesc desc = {
        .from = {.name = "", .address = "a@example.com", .group = ""},
        .to = {.addresses = to, .count = 2},
        .subject = "s",
        .date = {.year = 2026, .month = 1, .day = 2},
        .messageId = "id@example.com",
        .text = "text",
    };
    PrTextBuffer out = {};
    prMimeMessageWrite(&desc, &out);
    String written = take(&out);
    PrMimeMessage* read = prMimeMessageCreate(written.view());
    PrMimeAddressList* list = prMimeAddressListCreate(prMimePartField(&prMimeMessageParts(read)[0], "to"));
    REQUIRE(prMimeAddressListCount(list) == 2);
    CHECK(prMimeAddressListItems(list)[1].address == "alice@corp.example");
    prMimeAddressListDestroy(list);
    prMimeMessageDestroy(read);
}

TEST_CASE("enclosed messages in quoted-printable, nested in each other, are decoded only so far") {
    // Each level is a message/rfc822 part in quoted-printable that holds the next, around a large text, so that each
    // decoded copy is as large as the message.
    String tail;
    for (int i = 0; i < 20000; ++i)
        tail.append("tail text ");
    String message = tail;
    for (int level = 0; level < 60; ++level) {
        message = format("Content-Type: message/rfc822\r\nContent-Transfer-Encoding: quoted-printable\r\n\r\n{}", message);
    }
    PrMimeMessage* read = prMimeMessageCreate(message.view());
    // A few levels are read, and the rest is a leaf.
    CHECK(prMimeMessagePartCount(read) > 1);
    CHECK(prMimeMessagePartCount(read) < 10);
    prMimeMessageDestroy(read);
}

TEST_CASE("a type that is not token/token is read as none, and written as application/octet-stream") {
    PrMimeMessage* read = prMimeMessageCreate("Content-Type: application/\"pdf; name=plan.pdf\r\n\r\nbody\r\n");
    CHECK(prMimeMessageParts(read)[0].type == "text/plain");
    prMimeMessageDestroy(read);

    // An attachment whose type came from a hostile message keeps its name.
    PrMimeAttachment attachment{.filename = "plan.pdf", .type = "application/\"pdf", .bytes = prStringBytes("%PDF")};
    PrMimeMessageDesc desc = {
        .from = {.name = "", .address = "a@example.com", .group = ""},
        .subject = "s",
        .date = {.year = 2026, .month = 1, .day = 2},
        .messageId = "id@example.com",
        .text = "text",
        .attachments = &attachment,
        .attachmentCount = 1,
    };
    PrTextBuffer out = {};
    prMimeMessageWrite(&desc, &out);
    String written = take(&out);
    PrMimeMessage* again = prMimeMessageCreate(written.view());
    REQUIRE(prMimeMessagePartCount(again) == 3);
    CHECK(prMimeMessageParts(again)[2].type == "application/octet-stream");
    CHECK(prMimeMessageParts(again)[2].filename == "plan.pdf");
    prMimeMessageDestroy(again);
}

TEST_CASE("a written header keeps every line within 998 characters for long space runs, filenames and identifiers") {
    String spaces;
    for (int i = 0; i < 2000; ++i)
        spaces.append(' ');
    String filename;
    for (int i = 0; i < 2000; ++i)
        filename.append('f');
    filename.append(".txt");
    String id;
    for (int i = 0; i < 2000; ++i)
        id.append('i');
    id.append("@example.com");
    PrMimeAttachment attachments[] = {{.filename = filename.view(), .type = "text/plain", .bytes = prStringBytes("x")}};
    PrStringView references[] = {id.view(), "short@example.com"};
    const String subjects[] = {format("a{}b", spaces.view()), format("a{}", spaces.view())};
    for (const String& subject : subjects) {
        PrMimeMessageDesc desc = {
            .from = {.name = "", .address = "a@example.com", .group = ""},
            .subject = subject.view(),
            .date = {.year = 2026, .month = 1, .day = 2},
            .messageId = "id@example.com",
            .inReplyTo = id.view(),
            .references = references,
            .referenceCount = 2,
            .text = "text",
            .attachments = attachments,
            .attachmentCount = 1,
        };
        String written = writtenWithin(desc);
        PrMimeMessage* read = prMimeMessageCreate(written.view());
        const PrMimePart& top = prMimeMessageParts(read)[0];
        PrTextBuffer decoded = {};
        prMimeHeaderDecodeText(prMimePartField(&top, "subject"), &decoded);
        CHECK(prTextBufferView(&decoded) == subject.view());
        prTextBufferReset(&decoded);
        // An identifier that no line holds is left out; the others stay.
        CHECK(prMimePartField(&top, "in-reply-to").isNull());
        CHECK(prStringTrim(prMimePartField(&top, "references")) == "<short@example.com>");
        bool found = false;
        for (uint32_t i = 0; i < prMimeMessagePartCount(read); ++i)
            found = found || prMimeMessageParts(read)[i].filename == filename.view();
        CHECK(found);
        prMimeMessageDestroy(read);
    }
    // Without an identifier that a line holds, there is no References field, which holds at least one.
    PrStringView tooLong[] = {id.view()};
    PrMimeMessageDesc desc = {
        .from = {.name = "", .address = "a@example.com", .group = ""},
        .subject = "s",
        .date = {.year = 2026, .month = 1, .day = 2},
        .messageId = "id@example.com",
        .references = tooLong,
        .referenceCount = 1,
        .text = "text",
    };
    String written = writtenWithin(desc);
    CHECK(prStringFind(written.view(), "References") == written.view().size);
}

TEST_CASE("a subject is folded only where no line of whitespace alone is left, whatever tabs it holds") {
    String words;
    for (int i = 0; i < 30; ++i)
        words.append("word ");
    const String subjects[] = {format("{}end \t", words), format("{}\t \t next", words)};
    for (const String& subject : subjects) {
        CAPTURE(subject);
        PrTextBuffer out = {};
        prMimeHeaderEncodeText(subject.view(), 9, &out);
        PrStringView text = prTextBufferView(&out);
        for (size_t at = 0; at < text.size;) {
            size_t end = at + prStringFind(prStringFrom(text, at), "\r\n");
            bool blank = true;
            for (size_t i = at; i < end; ++i)
                blank = blank && prAsciiIsTabOrSpace(text.data[i]);
            CHECK(!blank);
            at = end + 2;
        }
        PrTextBuffer decoded = {};
        prMimeHeaderDecodeText(text, &decoded);
        CHECK(prTextBufferView(&decoded) == subject.view());
        prTextBufferReset(&decoded);
        prTextBufferReset(&out);
    }
}

TEST_CASE("an address field keeps every line within 998 characters, whatever its plain names and addresses") {
    // A name of quotes, which a quoted string doubles, and an atom name beside a long address, each with room for
    // itself alone on a line but not with its address.
    String quotes, atoms, local;
    for (int i = 0; i < 450; ++i)
        quotes.append('"');
    for (int i = 0; i < 800; ++i)
        atoms.append('a');
    for (int i = 0; i < 280; ++i)
        local.append('b');
    String longAddress = format("{}@example.com", local);
    String longerLocal;
    for (int i = 0; i < 88; ++i)
        longerLocal.append('c');
    String address = format("{}@example.com", longerLocal);
    PrMimeAddress to[] = {
        {.name = quotes.view(), .address = address.view(), .group = ""},
        {.name = atoms.view(), .address = longAddress.view(), .group = ""},
    };
    PrTextBuffer out = {};
    prMimeHeaderEncodeAddresses(to, 2, 4, &out);
    PrStringView text = prTextBufferView(&out);
    size_t longest = 0;
    for (size_t at = 0; at < text.size;) {
        size_t end = at + prStringFind(prStringFrom(text, at), "\r\n");
        longest = end - at > longest ? end - at : longest;
        at = end + 2;
    }
    CHECK(longest + 4 <= 998);
    // Both names still read back as they were written.
    PrMimeAddressList* read = prMimeAddressListCreate(text);
    REQUIRE(prMimeAddressListCount(read) == 2);
    CHECK(prMimeAddressListItems(read)[0].name == quotes.view());
    CHECK(prMimeAddressListItems(read)[1].name == atoms.view());
    CHECK(prMimeAddressListItems(read)[1].address == longAddress.view());
    prMimeAddressListDestroy(read);
    prTextBufferReset(&out);
}

TEST_CASE("a written header keeps every line within 998 characters, whatever the subject and names") {
    String word;
    for (int i = 0; i < 2000; ++i)
        word.append('x');
    String name;
    for (int i = 0; i < 400; ++i)
        name.append("\xC3\xA9");
    PrMimeAddress to[] = {{.name = name.view(), .address = "ann@example.com", .group = ""}};
    PrMimeMessageDesc desc = {
        .from = {.name = "", .address = "a@example.com", .group = ""},
        .to = {.addresses = to, .count = 1},
        .subject = word.view(),
        .date = {.year = 2026, .month = 1, .day = 2},
        .messageId = "id@example.com",
        .text = "text",
    };
    PrTextBuffer out = {};
    prMimeMessageWrite(&desc, &out);
    String written = take(&out);
    PrStringView rest = written.view();
    size_t longest = 0;
    for (size_t at = 0; at < rest.size;) {
        size_t end = at + prStringFind(prStringFrom(rest, at), "\r\n");
        longest = end - at > longest ? end - at : longest;
        at = end + 2;
    }
    CHECK(longest <= 998);
    PrMimeMessage* read = prMimeMessageCreate(written.view());
    PrTextBuffer subject = {};
    prMimeHeaderDecodeText(prMimePartField(&prMimeMessageParts(read)[0], "subject"), &subject);
    CHECK(prTextBufferView(&subject) == word.view());
    prTextBufferReset(&subject);
    PrMimeAddressList* list = prMimeAddressListCreate(prMimePartField(&prMimeMessageParts(read)[0], "to"));
    REQUIRE(prMimeAddressListCount(list) == 1);
    CHECK(prMimeAddressListItems(list)[0].name == name.view());
    prMimeAddressListDestroy(list);
    prMimeMessageDestroy(read);
}

TEST_CASE("a part's filename becomes a name that shows what the file is, without its path or what hides it") {
    auto safe = [](PrStringView filename) {
        PrMimePart part{};
        part.filename = filename;
        PrTextBuffer out = {};
        prMimePartSafeFilename(&part, &out);
        String name = prTextBufferView(&out);
        prTextBufferReset(&out);
        return name;
    };
    CHECK(safe("plan.pdf") == "plan.pdf");
    CHECK(safe("Caf\xC3\xA9 menu.pdf") == "Caf\xC3\xA9 menu.pdf");
    // A right-to-left override would show "invoice\xE2\x80\xAE" "fdp.exe" as "invoiceexe.pdf".
    CHECK(safe("invoice\xE2\x80\xAE" "fdp.exe") == "invoicefdp.exe");
    CHECK(safe("a\xE2\x80\x8B" "b\xE2\x80\xA8" "c\td.txt") == "abcd.txt");
    CHECK(safe("../../etc/passwd") == "passwd");
    CHECK(safe("C:\\Windows\\evil.dll") == "evil.dll");
    CHECK(safe("C:evil.dll") == "C_evil.dll");
    CHECK(safe(" .bashrc ") == "bashrc");
    CHECK(safe("report.pdf. . ") == "report.pdf");
    CHECK(safe("\xE2\x80\xAE") == "");
    CHECK(safe("") == "");
}
