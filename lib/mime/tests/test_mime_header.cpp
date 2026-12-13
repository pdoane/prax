#include "pr/mime_header.h"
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

String text(PrStringView value) {
    PrTextBuffer out = {};
    prMimeHeaderDecodeText(value, &out);
    return take(&out);
}

String encodedText(PrStringView value, uint32_t used) {
    PrTextBuffer out = {};
    prMimeHeaderEncodeText(value, used, &out);
    return take(&out);
}

// Formats a mailbox as "name <address> [group]", so a whole list can be compared in one check.
String describe(PrStringView value) {
    PrMimeAddressList* list = prMimeAddressListCreate(value);
    String out;
    for (uint32_t i = 0; i < prMimeAddressListCount(list); ++i) {
        const PrMimeAddress& mailbox = prMimeAddressListItems(list)[i];
        if (i != 0)
            out.append(" | ");
        out.append(mailbox.name);
        out.append(" <");
        out.append(mailbox.address);
        out.append('>');
        if (mailbox.group.size != 0) {
            out.append(" [");
            out.append(mailbox.group);
            out.append(']');
        }
    }
    prMimeAddressListDestroy(list);
    return out;
}

String messageIds(PrStringView value) {
    String out;
    PrStringView id = {};
    while (prMimeHeaderNextMessageId(&value, &id)) {
        if (!out.isEmpty())
            out.append(' ');
        out.append(id);
    }
    return out;
}

String parameter(PrStringView value, PrStringView name) {
    PrMimeParameterList* list = prMimeParameterListCreate(value);
    String out = prMimeParameterListFind(list, name);
    prMimeParameterListDestroy(list);
    return out;
}

// Returns true if every line of `text` has at most `limit` characters and every line after the first is a folded
// continuation.
bool isFoldedWithin(PrStringView text, size_t limit) {
    size_t start = 0;
    for (size_t i = 0; i <= text.size; ++i) {
        if (i < text.size && text.data[i] != '\n')
            continue;
        size_t end = i > start && text.data[i - 1] == '\r' ? i - 1 : i;
        if (end - start > limit || (start != 0 && start < text.size && text.data[start] != ' '))
            return false;
        start = i + 1;
    }
    return true;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("unstructured text decodes its encoded words and unfolds its lines") {
    CHECK(text("plain subject") == "plain subject");
    CHECK(text("folded\r\n subject") == "folded subject");
    CHECK(text("=?UTF-8?B?Y2Fmw6k=?=") == "caf\xC3\xA9");
    CHECK(text("=?iso-8859-1?q?caf=E9_au_lait?=") == "caf\xC3\xA9 au lait");
    CHECK(text("Re: =?utf-8?Q?caf=C3=A9?= time") == "Re: caf\xC3\xA9 time");
    // An RFC 2231 language may follow the charset.
    CHECK(text("=?utf-8*en?Q?hi?=") == "hi");
}

TEST_CASE("the whitespace between encoded words is removed, and a character split between words reads whole") {
    CHECK(text("=?utf-8?Q?a?= =?utf-8?Q?b?=") == "ab");
    CHECK(text("=?utf-8?Q?a?=\r\n\t=?utf-8?Q?_b?=") == "a b");
    // U+20AC is E2 82 AC, split here after its first byte.
    CHECK(text("=?utf-8?B?4g==?= =?utf-8?B?gqw=?=") == "\xE2\x82\xAC");
    CHECK(text("=?utf-8?Q?a?= plain =?utf-8?Q?b?=") == "a plain b");
}

TEST_CASE("text that is not an encoded word is kept, 8-bit text reads as UTF-8, and unknown charsets as UTF-8") {
    CHECK(text("=?utf-8?X?abc?=") == "=?utf-8?X?abc?=");
    CHECK(text("=?utf-8?Q?no end") == "=?utf-8?Q?no end");
    CHECK(text("raw caf\xC3\xA9") == "raw caf\xC3\xA9");
    CHECK(text("bad \xFF byte") == "bad \xEF\xBF\xBD byte");
    CHECK(text("=?x-unknown?Q?caf=C3=A9?=") == "caf\xC3\xA9");
}

TEST_CASE("unstructured text encodes as itself where it is ASCII, and as encoded words otherwise") {
    CHECK(encodedText("Hello there", 9) == "Hello there");
    CHECK(text(encodedText("Caf\xC3\xA9 au lait", 9).view()) == "Caf\xC3\xA9 au lait");
    CHECK(text(encodedText("looks =?like?= a word", 9).view()) == "looks =?like?= a word");
    String longText;
    for (uint32_t i = 0; i < 40; ++i)
        longText.append(i % 3 == 0 ? "\xE2\x82\xAC\xE2\x82\xAC " : "word ");
    String encoded = encodedText(longText.view(), 9);
    CHECK(isFoldedWithin(encoded.view(), 78));
    CHECK(text(encoded.view()) == longText.view());
    String longAscii;
    for (uint32_t i = 0; i < 40; ++i)
        longAscii.append("word ");
    String folded = encodedText(prStringTrim(longAscii.view()), 9);
    CHECK(isFoldedWithin(folded.view(), 78));
    CHECK(text(folded.view()) == prStringTrim(longAscii.view()));
}

TEST_CASE("an address list reads its mailboxes, their display names and their groups") {
    CHECK(describe("user@example.com") == " <user@example.com>");
    CHECK(describe("A User <a@example.com>, \"Last, First\" <b@example.com>") ==
        "A User <a@example.com> | Last, First <b@example.com>");
    CHECK(describe("=?utf-8?Q?Ren=C3=A9?= <rene@example.com>") == "Ren\xC3\xA9 <rene@example.com>");
    CHECK(describe("Team: a@example.com, B <b@example.com>;, c@example.com") ==
        " <a@example.com> [Team] | B <b@example.com> [Team] |  <c@example.com>");
    CHECK(describe("undisclosed-recipients:;") == "");
    CHECK(describe("old@example.com (Old Style)") == "Old Style <old@example.com>");
    CHECK(describe("<@relay.example:route@example.com>") == " <route@example.com>");
    CHECK(describe("\"quoted\\\"name\" <q@example.com>") == "quoted\"name <q@example.com>");
    CHECK(describe("Folded\r\n Name <f@example.com>") == "Folded Name <f@example.com>");
    CHECK(describe("a@example.com,, ,b@example.com") == " <a@example.com> |  <b@example.com>");
    CHECK(describe("") == "");
    // Whitespace beside a dot or the at sign is obsolete syntax, and goes; anywhere else, it parts text that no
    // addr-spec holds, which stays apart rather than run together into another mailbox.
    CHECK(describe("first . last @ example.com") == " <first.last@example.com>");
    CHECK(describe("<a (comment) @example.com>") == " <a@example.com>");
    CHECK(describe("a@b.com bob") == " <a@b.com bob>");
    CHECK(describe("<a@b.com\r\n bob>") == " <a@b.com bob>");
}

TEST_CASE("addresses encode into a list that reads back the same") {
    PrMimeAddress mailboxes[] = {
        {.name = "", .address = "plain@example.com", .group = ""},
        {.name = "Simple Name", .address = "simple@example.com", .group = ""},
        {.name = "Last, First", .address = "comma@example.com", .group = ""},
        {.name = "Ren\xC3\xA9 \xE2\x82\xAC", .address = "rene@example.com", .group = ""},
    };
    PrTextBuffer out = {};
    prMimeHeaderEncodeAddresses(mailboxes, 4, 4, &out);
    String encoded = take(&out);
    CHECK(isFoldedWithin(encoded.view(), 78));
    CHECK(describe(encoded.view()) ==
        " <plain@example.com> | Simple Name <simple@example.com> | Last, First <comma@example.com> | "
        "Ren\xC3\xA9 \xE2\x82\xAC <rene@example.com>");
}

TEST_CASE("encoded words keep each of their lines, with what shares it, within RFC 2047's 76 characters") {
    // "Subject: " takes nine characters of the first line.
    String subject;
    for (int i = 0; i < 12; ++i)
        subject.append("Gr\xC3\xBC\xC3\x9F\xE2\x82\xAC ");
    subject.append("end");
    String encoded = encodedText(subject.view(), 9);
    CHECK(isFoldedWithin(format("Subject: {}", encoded).view(), 76));
    CHECK(text(encoded.view()) == subject);
    // A display name in encoded words shares its first line with the field's name and the mailboxes before it, and its
    // last with its address.
    String name;
    for (int i = 0; i < 8; ++i)
        name.append("Ren\xC3\xA9 ");
    name.append("\xF0\x9F\x93\xAE");
    PrMimeAddress mailboxes[] = {
        {.name = "", .address = "first.mailbox.with.a.long.name@example.com", .group = ""},
        {.name = name.view(), .address = "a.rather.long.address.for.its.line@example.com", .group = ""},
        {.name = name.view(), .address = "b@example.com", .group = ""},
    };
    PrTextBuffer out = {};
    prMimeHeaderEncodeAddresses(mailboxes, 3, 4, &out);
    String addresses = take(&out);
    CHECK(isFoldedWithin(format("To: {}", addresses).view(), 76));
    CHECK(describe(addresses.view()) ==
        format(" <first.mailbox.with.a.long.name@example.com> | {} <a.rather.long.address.for.its.line@example.com> | "
            "{} <b@example.com>", name, name));
}

TEST_CASE("a domain literal's colons open no group") {
    CHECK(describe("a@[IPv6:::1], b@c.com") == " <a@[IPv6:::1]> |  <b@c.com>");
    CHECK(describe("Ann <ann@[192.0.2.1]>, team: c@d.com;") == "Ann <ann@[192.0.2.1]> |  <c@d.com> [team]");
}

TEST_CASE("an address encodes as an addr-spec that names the same mailbox, quoted where an atom cannot hold it") {
    PrMimeAddress mailboxes[] = {
        {.name = "", .address = "\"john smith\"@example.com", .group = ""},
        {.name = "John", .address = "john smith@example.com", .group = ""},
        {.name = "", .address = "ann@[IPv6:2001:db8::1]", .group = ""},
        {.name = "", .address = "first.last+tag@example.com", .group = ""},
    };
    PrTextBuffer out = {};
    prMimeHeaderEncodeAddresses(mailboxes, 4, 4, &out);
    String encoded = take(&out);
    CHECK(encoded == "\"john smith\"@example.com, John <\"john smith\"@example.com>,\r\n ann@[IPv6:2001:db8::1],"
        " first.last+tag@example.com");
    CHECK(describe(encoded.view()) ==
        " <\"john smith\"@example.com> | John <\"john smith\"@example.com> |  <ann@[IPv6:2001:db8::1]> | "
        " <first.last+tag@example.com>");
}

TEST_CASE("message identifiers read from their angle brackets, and from bare words that hold an @") {
    CHECK(messageIds("<a@example.com>") == "a@example.com");
    CHECK(messageIds("<a@x> (comment <c@x>)\r\n <b@x>") == "a@x b@x");
    CHECK(messageIds("bare@example.com <b@x>") == "bare@example.com b@x");
    CHECK(messageIds("<> words without at") == "");
    PrTextBuffer out = {};
    prMimeHeaderNewMessageId("example.com", &out);
    String id = take(&out);
    CHECK(id.view().size == 24 + 12);
    CHECK(prStringEndsWith(id.view(), "@example.com"));
}

TEST_CASE("an identifier's mid: or cid: URL escapes what a path cannot hold, and reads back as the identifier") {
    PrTextBuffer out = {};
    prMimeHeaderAppendIdUrl("mid", "plans@example.com", &out);
    CHECK(take(&out) == "mid:plans@example.com");
    // A "%" is escaped too, so that it never reads as an escape; so are "/", "?", "#", spaces and bytes above ASCII.
    PrStringView odd = "a%41/b?c#d e\xC3\xA9@x";
    prMimeHeaderAppendIdUrl("cid", odd, &out);
    String url = take(&out);
    CHECK(url == "cid:a%2541%2Fb%3Fc%23d%20e%C3%A9@x");
    CHECK(prMimeHeaderIdOfUrl(url.view(), "cid", &out));
    CHECK(take(&out) == odd);
    // The scheme reads in any case, but the identifier keeps its own.
    CHECK(prMimeHeaderIdOfUrl("CID:Logo@X", "cid", &out));
    CHECK(take(&out) == "Logo@X");
    CHECK_FALSE(prMimeHeaderIdOfUrl("mid:a@x", "cid", &out));
    CHECK_FALSE(prMimeHeaderIdOfUrl("cidx:a@x", "cid", &out));
    CHECK_FALSE(prMimeHeaderIdOfUrl("cid", "cid", &out));
    CHECK(take(&out) == "");
}

TEST_CASE("a date reads without its comments and folding") {
    PrDateTime date = {};
    REQUIRE(prMimeHeaderDate("Tue, 1 Jul 2003 10:52:37 +0200", &date));
    CHECK(date.year == 2003);
    CHECK(date.month == 7);
    CHECK(date.day == 1);
    CHECK(date.hour == 10);
    CHECK(date.offset == 7200);
    REQUIRE(prMimeHeaderDate(" Fri, 21 Nov 1997\r\n 09:55:06 -0600 (MDT)", &date));
    CHECK(date.offset == -21600);
    CHECK(!prMimeHeaderDate("not a date", &date));
}

TEST_CASE("parameters read their values, quoted, unquoted or encoded with their charset in sections") {
    PrMimeParameterList* list = prMimeParameterListCreate("Text/Plain; CHARSET=\"utf-8\"; format=flowed (comment)");
    CHECK(prMimeParameterListValue(list) == "text/plain");
    CHECK(prMimeParameterListCount(list) == 2);
    CHECK(prMimeParameterListItems(list)[0].name == "charset");
    CHECK(prMimeParameterListFind(list, "Charset") == "utf-8");
    CHECK(prMimeParameterListFind(list, "format") == "flowed");
    CHECK(prMimeParameterListFind(list, "missing").isNull());
    prMimeParameterListDestroy(list);
    // The example from RFC 2231 section 4.1.
    CHECK(parameter("message/external-body; access-type=URL;\r\n"
        " title*0*=us-ascii'en'This%20is%20even%20more%20;\r\n"
        " title*1*=%2A%2A%2Afun%2A%2A%2A%20;\r\n"
        " title*2=\"isn't it!\"", "title") == "This is even more ***fun*** isn't it!");
    CHECK(parameter("attachment; filename*=UTF-8''%E2%82%AC%20rates.pdf", "filename") == "\xE2\x82\xAC rates.pdf");
    CHECK(parameter("attachment; filename=\"plain.pdf\"; filename*=utf-8''better.pdf", "filename") == "better.pdf");
    CHECK(parameter("attachment; filename*1=\"b.txt\"; filename*0=\"a\"", "filename") == "ab.txt");
    CHECK(parameter("attachment; filename=\"=?utf-8?B?w6kucGRm?=\"", "filename") == "\xC3\xA9.pdf");
    CHECK(parameter("attachment; filename=my file.pdf; size=3", "filename") == "my file.pdf");
    CHECK(parameter("text/plain; charset=\"a;b\"; x=1", "x") == "1");
    CHECK(parameter("attachment; filename*=iso-8859-1'fr'caf%E9.txt", "filename") == "caf\xC3\xA9.txt");
    // A section that is given twice counts once, and the sections stop at the first missing one.
    CHECK(parameter("attachment; name*0=a; name*1=b; name*1=x; name*3=d", "name") == "ab");
    // Names are listed in the order of their first parameters.
    list = prMimeParameterListCreate("x; b*1=2; a=1; b*0=1");
    REQUIRE(prMimeParameterListCount(list) == 2);
    CHECK(prMimeParameterListItems(list)[0].name == "b");
    CHECK(prMimeParameterListItems(list)[0].value == "12");
    CHECK(prMimeParameterListItems(list)[1].name == "a");
    prMimeParameterListDestroy(list);
}

TEST_CASE("a header of many parameter sections or unended encoded words reads in time linear in its size") {
    // Fifty thousand sections, given last first.
    String sections = "attachment";
    for (uint32_t i = 50000; i-- > 0;)
        sections.append(format("; name*{}=a", i));
    CHECK(parameter(sections, "name").count() == 50000);
    // Fifty thousand starts of encoded words that never end.
    String words;
    for (uint32_t i = 0; i < 50000; ++i)
        words.append("=?a?q?x");
    CHECK(text(words) == words);
}

TEST_CASE("parameters encode as tokens, quoted strings or in sections with their charset, and read back the same") {
    auto roundTrip = [](PrStringView value) {
        PrTextBuffer out = {};
        prTextBufferAppend(&out, "attachment");
        prMimeHeaderEncodeParameter("filename", value, &out);
        String encoded = take(&out);
        CHECK(isFoldedWithin(encoded.view(), 78));
        return parameter(encoded.view(), "filename");
    };
    PrTextBuffer out = {};
    prMimeHeaderEncodeParameter("charset", "utf-8", &out);
    CHECK(take(&out) == ";\r\n charset=utf-8");
    CHECK(roundTrip("report.pdf") == "report.pdf");
    CHECK(roundTrip("my \"best\" file.pdf") == "my \"best\" file.pdf");
    CHECK(roundTrip("caf\xC3\xA9.pdf") == "caf\xC3\xA9.pdf");
    String longName;
    for (uint32_t i = 0; i < 30; ++i)
        longName.append("\xE2\x82\xAC-");
    CHECK(roundTrip(longName.view()) == longName.view());
}

TEST_CASE("addresses show by their names, or in full, where a name that repeats the address is no name") {
    auto shown = [](PrStringView value, PrMimeAddressShow show) {
        PrTextBuffer out = {};
        prMimeHeaderAppendShown(value, show, &out);
        return take(&out);
    };
    PrStringView value = "Ann <ann@example.com>, 'bob@example.com' <bob@example.com>, carol@example.com";
    CHECK(shown(value, PrMimeAddressShow_Name) == "Ann, 'bob@example.com', carol@example.com");
    CHECK(shown(value, PrMimeAddressShow_Full) == "Ann <ann@example.com>, bob@example.com, carol@example.com");
    CHECK(shown(PrStringView{}, PrMimeAddressShow_Full).isEmpty());
    CHECK(shown("=?utf-8?Q?=C3=89mile?= <ez@example.com>", PrMimeAddressShow_Name) == "\xC3\x89mile");
    CHECK(shown("\"Bob@Example.com\" <bob@example.com>, \"other@example.com\" <bob@example.com>",
        PrMimeAddressShow_Full) == "bob@example.com, other@example.com <bob@example.com>");
    PrTextBuffer first = {};
    CHECK(prMimeHeaderFirstAddress(value, &first));
    CHECK(take(&first) == "ann@example.com");
    CHECK_FALSE(prMimeHeaderFirstAddress("undisclosed-recipients:;", &first));
    CHECK(prMimeAddressDomain("ann@Mail.Example.com") == "Mail.Example.com");
    CHECK(prMimeAddressDomain("nobody").isEmpty());
}

TEST_CASE("authentication results read their server, and each method's result, reason and properties") {
    PrMimeAuthResults* results = prMimeAuthResultsCreate(
        "MX.Example.net 1; dkim/1=pass (good signature) header.d=example.com header.s=\"key 1\";\r\n"
            " DMARC=Pass reason=\"policy; ok\" header.From=example.com; spf=fail smtp.mailfrom=a@b.example; =broken");
    CHECK(prMimeAuthResultsServer(results) == "mx.example.net");
    REQUIRE(prMimeAuthResultsCount(results) == 3);
    const PrMimeAuthResult* items = prMimeAuthResultsItems(results);
    CHECK(items[0].method == "dkim");
    CHECK(items[0].result == "pass");
    CHECK(items[0].reason.isNull());
    CHECK(prMimeAuthResultProperty(&items[0], "header", "s") == "key 1");
    CHECK(items[1].method == "dmarc");
    CHECK(items[1].result == "pass");
    CHECK(items[1].reason == "policy; ok");
    CHECK(prMimeAuthResultProperty(&items[1], "HEADER", "from") == "example.com");
    CHECK(prMimeAuthResultProperty(&items[1], "header", "d").isNull());
    CHECK(prMimeAuthResultProperty(&items[2], "smtp", "mailfrom") == "a@b.example");
    prMimeAuthResultsDestroy(results);

    results = prMimeAuthResultsCreate("mx.example.net; none");
    CHECK(prMimeAuthResultsServer(results) == "mx.example.net");
    CHECK(prMimeAuthResultsCount(results) == 0);
    prMimeAuthResultsDestroy(results);
}
