#include "pr/function.h"
#include "pr/imap.h"
#include "pr/net_null.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

using namespace pr;

// A client connected to a server that the test scripts, recording what the client sent and what it reported, one line
// each. A test may also inspect each response as it arrives.
struct Fixture {
    PrNet* net = nullptr;
    PrNetStream* server = nullptr;
    PrImapClient* client = nullptr;
    String sent;
    String log;
    Function<void(const PrImapResponse&)> inspect;
    bool destroyOnClose = false;

    Fixture() {
        net = prNetNullCreate(manualClock());
        PrNetStream* clientEnd = nullptr;
        prNetNullCreatePair(net, onServer, this, nullptr, &server, &clientEnd);
        PrImapClientDesc desc = {.net = net, .stream = clientEnd, .event = onEvent, .context = this};
        client = prImapClientCreate(&desc);
        prNetNullRun(net);
    }

    ~Fixture() {
        prImapClientDestroy(client);
        prNetStreamDestroy(server);
        prNetNullRun(net);
        prNetDestroy(net);
    }

    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    // Sends `text` from the server, and runs the loop.
    void serve(PrStringView text) {
        prNetStreamWrite(server, prStringBytes(text));
        prNetNullRun(net);
    }

    // Returns what the client sent since the last call.
    String take() {
        prNetNullRun(net);
        String text = sent;
        sent.clear();
        return text;
    }

    String takeLog() {
        String text = log;
        log.clear();
        return text;
    }

    static void onServer(void* PR_NULLABLE context, PrNetStream* stream, PrNetStreamEvent event) {
        Fixture* fixture = static_cast<Fixture*>(context);
        if (event != PrNetStreamEvent_Readable)
            return;
        uint8_t buffer[256];
        for (size_t size; (size = prNetStreamRead(stream, buffer, sizeof(buffer))) != 0;)
            fixture->sent.append(PrStringView(reinterpret_cast<const char*>(buffer), size));
    }

    static void onEvent(void* PR_NULLABLE context, PrImapClient* client, const PrImapEvent* event) {
        Fixture* fixture = static_cast<Fixture*>(context);
        if (event->kind == PrImapEventKind_Response) {
            const PrImapResponse& response = *event->response;
            fixture->log.append(format("* {}\n", response.name));
            if (fixture->inspect)
                fixture->inspect(response);
        } else if (event->kind == PrImapEventKind_Completed) {
            constexpr PrStringView kStatuses[] = {"OK", "NO", "BAD", "PREAUTH", "BYE"};
            fixture->log.append(format("{} {} [{}] {}\n", event->command, kStatuses[event->result.status],
                event->result.code.name, event->result.text));
        } else {
            fixture->log.append(format("closed {}\n", uint32_t(event->error)));
            if (fixture->destroyOnClose) {
                prImapClientDestroy(client);
                fixture->client = nullptr;
            }
        }
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an IMAP client reads the greeting and its capabilities, and tags and pipelines its commands") {
    Fixture fixture;
    fixture.serve("* OK [CAPABILITY IMAP4rev2 IDLE LITERAL+ SASL-IR] mox ready\r\n");
    CHECK(fixture.takeLog() == "* OK\n");
    CHECK(prImapClientHasCapability(fixture.client, "idle"));
    CHECK(!prImapClientHasCapability(fixture.client, "MOVE"));

    prImapClientBegin(fixture.client, "CAPABILITY");
    uint32_t first = prImapClientSend(fixture.client);
    prImapClientBegin(fixture.client, "NOOP");
    uint32_t second = prImapClientSend(fixture.client);
    CHECK(fixture.take() == "A1 CAPABILITY\r\nA2 NOOP\r\n");
    CHECK(first == 1);
    CHECK(second == 2);
    fixture.serve("* CAPABILITY IMAP4rev2 MOVE\r\nA1 OK done\r\nA2 OK [ALERT] nothing\r\n");
    CHECK(fixture.takeLog() == "* CAPABILITY\n1 OK [] done\n2 OK [ALERT] nothing\n");
    CHECK(prImapClientHasCapability(fixture.client, "MOVE"));
    CHECK(!prImapClientHasCapability(fixture.client, "IDLE"));
}

TEST_CASE("an IMAP client writes strings quoted, and as literals that wait for the server without LITERAL+") {
    Fixture fixture;
    fixture.serve("* OK [CAPABILITY IMAP4rev1] ready\r\n");
    prImapClientBegin(fixture.client, "SELECT");
    prImapClientString(fixture.client, "Inbox \"quoted\"");
    prImapClientListBegin(fixture.client);
    prImapClientAtom(fixture.client, "CONDSTORE");
    prImapClientListEnd(fixture.client);
    prImapClientSend(fixture.client);
    CHECK(fixture.take() == "A1 SELECT \"Inbox \\\"quoted\\\"\" (CONDSTORE)\r\n");

    prImapClientBegin(fixture.client, "APPEND");
    prImapClientString(fixture.client, "Drafts");
    prImapClientString(fixture.client, "line one\r\nline two\r\n");
    prImapClientSend(fixture.client);
    prImapClientBegin(fixture.client, "NOOP");
    prImapClientSend(fixture.client);
    CHECK(fixture.take() == "A2 APPEND \"Drafts\" {20}\r\n");
    fixture.serve("+ Ready for literal data\r\n");
    CHECK(fixture.take() == "line one\r\nline two\r\n\r\nA3 NOOP\r\n");

    // A server may refuse a literal instead of asking for it, and the commands behind it go then.
    prImapClientBegin(fixture.client, "APPEND");
    prImapClientString(fixture.client, "Drafts");
    prImapClientString(fixture.client, "too\r\nlarge\r\n");
    prImapClientSend(fixture.client);
    prImapClientBegin(fixture.client, "NOOP");
    prImapClientSend(fixture.client);
    CHECK(fixture.take() == "A4 APPEND \"Drafts\" {12}\r\n");
    fixture.serve("A4 NO [TOOBIG] too large\r\n");
    CHECK(fixture.take() == "A5 NOOP\r\n");
}

TEST_CASE("an IMAP client quotes non-ASCII strings only once the connection takes UTF-8") {
    Fixture f;
    f.serve("* OK [CAPABILITY IMAP4rev1 IMAP4rev2 LITERAL+ UTF8=ACCEPT] ready\r\n");
    auto select = [&](PrStringView name) {
        prImapClientBegin(f.client, "SELECT");
        prImapClientString(f.client, name);
        prImapClientSend(f.client);
        return f.take();
    };
    CHECK(select("Caf\xc3\xa9") == "A1 SELECT {5+}\r\nCaf\xc3\xa9\r\n");
    f.serve("* ENABLED UTF8=ACCEPT\r\n");
    CHECK(select("Caf\xc3\xa9") == "A2 SELECT \"Caf\xc3\xa9\"\r\n");

    // A server of IMAP4rev2 alone takes UTF-8 at once.
    Fixture rev2;
    rev2.serve("* OK [CAPABILITY IMAP4rev2] ready\r\n");
    prImapClientBegin(rev2.client, "SELECT");
    prImapClientString(rev2.client, "Caf\xc3\xa9");
    prImapClientSend(rev2.client);
    CHECK(rev2.take() == "A1 SELECT \"Caf\xc3\xa9\"\r\n");
}

TEST_CASE("an IMAP client sends short literals at once where the server speaks IMAP4rev2, which includes LITERAL-") {
    Fixture fixture;
    fixture.serve("* OK [CAPABILITY IMAP4rev2] ready\r\n");
    prImapClientBegin(fixture.client, "APPEND");
    prImapClientString(fixture.client, "Drafts");
    prImapClientString(fixture.client, "a\r\nb");
    prImapClientSend(fixture.client);
    CHECK(fixture.take() == "A1 APPEND \"Drafts\" {4+}\r\na\r\nb\r\n");
    // A literal past 4096 bytes waits for the server.
    String large;
    while (large.count() <= 4096)
        large.append("line\r\n");
    prImapClientBegin(fixture.client, "APPEND");
    prImapClientString(fixture.client, "Drafts");
    prImapClientString(fixture.client, large.view());
    prImapClientSend(fixture.client);
    CHECK(fixture.take() == format("A2 APPEND \"Drafts\" {{{}}}\r\n", large.count()));
    // A server of both revisions speaks IMAP4rev2 once the client enables it.
    Fixture both;
    both.serve("* OK [CAPABILITY IMAP4rev1 IMAP4rev2] ready\r\n");
    both.serve("* ENABLED IMAP4rev2\r\n");
    prImapClientBegin(both.client, "APPEND");
    prImapClientString(both.client, "Drafts");
    prImapClientString(both.client, "a\r\nb");
    prImapClientSend(both.client);
    CHECK(both.take() == "A1 APPEND \"Drafts\" {4+}\r\na\r\nb\r\n");
}

TEST_CASE("an IMAP client sends literals at once where the server takes LITERAL+") {
    Fixture fixture;
    fixture.serve("* OK [CAPABILITY IMAP4rev2 LITERAL+] ready\r\n");
    prImapClientBegin(fixture.client, "APPEND");
    prImapClientString(fixture.client, "Drafts");
    prImapClientString(fixture.client, "a\r\nb");
    prImapClientSend(fixture.client);
    CHECK(fixture.take() == "A1 APPEND \"Drafts\" {4+}\r\na\r\nb\r\n");
}

TEST_CASE("an IMAP client reads mailboxes, statuses, searches, and the state of a selected mailbox") {
    Fixture fixture;
    fixture.serve("* OK ready\r\n");
    String seen;
    fixture.inspect = [&](const PrImapResponse& response) {
        if (response.kind == PrImapResponseKind_List) {
            seen.append(format("list {} '{}' {}", response.mailbox.name,
                response.mailbox.delimiter != 0 ? PrStringView(&response.mailbox.delimiter, 1) : PrStringView("none"),
                response.mailbox.attributeCount));
            for (uint32_t i = 0; i < response.mailbox.attributeCount; ++i)
                seen.append(format(" {}", response.mailbox.attributes[i]));
            seen.append('\n');
        } else if (response.kind == PrImapResponseKind_MailboxStatus) {
            const PrImapMailboxStatus& status = response.mailboxStatus;
            seen.append(format("status {} {} {} {} {}\n", status.mailbox, status.messages, status.unseen,
                status.uidValidity, status.highestModseq));
        } else if (response.kind == PrImapResponseKind_Flags) {
            seen.append(format("flags {}\n", response.atomCount));
        } else if (response.kind == PrImapResponseKind_Exists || response.kind == PrImapResponseKind_Expunge) {
            seen.append(format("{} {}\n", response.name, response.number));
        } else if (response.kind == PrImapResponseKind_Vanished) {
            seen.append(format("vanished {} {}\n", response.vanished.earlier, response.vanished.uids));
        } else if (response.kind == PrImapResponseKind_Search) {
            const PrImapSearch& search = response.search;
            seen.append(format("search '{}' {} {} {}\n", search.tag, search.uid, search.all, search.modseq));
        } else if (response.kind == PrImapResponseKind_Status) {
            seen.append(format("code {} {}\n", response.status.code.name, response.status.code.number));
        }
    };
    fixture.serve("* LIST (\\HasNoChildren \\Sent) \"/\" \"Sent Items\"\r\n"
        "* LIST () \"/\" {9}\r\nCaf\xC3\xA9/Bar\r\n"
        "* LIST (\\Noselect) NIL Flat\r\n"
        // A mailbox named NIL is a mailbox of that name, which a server need not quote (RFC 9051 section 4.5).
        "* LIST () \"/\" Nil\r\n"
        "* STATUS NIL (MESSAGES 1)\r\n"
        "* STATUS \"Sent Items\" (MESSAGES 12 UNSEEN 3 UIDVALIDITY 1700 HIGHESTMODSEQ 99)\r\n"
        "* FLAGS (\\Answered \\Flagged \\Deleted \\Seen \\Draft)\r\n"
        "* 172 EXISTS\r\n"
        "* OK [UIDVALIDITY 3857529045] UIDs valid\r\n"
        "* 22 EXPUNGE\r\n"
        "* VANISHED (EARLIER) 300:310,405\r\n"
        "* VANISHED 7\r\n"
        "* ESEARCH (TAG \"A5\") UID ALL 1:3,7\r\n"
        "* SEARCH 2 84 882\r\n"
        "* SEARCH 5 (MODSEQ 917162500)\r\n"
        "* SEARCH\r\n"
        "* 4294967296 EXISTS\r\n");
    CHECK(seen == "list Sent Items '/' 2 \\HasNoChildren \\Sent\n"
        "list Caf\xC3\xA9/Bar '/' 0\n"
        "list Flat 'none' 1 \\Noselect\n"
        "list Nil '/' 0\n"
        "status NIL 1 0 0 0\n"
        "status Sent Items 12 3 1700 99\n"
        "flags 5\n"
        "EXISTS 172\n"
        "code UIDVALIDITY 3857529045\n"
        "EXPUNGE 22\n"
        "vanished true 300:310,405\n"
        "vanished false 7\n"
        "search 'A5' true 1:3,7 0\n"
        "search '' false 2,84,882 0\n"
        "search '' false 5 917162500\n"
        "search '' false  0\n");
    // A message number past 32 bits names no message, so it reports no EXISTS.
}

TEST_CASE("an IMAP client closes a connection whose response parses to more values than it takes") {
    Fixture fixture;
    fixture.serve("* OK ready\r\n");
    fixture.takeLog();
    // A response of tiny values, short as text, that would take many times its size in memory.
    String flags = "* FLAGS (";
    for (uint32_t i = 0; i < (1u << 20) + 1; ++i)
        flags.append("a ");
    flags.append(")\r\n");
    fixture.serve(flags);
    CHECK(fixture.takeLog() == format("closed {}\n", uint32_t(PrNetError_Protocol)));
}

TEST_CASE("an IMAP client reads a FETCH's flags, envelope, body structure, sections and preview") {
    Fixture fixture;
    fixture.serve("* OK ready\r\n");
    String seen;
    fixture.inspect = [&](const PrImapResponse& response) {
        REQUIRE(response.kind == PrImapResponseKind_Fetch);
        const PrImapFetch& fetch = response.fetch;
        seen.append(format("seq {} uid {} size {} modseq {} flags", fetch.sequence, fetch.uid, fetch.size,
            fetch.modseq));
        for (uint32_t i = 0; i < fetch.flagCount; ++i)
            seen.append(format(" {}", fetch.flags[i]));
        seen.append(format("\ndate {}-{}-{} {}\n", fetch.internalDate.year, fetch.internalDate.month,
            fetch.internalDate.day, fetch.internalDate.offset));
        const PrImapEnvelope& envelope = fetch.envelope;
        seen.append(format("subject {}\nid {}\n", envelope.subject, envelope.messageId));
        for (uint32_t i = 0; i < envelope.fromCount; ++i)
            seen.append(format("from {} <{}>\n", envelope.from[i].name, envelope.from[i].address));
        for (uint32_t i = 0; i < envelope.toCount; ++i)
            seen.append(format("to {} <{}> [{}]\n", envelope.to[i].name, envelope.to[i].address, envelope.to[i].group));
        for (uint32_t i = 0; i < fetch.partCount; ++i) {
            const PrImapBodyPart& part = fetch.parts[i];
            seen.append(format("part '{}' {} {} {} {} {} parent {} end {}\n", part.section, part.type, part.charset,
                part.filename, part.contentId, part.size, int32_t(part.parent), part.end));
        }
        for (uint32_t i = 0; i < fetch.sectionCount; ++i) {
            const PrImapSection& section = fetch.sections[i];
            seen.append(format("section '{}' {} {} {}\n", section.section, section.binary, section.origin,
                section.bytes.isNull() ? PrStringView("NIL") : section.bytes));
        }
        seen.append(format("preview {}\n", fetch.preview));
        if ((fetch.items & PrImapFetchItem_GmailMessageId) != 0)
            seen.append(format("gmail {}\n", fetch.gmailMessageId));
    };
    fixture.serve("* 12 FETCH (UID 4827 FLAGS (\\Seen $Forwarded) INTERNALDATE \"17-Jul-1996 02:44:25 -0700\" "
        "RFC822.SIZE 4286 MODSEQ (624140003) ENVELOPE (\"Wed, 17 Jul 1996 02:23:25 -0700 (PDT)\" \"=?utf-8?Q?Caf=C3=A9?= plans\" "
        "((\"Terry Gray\" NIL \"gray\" \"cac.washington.edu\")) NIL NIL "
        "((NIL NIL \"imap\" \"cac.washington.edu\")(NIL NIL \"team\" NIL)(\"Ann\" NIL \"ann\" \"example.com\")(NIL NIL NIL NIL)) "
        "NIL NIL NIL \"<B27397-0100000@cac.washington.edu>\") "
        "BODYSTRUCTURE ((\"TEXT\" \"PLAIN\" (\"CHARSET\" \"utf-8\") NIL NIL \"QUOTED-PRINTABLE\" 3028 92 NIL NIL NIL)"
        "(\"IMAGE\" \"PNG\" (\"NAME\" \"logo.png\") \"<logo@x>\" NIL \"BASE64\" 4000 NIL (\"inline\" NIL) NIL)"
        "(\"MESSAGE\" \"RFC822\" NIL NIL NIL \"7BIT\" 500 "
        "(NIL \"inner\" NIL NIL NIL NIL NIL NIL NIL NIL) (\"TEXT\" \"PLAIN\" NIL NIL NIL \"7BIT\" 20 1) 10 NIL "
        "(\"attachment\" (\"FILENAME*\" \"utf-8''%E2%82%AC.eml\")) NIL) \"MIXED\" (\"BOUNDARY\" \"b\") NIL NIL) "
        "BODY[HEADER] {14}\r\nSubject: x\r\n\r\n BODY[1]<0> \"part\" BINARY[2] NIL PREVIEW \"Hello caf\xC3\xA9\" X-GM-MSGID 1278455344230334865)\r\n");
    CHECK(seen == "seq 12 uid 4827 size 4286 modseq 624140003 flags \\Seen $Forwarded\n"
        "date 1996-7-17 -25200\n"
        "subject Caf\xC3\xA9 plans\n"
        "id <B27397-0100000@cac.washington.edu>\n"
        "from Terry Gray <gray@cac.washington.edu>\n"
        "to  <imap@cac.washington.edu> []\n"
        "to Ann <ann@example.com> [team]\n"
        "part '' multipart/mixed    0 parent -1 end 5\n"
        "part '1' text/plain utf-8   3028 parent 0 end 2\n"
        "part '2' image/png  logo.png logo@x 4000 parent 0 end 3\n"
        "part '3' message/rfc822  \xE2\x82\xAC.eml  500 parent 0 end 5\n"
        "part '3.1' text/plain    20 parent 3 end 5\n"
        "section 'HEADER' false 0 Subject: x\r\n\r\n\n"
        "section '1' false 0 part\n"
        "section '2' true 0 NIL\n"
        "preview Hello caf\xC3\xA9\n"
        "gmail 1278455344230334865\n");
}

TEST_CASE("an IMAP client authenticates by SCRAM-SHA-256 with an initial response, and verifies the server") {
    Fixture fixture;
    fixture.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=SCRAM-SHA-256] ready\r\n");
    PrSaslClientDesc desc = {
        .mechanism = PrSaslMechanism_ScramSha256,
        .username = "user",
        .password = "pencil",
        .authorization = "",
        .nonce = "rOprNGfwEbeRWgbNEkqO",
    };
    PrSaslClient* sasl = prSaslClientCreate(&desc);
    fixture.takeLog();
    prImapClientAuthenticate(fixture.client, sasl, PrSaslMechanism_ScramSha256);
    // base64 of "n,,n=user,r=rOprNGfwEbeRWgbNEkqO"
    CHECK(fixture.take() == "A1 AUTHENTICATE SCRAM-SHA-256 biwsbj11c2VyLHI9ck9wck5HZndFYmVSV2diTkVrcU8=\r\n");
    // base64 of RFC 7677's server-first message.
    fixture.serve("+ cj1yT3ByTkdmd0ViZVJXZ2JORWtxTyVodllEcFdVYTJSYVRDQWZ1eEZJbGopaE5sRiRrMCxzPVcyMlphSjBTTlk3c29Fc1VFamI2Z1E9PSxpPTQwOTY=\r\n");
    CHECK(fixture.take() == "Yz1iaXdzLHI9ck9wck5HZndFYmVSV2diTkVrcU8laHZZRHBXVWEyUmFUQ0FmdXhGSWxqKWhObEYkazAscD1kSHpiWmFwV0lrNGpVaE4rVXRlOXl0YWc5empmTUhnc3FtbWl6N0FuZFZRPQ==\r\n");
    fixture.serve("+ dj02cnJpVFJCaTIzV3BSUi93dHVwK21NaFVaVW4vZEI1bkxUSlJzamw5NUc0PQ==\r\n");
    CHECK(fixture.take() == "\r\n");
    fixture.serve("A1 OK [CAPABILITY IMAP4rev2 IDLE] authenticated\r\n");
    CHECK(fixture.takeLog() == "1 OK [CAPABILITY] authenticated\n");
    CHECK(prImapClientHasCapability(fixture.client, "IDLE"));
    prSaslClientDestroy(sasl);
}

TEST_CASE("an IMAP client signs in by LOGIN, with a password that needs a literal") {
    Fixture f;
    f.serve("* OK [CAPABILITY IMAP4rev1] ready\r\n");
    f.takeLog();
    CHECK(prImapClientLogin(f.client, "user", "pass\"word\r\n") == 1);
    CHECK(f.take() == "A1 LOGIN \"user\" {11}\r\n");
    f.serve("+ go ahead\r\n");
    CHECK(f.take() == "pass\"word\r\n\r\n");
    f.serve("A1 OK signed in\r\n");
    CHECK(f.takeLog() == "1 OK [] signed in\n");
}

TEST_CASE("an IMAP client holds the commands after a running AUTHENTICATE or IDLE until it completes") {
    Fixture f;
    f.serve("* OK [CAPABILITY IMAP4rev2 AUTH=PLAIN IDLE] ready\r\n");
    PrSaslClientDesc desc = {.mechanism = PrSaslMechanism_Plain, .username = "user", .password = "secret"};
    PrSaslClient* sasl = prSaslClientCreate(&desc);
    prImapClientAuthenticate(f.client, sasl, PrSaslMechanism_Plain);
    prImapClientBegin(f.client, "SELECT");
    prImapClientString(f.client, "INBOX");
    prImapClientSend(f.client);
    CHECK(f.take() == "A1 AUTHENTICATE PLAIN\r\n");
    f.serve("+ \r\n");
    CHECK(f.take() == "AHVzZXIAc2VjcmV0\r\n");
    f.serve("A1 OK signed in\r\n");
    CHECK(f.take() == "A2 SELECT \"INBOX\"\r\n");
    f.serve("A2 OK selected\r\n");
    prSaslClientDestroy(sasl);

    // Only DONE may follow IDLE (RFC 2177).
    prImapClientIdle(f.client);
    prImapClientBegin(f.client, "NOOP");
    prImapClientSend(f.client);
    CHECK(f.take() == "A3 IDLE\r\n");
    f.serve("+ idling\r\n");
    prImapClientIdleDone(f.client);
    CHECK(f.take() == "DONE\r\n");
    f.serve("A3 OK done\r\n");
    CHECK(f.take() == "A4 NOOP\r\n");
}

TEST_CASE("an IMAP client's AUTHENTICATE commands each answer with their own exchange, whatever waits behind them") {
    Fixture f;
    f.serve("* OK [CAPABILITY IMAP4rev2 AUTH=PLAIN] ready\r\n");
    PrSaslClientDesc first = {.mechanism = PrSaslMechanism_Plain, .username = "user", .password = "secret"};
    PrSaslClientDesc second = {.mechanism = PrSaslMechanism_Plain, .username = "other", .password = "word"};
    PrSaslClient* firstSasl = prSaslClientCreate(&first);
    PrSaslClient* secondSasl = prSaslClientCreate(&second);
    prImapClientAuthenticate(f.client, firstSasl, PrSaslMechanism_Plain);
    prImapClientAuthenticate(f.client, secondSasl, PrSaslMechanism_Plain);
    CHECK(f.take() == "A1 AUTHENTICATE PLAIN\r\n");
    f.serve("+ \r\n");
    // base64 of "\0user\0secret"
    CHECK(f.take() == "AHVzZXIAc2VjcmV0\r\n");
    f.serve("A1 NO wrong\r\n");
    CHECK(f.take() == "A2 AUTHENTICATE PLAIN\r\n");
    f.serve("+ \r\n");
    // base64 of "\0other\0word"
    CHECK(f.take() == "AG90aGVyAHdvcmQ=\r\n");
    f.serve("A2 OK signed in\r\n");
    prSaslClientDestroy(firstSasl);
    prSaslClientDestroy(secondSasl);
}

TEST_CASE("an IMAP client reports NO where the server's OK came without its proof") {
    Fixture fixture;
    fixture.serve("* OK [CAPABILITY IMAP4rev2] ready\r\n");
    PrSaslClientDesc desc = {
        .mechanism = PrSaslMechanism_ScramSha256,
        .username = "user",
        .password = "pencil",
        .authorization = "",
        .nonce = "rOprNGfwEbeRWgbNEkqO",
    };
    PrSaslClient* sasl = prSaslClientCreate(&desc);
    fixture.takeLog();
    prImapClientAuthenticate(fixture.client, sasl, PrSaslMechanism_ScramSha256);
    CHECK(fixture.take() == "A1 AUTHENTICATE SCRAM-SHA-256\r\n");
    fixture.serve("+ \r\n");
    CHECK(fixture.take() == "biwsbj11c2VyLHI9ck9wck5HZndFYmVSV2diTkVrcU8=\r\n");
    fixture.serve("A1 OK done\r\n");
    CHECK(prStringStartsWith(fixture.takeLog().view(), "1 NO [AUTHENTICATIONFAILED]"));
    prSaslClientDestroy(sasl);
}

TEST_CASE("an IMAP client reads a status whose text ends as a literal's size would, as the line it is") {
    Fixture fixture;
    fixture.serve("* OK ready\r\n");
    fixture.takeLog();
    prImapClientBegin(fixture.client, "SELECT");
    prImapClientString(fixture.client, "x{3}");
    prImapClientSend(fixture.client);
    fixture.take();
    fixture.serve("A1 NO [NONEXISTENT] No mailbox: x{3}\r\n* 2 EXISTS\r\n");
    CHECK(fixture.takeLog() == "1 NO [NONEXISTENT] No mailbox: x{3}\n* EXISTS\n");
}

TEST_CASE("an IMAP client closes once its server stays silent past the timeout while it waits for an answer") {
    // Silent before the greeting.
    {
        Fixture fixture;
        prNetNullAdvance(fixture.net, 59000);
        CHECK(fixture.takeLog() == "");
        prNetNullAdvance(fixture.net, 2000);
        CHECK(fixture.takeLog() == format("closed {}\n", uint32_t(PrNetError_TimedOut)));
    }
    Fixture fixture;
    fixture.serve("* OK [CAPABILITY IMAP4rev1 IDLE] ready\r\n");
    // With nothing in flight, the client waits on nothing.
    prNetNullAdvance(fixture.net, 600000);
    CHECK(fixture.takeLog() == "* OK\n");
    prImapClientBegin(fixture.client, "FETCH");
    prImapClientAtom(fixture.client, "1:*");
    prImapClientSend(fixture.client);
    CHECK(fixture.take() == "A1 FETCH 1:*\r\n");
    // Each part of the answer starts the wait again.
    for (int i = 0; i < 3; ++i) {
        prNetNullAdvance(fixture.net, 40000);
        fixture.serve("* 1 EXISTS\r\n");
    }
    fixture.serve("A1 OK done\r\n");
    CHECK(fixture.takeLog() == "* EXISTS\n* EXISTS\n* EXISTS\n1 OK [] done\n");
    // The server may stay silent through an IDLE, until the client ends it.
    prImapClientIdle(fixture.client);
    fixture.serve("+ idling\r\n");
    prNetNullAdvance(fixture.net, 600000);
    CHECK(fixture.takeLog() == "");
    prImapClientIdleDone(fixture.client);
    CHECK(fixture.take() == "A2 IDLE\r\nDONE\r\n");
    prNetNullAdvance(fixture.net, 61000);
    CHECK(fixture.takeLog() == format("closed {}\n", uint32_t(PrNetError_TimedOut)));
}

TEST_CASE("an IMAP client idles until it is done, and reports the changes meanwhile") {
    Fixture fixture;
    fixture.serve("* OK ready\r\n");
    fixture.takeLog();
    prImapClientIdle(fixture.client);
    prImapClientIdleDone(fixture.client);
    CHECK(fixture.take() == "A1 IDLE\r\n");
    fixture.serve("+ idling\r\n* 4 EXISTS\r\n");
    CHECK(fixture.take() == "DONE\r\n");
    // Asking again while the server has yet to answer DONE sends nothing more.
    prImapClientIdleDone(fixture.client);
    fixture.serve("* 5 EXISTS\r\n");
    prImapClientIdleDone(fixture.client);
    CHECK(fixture.take() == "");
    fixture.serve("A1 OK IDLE terminated\r\n");
    CHECK(fixture.takeLog() == "* EXISTS\n* EXISTS\n1 OK [] IDLE terminated\n");
    prImapClientIdleDone(fixture.client);
    CHECK(fixture.take() == "");
}

TEST_CASE("an IMAP client ends each IDLE in turn, even one ended before its continuation, with another queued") {
    Fixture fixture;
    fixture.serve("* OK ready\r\n");
    fixture.takeLog();
    // The first IDLE is ended before its continuation arrives, as when the owner switches folders at once, and another
    // command and another IDLE queue behind it.
    prImapClientIdle(fixture.client);
    CHECK(fixture.take() == "A1 IDLE\r\n");
    prImapClientIdleDone(fixture.client);
    prImapClientBegin(fixture.client, "SELECT");
    prImapClientString(fixture.client, "Archive");
    prImapClientSend(fixture.client);
    prImapClientIdle(fixture.client);
    fixture.serve("+ idling\r\n");
    CHECK(fixture.take() == "DONE\r\n");
    fixture.serve("A1 OK IDLE terminated\r\n");
    CHECK(fixture.take() == "A2 SELECT \"Archive\"\r\nA3 IDLE\r\n");
    fixture.serve("A2 OK selected\r\n+ idling\r\n");
    // A done ends the IDLE that is running, the only one not ended.
    prImapClientIdleDone(fixture.client);
    CHECK(fixture.take() == "DONE\r\n");
    fixture.serve("A3 OK IDLE terminated\r\n");
    CHECK(fixture.takeLog() == "1 OK [] IDLE terminated\n2 OK [] selected\n3 OK [] IDLE terminated\n");
}

TEST_CASE("an IMAP client reports the connection's end, after BYE or not, and what does not parse") {
    {
        Fixture fixture;
        fixture.serve("* OK ready\r\n* BYE logging out\r\n");
        prNetStreamDestroy(fixture.server);
        fixture.server = nullptr;
        prNetNullRun(fixture.net);
        CHECK(fixture.takeLog() == "* OK\n* BYE\nclosed 0\n");
    }
    {
        Fixture fixture;
        fixture.destroyOnClose = true;
        fixture.serve("* OK ready\r\n");
        prNetStreamDestroy(fixture.server);
        fixture.server = nullptr;
        prNetNullRun(fixture.net);
        CHECK(fixture.takeLog() == "* OK\nclosed 5\n");
        CHECK(fixture.client == nullptr);
    }
    {
        Fixture fixture;
        fixture.serve("* 3 FETCH (UID\r\n");
        CHECK(fixture.takeLog() == format("closed {}\n", uint32_t(PrNetError_Protocol)));
    }
    {
        // A response nests lists only so deep.
        Fixture fixture;
        fixture.serve("* OK ready\r\n");
        String deep = "* 3 FETCH ";
        for (uint32_t i = 0; i < 1000000; ++i)
            deep.append('(');
        deep.append("\r\n");
        fixture.serve(deep);
        CHECK(fixture.takeLog() == format("* OK\nclosed {}\n", uint32_t(PrNetError_Protocol)));
    }
    {
        // A response holds only so much, and a literal that would make it larger closes the connection at once.
        Fixture fixture;
        fixture.serve("* OK ready\r\n* 3 FETCH (BODY[] {999999999}\r\nabc");
        CHECK(fixture.takeLog() == format("* OK\nclosed {}\n", uint32_t(PrNetError_Protocol)));
    }
    {
        // A response's text outside its literals holds less still, since its values take more room once parsed.
        Fixture fixture;
        fixture.serve("* OK ready\r\n");
        String values = "* SEARCH";
        while (values.count() < (17u << 20))
            values.append(" 1");
        fixture.serve(values);
        CHECK(fixture.takeLog() == format("* OK\nclosed {}\n", uint32_t(PrNetError_Protocol)));
    }
    {
        // A line that arrives a few bytes at a time is framed once it ends.
        Fixture fixture;
        fixture.serve("* OK ready\r\n");
        String line = "* SEARCH";
        for (uint32_t i = 0; i < 100; ++i)
            line.append(" 7");
        for (size_t at = 0; at < line.count(); at += 7)
            fixture.serve(prStringSlice(line.view(), at, line.count() - at < 7 ? line.count() - at : 7));
        fixture.serve("\r\n");
        CHECK(fixture.takeLog() == "* OK\n* SEARCH\n");
    }
}

TEST_CASE("an IMAP client reads a keyword with a bracket, which only a section's name opens") {
    Fixture fixture;
    fixture.serve("* OK ready\r\n");
    String seen;
    fixture.inspect = [&](const PrImapResponse& response) {
        REQUIRE(response.kind == PrImapResponseKind_Flags);
        for (uint32_t i = 0; i < response.atomCount; ++i)
            seen.append(format("{};", response.atoms[i]));
    };
    fixture.serve("* FLAGS (\\Seen a[b c)\r\n");
    CHECK(seen == "\\Seen;a[b;c;");
}

TEST_CASE("an IMAP log leaves out what signs in, until the server answers other than to continue") {
    PrImapRedaction redaction{};
    auto logged = [&](PrStringView line) {
        PrTextBuffer out = {};
        prImapRedactClientLine(&redaction, line, &out);
        String text(prTextBufferView(&out));
        prTextBufferReset(&out);
        return text;
    };
    CHECK(logged("A1 CAPABILITY") == "A1 CAPABILITY");
    CHECK(logged("A2 AUTHENTICATE PLAIN AHVzZXIAc2VjcmV0") == "A2 AUTHENTICATE PLAIN <sign-in left out>");
    prImapRedactServerLine(&redaction, "A2 OK signed in");
    CHECK(logged("A3 LIST \"\" \"*\"") == "A3 LIST \"\" \"*\"");
    // A multi-step sign-in redacts each answer to the server's challenges.
    CHECK(logged("A4 AUTHENTICATE SCRAM-SHA-256") == "A4 AUTHENTICATE SCRAM-SHA-256");
    prImapRedactServerLine(&redaction, "+ cj1meWtvK3...");
    CHECK(logged("Yz1iaXdz...") == "<sign-in left out>");
    // Untagged responses, and the completion of another command, do not end it.
    prImapRedactServerLine(&redaction, "* 3 EXISTS");
    prImapRedactServerLine(&redaction, "A3 OK done");
    prImapRedactServerLine(&redaction, "+ dj1ybXF6...");
    CHECK(logged("c2VjcmV0") == "<sign-in left out>");
    prImapRedactServerLine(&redaction, "A4 NO refused");
    CHECK(logged("A5 LOGIN user secret") == "A5 LOGIN <sign-in left out>");
    prImapRedactServerLine(&redaction, "A5 OK");
    CHECK(logged("A6 LOGOUT") == "A6 LOGOUT");
}

TEST_CASE("an IMAP log takes no line of a literal for a command, nor a command for a literal that never came") {
    PrImapRedaction redaction{};
    auto logged = [&](PrStringView line) {
        PrTextBuffer out = {};
        prImapRedactClientLine(&redaction, line, &out);
        String text(prTextBufferView(&out));
        prTextBufferReset(&out);
        return text;
    };
    // A message appended in a non-synchronizing literal, whose line looks like a sign-in.
    CHECK(logged("A1 APPEND Drafts {27+}\r\n") == "A1 APPEND Drafts {27+}");
    CHECK(logged("Subject: x\r\n") == "Subject: x");
    CHECK(logged("foo LOGIN bar\r\n") == "foo LOGIN bar");
    CHECK(logged("\r\n") == "");
    CHECK(logged("A2 NOOP\r\n") == "A2 NOOP");
    // A synchronizing literal goes once the server asks for it, and continues its command after it.
    CHECK(logged("A3 APPEND Drafts {15}\r\n") == "A3 APPEND Drafts {15}");
    prImapRedactServerLine(&redaction, "+ go ahead");
    CHECK(logged("x LOGIN y\r\n") == "x LOGIN y");
    CHECK(logged("abcd more\r\n") == "abcd more");
    CHECK(logged("A9 LOGIN user secret\r\n") == "A9 LOGIN <sign-in left out>");
    prImapRedactServerLine(&redaction, "A9 OK");
    prImapRedactServerLine(&redaction, "A3 OK appended");
    // One that the server refuses never comes, so the next line is a command.
    CHECK(logged("A4 APPEND Drafts {15}\r\n") == "A4 APPEND Drafts {15}");
    prImapRedactServerLine(&redaction, "A4 NO too large");
    CHECK(logged("A5 LOGIN user secret\r\n") == "A5 LOGIN <sign-in left out>");
    prImapRedactServerLine(&redaction, "A5 OK");
    // A sign-in with its password in a literal leaves the literal out too.
    CHECK(logged("A6 LOGIN {4}\r\n") == "A6 LOGIN <sign-in left out>");
    prImapRedactServerLine(&redaction, "+ ok");
    CHECK(logged("user {6}\r\n") == "<sign-in left out>");
    prImapRedactServerLine(&redaction, "+ ok");
    CHECK(logged("secret\r\n") == "<sign-in left out>");
    prImapRedactServerLine(&redaction, "A6 OK");
    CHECK(logged("A7 LOGOUT\r\n") == "A7 LOGOUT");
}
