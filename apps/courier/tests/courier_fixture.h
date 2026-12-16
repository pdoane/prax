// What Courier's unit tests (test_courier.cpp) and its stress test (stress_courier.cpp) share: a fake IMAP and SMTP
// server, a Courier window over the null network with its kit, and the messages and steps that they play.

#pragma once

#include "pr/app_backend.h"
#include "pr/array.h"
#include "pr/command.h"
#include "pr/credential_backend.h"
#include "pr/css.h"
#include "pr/dom.h"
#include "pr/fetch_intercept.h"
#include "pr/file.h"
#include "pr/html.h"
#include "pr/image_svg.h"
#include "pr/image_texture_source.h"
#include "pr/imap_response.h"
#include "pr/integer.h"
#include "pr/mail_provider.h"
#include "pr/mail_session.h"
#include "pr/mail_store.h"
#include "pr/net_null.h"
#include "pr/sort.h"
#include "pr/storage_memory.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/task_select.h"
#include "pr/text_edit.h"
#include "pr/text_editor.h"
#include "pr/text_font.h"
#include "pr/thread.h"
#include "pr/time.h"
#include "pr/ui.h"

#include "apps/courier/account.h"
#include "apps/courier/compose.h"
#include "apps/courier/courier.h"
#include "apps/courier/drafts.h"
#include "apps/courier/format.h"
#include "apps/courier/host.h"
#include "apps/courier/message_list.h"
#include "apps/courier/problems.h"
#include "apps/courier/reader.h"
#include "apps/courier/settings.h"
#include "apps/courier/sidebar.h"
#include "apps/courier/trace.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/harness_textures.h"
#include "tools/harness/kit_fixture.h"
#include "tools/harness/simulated_disk.h"

#include "tools/harness/test.h"

PR_ASSUME_NONNULL_BEGIN

namespace courier {

using namespace harness;

// Returns `text` without surrounding quotes, if it has them.
inline PrStringView unquoted(PrStringView text) {
    if (text.size >= 2 && text.data[0] == '"' && text.data[text.size - 1] == '"')
        return PrStringView{text.data + 1, text.size - 2};
    return text;
}

// A message on the test server.
struct Served {
    String folder;
    uint32_t uid = 0;
    String flags;               // as FLAGS writes them, such as "\\Seen"
    String fromName;
    String fromAddress;
    String subject;
    uint32_t day = 1;           // the day in December 2026
    String bytes;
};

// A folder on the test server, with its LIST attributes.
struct ServedFolder {
    String name;
    String attributes;
};

// A simulated IMAP server on the null network. It answers the engine's commands from its folders and messages, and
// records each command without its tag.
struct Server {
    PrNet* net = nullptr;
    PrNetStream* stream = nullptr;
    bool greets = true;
    Array<ServedFolder> folders;
    Array<Served> messages;
    Array<String> commands;
    String input;
    String selected;
    String appending;           // the APPEND whose literal is being read: its tag, folder and flags
    size_t literal = 0;
    bool dropsLiteral = false;  // the literal being read is of a refused APPEND, which the client sent all the same
    uint32_t nextUid = 100;
    uint32_t uidValidity = 1;   // the numbering of every folder's UIDs
    String refuses;             // a prefix of commands to reject, as unsupported
    uint32_t received = 0;      // the lines received, on every connection
    uint32_t faultAt = 0;       // the line at which a fault comes, or zero
    bool faultCuts = false;     // the fault closes the connection as the line arrives, rather than refusing it
    bool cutting = false;       // the connection is to close (Window::run)
    bool faulted = false;

    void write(PrStringView text) {
        prNetStreamWrite(stream, prStringBytes(text));
    }

    // The messages of `folder`, in sequence number order.
    Array<uint32_t> inFolder(PrStringView folder) const {
        Array<uint32_t> found;
        for (uint32_t i = 0; i < messages.count(); ++i) {
            if (messages[i].folder == folder)
                found.push(i);
        }
        sortItems(found.span(), [&](uint32_t a, uint32_t b) { return messages[a].uid < messages[b].uid; });
        return found;
    }

    uint32_t sequenceOf(uint32_t uid) const {
        Array<uint32_t> open = inFolder(selected);
        for (uint32_t i = 0; i < open.count(); ++i) {
            if (messages[open[i]].uid == uid)
                return i + 1;
        }
        return 0;
    }

    Served* PR_NULLABLE find(uint32_t uid) {
        for (Served& message : messages) {
            if (message.folder == selected && message.uid == uid)
                return &message;
        }
        return nullptr;
    }

    String summaryOf(const Served& message) const {
        PrStringView address = message.fromAddress;
        size_t at = prStringFindByte(address, '@');
        // The envelope's Message-ID, from the message's own field, as a server gives it.
        String messageId("NIL");
        PrStringView bytes = message.bytes.view();
        size_t field = prStringFind(bytes, "\r\nMessage-ID: ");
        if (field != bytes.size) {
            PrStringView rest = prStringFrom(bytes, field + 14);
            messageId = format("\"{}\"", prStringHead(rest, prStringFind(rest, "\r\n")));
        }
        return format("* {} FETCH (UID {} FLAGS ({}) INTERNALDATE \"0{}-Dec-2026 09:00:00 +0000\" RFC822.SIZE {} "
            "ENVELOPE (\"{} Dec 2026 09:00:00 +0000\" \"{}\" ((\"{}\" NIL \"{}\" \"{}\")) NIL NIL "
            "((\"User\" NIL \"user\" \"example.com\")) NIL NIL NIL "
            "{}))\r\n", sequenceOf(message.uid), message.uid, message.flags, message.day, message.bytes.count(),
            message.day, message.subject, message.fromName, prStringHead(address, at), prStringFrom(address, at + 1),
            messageId);
    }

    // Answers one command, given its `tag` and `command` text.
    void answer(PrStringView tag, PrStringView command) {
        commands.push(String(command));
        auto argument = [&](size_t skip) { return prStringFrom(command, skip); };
        if (!refuses.isEmpty() && prStringStartsWith(command, refuses)) {
            write(format("{} BAD Parse Error\r\n", tag));
        } else if (prStringStartsWith(command, "AUTHENTICATE")) {
            write(format("{} OK [CAPABILITY IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS] signed in\r\n", tag));
        } else if (prStringStartsWith(command, "ENABLE")) {
            write(format("* ENABLED IMAP4rev2\r\n{} OK\r\n", tag));
        } else if (prStringStartsWith(command, "LIST")) {
            for (const ServedFolder& folder : folders) {
                uint32_t unseen = 0;
                Array<uint32_t> held = inFolder(folder.name);
                for (uint32_t i : held)
                    unseen += prStringFind(messages[i].flags, "\\Seen") == messages[i].flags.count() ? 1 : 0;
                write(format("* LIST ({}) \"/\" \"{}\"\r\n* STATUS \"{}\" (MESSAGES {} UNSEEN {})\r\n",
                    folder.attributes, folder.name, folder.name, held.count(), unseen));
            }
            write(format("{} OK listed\r\n", tag));
        } else if (prStringStartsWith(command, "SELECT")) {
            selected = unquoted(argument(7));
            write(format("* {} EXISTS\r\n* OK [UIDVALIDITY {}] ok\r\n{} OK selected\r\n", inFolder(selected).count(),
                uidValidity, tag));
        } else if (prStringStartsWith(command, "FETCH ")) {
            // By sequence number: each message's UID and flags, or its summary.
            PrStringView set = prStringHead(argument(6), prStringFindByte(argument(6), ' '));
            bool summaries = prStringFind(command, "ENVELOPE") != command.size;
            Array<uint32_t> open = inFolder(selected);
            for (uint32_t sequence = 1; sequence <= open.count(); ++sequence) {
                PrStringView rest = set;
                uint32_t first = 0, last = 0;
                bool wanted = false;
                while (prImapSetNext(&rest, &first, &last))
                    wanted = wanted || (sequence >= first && sequence <= last);
                if (!wanted)
                    continue;
                const Served& message = messages[open[sequence - 1]];
                if (summaries)
                    write(summaryOf(message));
                else
                    write(format("* {} FETCH (UID {} FLAGS ({}))\r\n", sequence, message.uid, message.flags));
            }
            write(format("{} OK\r\n", tag));
        } else if (prStringStartsWith(command, "UID FETCH") && prStringEndsWith(command, "BODY.PEEK[]")) {
            PrStringView rest = prStringHead(argument(10), prStringFindByte(argument(10), ' '));
            uint32_t first = 0, last = 0;
            while (prImapSetNext(&rest, &first, &last)) {
                for (uint32_t uid = first; uid <= last; ++uid) {
                    if (const Served* message = find(uid)) {
                        write(format("* {} FETCH (UID {} BODY[] {{{}}}\r\n{})\r\n", sequenceOf(message->uid), uid,
                            message->bytes.count(), message->bytes));
                    }
                }
            }
            write(format("{} OK\r\n", tag));
        } else if (prStringStartsWith(command, "UID FETCH")) {
            PrStringView set = prStringHead(argument(10), prStringFindByte(argument(10), ' '));
            for (uint32_t i : inFolder(selected)) {
                PrStringView rest = set;
                uint32_t first = 0, last = 0;
                while (prImapSetNext(&rest, &first, &last)) {
                    if (messages[i].uid >= first && messages[i].uid <= last)
                        write(summaryOf(messages[i]));
                }
            }
            write(format("{} OK\r\n", tag));
        } else if (prStringStartsWith(command, "UID STORE")) {
            // Each message of the set is marked read or unread, which the server reports unless asked to be silent.
            PrStringView rest = argument(10);
            PrStringView set = prStringHead(rest, prStringFindByte(rest, ' '));
            bool silent = prStringContains(rest, ".SILENT");
            uint32_t first = 0, last = 0;
            while (prImapSetNext(&set, &first, &last)) {
                for (uint32_t uid = first; uid <= last; ++uid) {
                    Served* message = find(uid);
                    if (message == nullptr)
                        continue;
                    message->flags = prStringContains(rest, "+FLAGS") ? "\\Seen" : "";
                    if (!silent)
                        write(format("* {} FETCH (UID {} FLAGS ({}))\r\n", sequenceOf(uid), uid, message->flags));
                }
            }
            write(format("{} OK\r\n", tag));
        } else if (prStringStartsWith(command, "UID MOVE")) {
            // Each message of the set goes to the folder, and leaves the open one.
            PrStringView rest = argument(9);
            PrStringView set = prStringHead(rest, prStringFindByte(rest, ' '));
            String to(unquoted(prStringFrom(rest, set.size + 1)));
            uint32_t first = 0, last = 0;
            while (prImapSetNext(&set, &first, &last)) {
                for (uint32_t uid = first; uid <= last; ++uid) {
                    uint32_t sequence = sequenceOf(uid);
                    if (Served* message = find(uid)) {
                        message->folder = to;
                        message->uid = nextUid++;
                        write(format("* {} EXPUNGE\r\n", sequence));
                    }
                }
            }
            write(format("{} OK moved\r\n", tag));
        } else if (prStringStartsWith(command, "UID SEARCH HEADER \"Message-ID\" ")) {
            // The messages of the open folder whose Message-ID field is the one asked for, marked deleted or not.
            PrStringView id = unquoted(argument(31));
            String found;
            for (uint32_t index : inFolder(selected)) {
                if (prStringContains(messages[index].bytes.view(), format("\r\nMessage-ID: {}\r\n", id)))
                    found.append(format(" {}", messages[index].uid));
            }
            write(format("* SEARCH{}\r\n{} OK searched\r\n", found, tag));
        } else if (prStringStartsWith(command, "UID EXPUNGE")) {
            // One message, as the tests remove.
            uint64_t uid = 0;
            PrStringView number = argument(12);
            prU64Parse(number.data, number.size, &uid, 10);
            uint32_t sequence = sequenceOf(uint32_t(uid));
            for (uint32_t i = 0; i < messages.count() && sequence != 0; ++i) {
                if (messages[i].folder == selected && messages[i].uid == uid) {
                    messages.erase(i);
                    write(format("* {} EXPUNGE\r\n", sequence));
                    break;
                }
            }
            write(format("{} OK\r\n", tag));
        } else {
            write(format("{} OK\r\n", tag));
        }
    }

    // Reads the received bytes: each line is a command, and an APPEND's literal follows its line, once the server asks
    // for it, or at once for a literal that does not wait ({N+}, RFC 7888).
    void read() {
        for (;;) {
            if (literal != 0) {
                if (input.count() < literal + 2)
                    return;
                if (!dropsLiteral) {
                    Served message;
                    message.folder = appending;
                    message.uid = nextUid++;
                    message.bytes = prStringHead(input.view(), literal);
                    messages.push(static_cast<Served&&>(message));
                }
                input = String(prStringFrom(input.view(), literal + 2));
                literal = 0;
                dropsLiteral = false;
                continue;
            }
            size_t end = prStringFind(input.view(), "\r\n");
            if (end == input.count())
                return;
            String line = prStringHead(input.view(), end);
            input = String(prStringFrom(input.view(), end + 2));
            PrStringView tag = prStringHead(line.view(), prStringFindByte(line.view(), ' '));
            PrStringView command = prStringFrom(line.view(), tag.size + 1);
            // The fault, at a tagged command: the connection closes before the server reads it, or it is refused, as a
            // busy server refuses for now. An APPEND refused so sends no literal.
            if (++received == faultAt && tag != "DONE") {
                faulted = true;
                if (faultCuts) {
                    cutting = true;
                    input.clear();
                    return;
                }
                commands.push(String(command));
                write(format("{} NO [UNAVAILABLE] refused for now\r\n", tag));
                continue;
            }
            bool append = prStringStartsWith(command, "APPEND") && prStringEndsWith(command, "}");
            bool waits = !prStringEndsWith(command, "+}");
            uint64_t size = 0;
            if (append) {
                size_t open = prStringFindLastByte(command, '{');
                prU64Parse(command.data + open + 1, command.size - open - (waits ? 2 : 3), &size, 10);
            }
            if (append && !refuses.isEmpty() && prStringStartsWith(command, refuses)) {
                // Refused before its literal, which the client then does not send, unless it does not wait.
                commands.push(String(command));
                if (!waits) {
                    literal = size_t(size);
                    dropsLiteral = true;
                }
                write(format("{} NO [TRYCREATE] no such folder\r\n", tag));
                continue;
            }
            if (append) {
                commands.push(String(command));
                literal = size_t(size);
                PrStringView folder = prStringFrom(command, 7);
                appending = unquoted(prStringHead(folder, prStringFindByte(folder, ' ')));
                if (waits)
                    write("+ go ahead\r\n");
                write(format("{} OK appended\r\n", tag));
                continue;
            }
            answer(tag, command);
        }
    }

    static void onEvent(void* PR_NULLABLE context, PrNetStream* stream, PrNetStreamEvent event) {
        Server* server = static_cast<Server*>(context);
        if (event != PrNetStreamEvent_Readable)
            return;
        uint8_t buffer[512];
        for (size_t size; (size = prNetStreamRead(stream, buffer, sizeof(buffer))) != 0;)
            server->input.append(PrStringView(reinterpret_cast<const char*>(buffer), size));
        server->read();
    }
};

// Removes the directory entry `entry` from the directory whose path `context` is, as prFileDirectoryEachEntry calls it.
inline void removeEntry(void* PR_NULLABLE context, const PrFileDirectoryEntry* entry) {
    prFileRemove(systemFiles(), format("{}/{}", *static_cast<const String*>(context), entry->name));
}

// Returns the name of the secret of the profile's account `id`, or the empty string if it has none.
inline String credentialOf(const Courier& c, PrMailAccountId id) {
    const Account* account = findAccount(c.profile, id);
    return account != nullptr ? account->credential : String();
}

// A message of plain text whose subject is encoded.
constexpr PrStringView kMessage = "From: Ann <ann@example.com>\r\n"
    "To: user@example.com\r\n"
    "Subject: =?utf-8?Q?Caf=C3=A9?=\r\n"
    "Date: Tue, 1 Dec 2026 10:00:00 +0000\r\n"
    "Content-Type: text/plain; charset=utf-8\r\n"
    "\r\n"
    "Hello there.\r\n";

// A credential store that the test reads, in place of the platform's, which Courier uses once attached.
struct SecretStore {
    Map<String, String> secrets;
    bool refuses = false;           // refuses to keep secrets, as a locked store or a user who denies access does
    bool holds = false;             // refuses to remove secrets

    void attach(Courier& c) {
        c.keepSecret = [this](PrStringView credential, PrStringView secret) {
            if (refuses)
                return false;
            secrets.set(credential, String(secret));
            return true;
        };
        c.forgetSecret = [this](PrStringView credential) {
            if (holds)
                return false;
            secrets.erase(credential);
            return true;
        };
    }

    // Returns the secret under `credential`, or the empty string if there is none.
    String at(PrStringView credential) const {
        const String* found = secrets.get(credential);
        return found != nullptr ? *found : String();
    }
};

// A message to send that a store holds for an account (a Submit handoff), as the tests read it.
struct Queued {
    String messageId;
    bool held;
    String reason;
    String bytes;
};

// Courier's interface in its own kit, over a store that a session syncs with the test server, and that it sends from to
// an SMTP server that the test plays.
struct Window {
    KitFixture f;
    Courier c;
    PrTextFont* font = nullptr;
    PrNet* net = prNetNullCreate(manualClock());
    Server server;
    PrMailStore* store = nullptr;
    PrMailSession* PR_NULLABLE session = nullptr;
    PrNetStream* PR_NULLABLE smtp = nullptr;    // the SMTP server's end of the session's latest SMTP connection
    uint32_t smtpConnections = 0;               // the session's SMTP connections made
    String smtpReceived;                        // what the sender wrote to the SMTP server

    // Opens store `name`, emptied unless `kept` is set, or the store at /store on `disk` if it is not null.
    explicit Window(const char* name, bool kept = false, SimulatedDisk* PR_NULLABLE disk = nullptr) {
        if (disk != nullptr) {
            REQUIRE(prMailStoreOpen(disk, "/store", nullptr, &store) == PrStatus_Ok);
        } else {
            String directory = format("{}/{}", PR_COURIER_TEST_DIR, name);
            if (!kept)
                prFileDirectoryEachEntry(systemFiles(), directory, removeEntry, &directory);
            REQUIRE(prMailStoreOpen(systemFiles(), directory, nullptr, &store) == PrStatus_Ok);
        }
        server.net = net;
        c.kit = f.kit;
        c.ui = f.ui;
        c.clock = &f.clock;
        c.store = store;
        PrFontFamily sans{.generic = PrFontGeneric_SansSerif};
        PrTextFontDesc desc{.set = f.fonts, .families = &sans, .familyCount = 1, .style = prFontStyleDefault()};
        font = prTextFontCreate(&desc);
        c.bodyFont = font;
        openCourier(c);
        // The profile, kept in memory, with its only account, which takes the same id as the kept store's.
        c.profile = Profile{.name = "test"};
        PrMailAccountId account = addAccount(Account{
            .name = "User",
            .address = "user@example.com",
            .username = "user",
            .imapHost = "imap.example.com",
            .imapPort = 993,
            .smtpHost = "smtp.example.com",
            .smtpPort = 465,
        });
        showAccount(c, account);
        f.build = [this](PrLayoutNode root) { buildCourier(c, root, PrVec2{1000, 700}); };
    }

    ~Window() {
        prMailSessionDestroy(session);
        prNetStreamDestroy(smtp);
        prNetStreamDestroy(server.stream);
        prNetNullRun(net);
        closeCourier(c);
        prTextFontRelease(font);
        prNetDestroy(net);
        prMailStoreClose(store);
    }

    PrMailAccountId sessionAccount = 0;     // the account of the session that connect started

    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    // Has the session send, whose SMTP server the test plays (serveSmtp): a session sends from the start, so this
    // starts one if there is none.
    void startSender() {
        if (session == nullptr)
            connect();
        prNetNullRun(net);
    }

    // Writes `text` to the sender from the SMTP server, runs the loop, and returns what the sender wrote back.
    String serveSmtp(PrStringView text) {
        prNetNullRun(net);
        REQUIRE(smtp != nullptr);
        smtpReceived.clear();
        prNetStreamWrite(smtp, prStringBytes(text));
        prNetNullRun(net);
        return smtpReceived;
    }

    // Plays the SMTP server through signing the sender in, up to its MAIL FROM, which the store records as being sent.
    void signInSmtp() {
        serveSmtp("220 ready\r\n");
        serveSmtp("250-smtp.example.com\r\n250 AUTH PLAIN\r\n");
        CHECK(serveSmtp("235 ok\r\n") == "MAIL FROM:<user@example.com>\r\n");
    }

    // Returns `account`'s handoffs of `kind`, by default its messages to send.
    Array<Queued> queued(PrMailAccountId account, PrMailHandoffKind kind = PrMailHandoffKind_Submit) {
        PrMailView* view = prMailStoreView(store);
        Array<PrMailHandoff> handoffs(prMailViewHandoffs(view, account, nullptr, 0));
        prMailViewHandoffs(view, account, handoffs.data(), handoffs.count());
        Array<Queued> found;
        for (const PrMailHandoff& handoff : handoffs) {
            if (handoff.kind != kind)
                continue;
            found.push(Queued{
                .messageId = String(handoff.messageId),
                .held = handoff.held,
                .reason = String(handoff.reason),
                .bytes = prStringFromBytes(handoff.bytes),
            });
        }
        prMailViewRelease(view);
        return found;
    }

    // Adds `account` to the profile, as the user would in Settings, and returns its id.
    PrMailAccountId addAccount(Account account) {
        account.id = c.profile.nextAccount++;
        account.credential = newCredential(c.profile, account.id);
        c.profile.accounts.push(account);
        readStore(c);
        return account.id;
    }

    // Starts the session of the shown account, which connects to the server and to the SMTP server, and runs until both
    // are idle. Its events are that account's, whichever is shown when they come.
    void connect() {
        sessionAccount = c.account;
        const Account* record = findAccount(c.profile, c.account);
        REQUIRE(record != nullptr);
        PrMailSessionDesc desc{
            .net = net,
            .store = store,
            .account = record->mailAccount(),
            .connect = [](void* PR_NULLABLE context, PrMailSessionServer which, PrStringView, uint16_t,
                PrTlsPrelude prelude) -> PrNetStream* PR_NULLABLE {
                    if (prelude.release != nullptr)
                        prelude.release(prelude.context);
                    Window* w = static_cast<Window*>(context);
                    PrNetStream* client = nullptr;
                    if (which == PrMailSessionServer_Imap) {
                        prNetNullCreatePair(w->net, Server::onEvent, &w->server, nullptr, &w->server.stream, &client);
                        if (w->server.greets)
                            w->server.write("* OK [CAPABILITY IMAP4rev2 AUTH=PLAIN SASL-IR] ready\r\n");
                        return client;
                    }
                    ++w->smtpConnections;
                    prNetStreamDestroy(w->smtp);
                    prNetNullCreatePair(w->net, Window::onSmtp, &w->smtpReceived, nullptr, &w->smtp, &client);
                    return client;
                },
            .connectContext = this,
            .signIn = PrMailSignIn_Password,
            .secret = "secret",
            .event = [](void* PR_NULLABLE context, const PrMailEvent* event) {
                Window* w = static_cast<Window*>(context);
                MailNotice notice = mailNoticeOf(*event);
                notice.account = w->sessionAccount;
                applyMailEvent(w->c, notice);
            },
            .eventContext = this,
        };
        session = prMailSessionCreate(&desc);
        setAccountSession(c, c.account, session);
        run();
    }

    // Collects what the session writes to the SMTP server.
    static void onSmtp(void* PR_NULLABLE received, PrNetStream* stream, PrNetStreamEvent event) {
        if (event != PrNetStreamEvent_Readable)
            return;
        uint8_t buffer[512];
        for (size_t size; (size = prNetStreamRead(stream, buffer, sizeof(buffer))) != 0;)
            static_cast<String*>(received)->append(PrStringView(reinterpret_cast<const char*>(buffer), size));
    }

    // Runs the network and the interface until neither has more work, closing the connection that a fault cuts.
    void run() {
        for (uint32_t i = 0; i < 16; ++i) {
            prNetNullRun(net);
            if (server.cutting) {
                server.cutting = false;
                prNetStreamDestroy(server.stream);
                server.stream = nullptr;
                prNetNullRun(net);
            }
            settle();
        }
    }

    void settle() {
        f.frame();
        for (uint32_t i = 0; i < 8 && afterLayout(c); ++i)
            f.frame();
    }

    void addFolder(PrStringView name, PrStringView attributes = "\\HasNoChildren") {
        server.folders.push(ServedFolder{String(name), String(attributes)});
    }

    void addMessage(PrStringView folder, uint32_t uid, PrStringView subject, uint32_t day, PrStringView bytes,
            PrStringView flags = "") {
        Served message;
        message.folder = folder;
        message.uid = uid;
        message.flags = flags;
        message.fromName = "Ann";
        message.fromAddress = "ann@example.com";
        message.subject = subject;
        message.day = day;
        message.bytes = bytes;
        server.messages.push(static_cast<Served&&>(message));
    }

    bool commanded(PrStringView command) const {
        for (const String& received : server.commands) {
            if (received == command)
                return true;
        }
        return false;
    }

    // Returns the subject of the message at list row `index` in the open folder.
    String subjectAt(uint32_t index) {
        PrMailSummary message;
        return messageAt(c, index, &message) ? String(message.subject) : String("<none>");
    }

    bool seenAt(uint32_t index) {
        PrMailSummary message;
        return messageAt(c, index, &message) && (shownFlags(c, message.uid, message.flags) & PrMailFlag_Seen) != 0;
    }
};

// A message of a text part and an attachment, with a Reply-To, recipients and Cc to reply to, and a reference.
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

// Lets a session's check pass: it connects again if it is offline, as its delay does, and checks its connection
// otherwise.
inline void ownerPass(Window& w) {
    prNetNullAdvance(w.net, kPrMailSessionCheckMilliseconds);
    w.run();
}

// Writes a message to send, whose Message-ID is `id`, from `account` to `store`.
inline void putSubmission(PrMailStore* store, PrMailAccountId account, PrStringView id) {
    PrStringView recipient = "bo@example.com";
    String bytes = format("Message-ID: <{}>\r\nSubject: hi\r\n\r\nhi\r\n", id);
    PrMailHandoffDesc desc{
        .account = account,
        .kind = PrMailHandoffKind_Submit,
        .bytes = prStringBytes(bytes.view()),
        .from = "user@example.com",
        .recipients = &recipient,
        .recipientCount = 1,
    };
    REQUIRE(prMailStoreHandoff(store, &desc));
}

// Returns the number of drafts that the store of `w` holds as handoffs, of every account.
inline uint32_t autosavesOf(Window& w) {
    PrMailView* view = prMailStoreView(w.store);
    Array<PrMailHandoff> handoffs(prMailViewHandoffs(view, 0, nullptr, 0));
    prMailViewHandoffs(view, 0, handoffs.data(), handoffs.count());
    uint32_t count = 0;
    for (const PrMailHandoff& handoff : handoffs)
        count += handoff.kind == PrMailHandoffKind_Draft ? 1 : 0;
    prMailViewRelease(view);
    return count;
}

// Returns the number of messages in the server's Drafts.
inline uint32_t inDrafts(Window& w) {
    uint32_t count = 0;
    for (const Served& message : w.server.messages)
        count += message.folder == "Drafts" ? 1 : 0;
    return count;
}

// Runs the engine, which saves the drafts that it was asked to, and returns whether a message in the server's Drafts
// holds `text`.
inline bool draftHolds(Window& w, PrStringView text) {
    w.run();
    for (const Served& message : w.server.messages) {
        if (message.folder == "Drafts" && prStringContains(message.bytes.view(), text))
            return true;
    }
    return false;
}

// Plays a user writing a draft, which autosaves, and sending it, which the store takes, or else writing on and closing,
// while the disk fails at its write `at`, and returns the writes that the store made. A draft that the store takes to
// send closes with all of its text; one that it cannot take stays open. Courier closes only once the draft's last text
// is in Drafts; until then it keeps the text, and says why it asks. Once the disk works again, the close saves it.
inline uint64_t playDraftFaulted(uint64_t at) {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, at);
    Window w("draft-faulted", false, &disk);
    w.addFolder("INBOX");
    w.addFolder("Drafts", "\\HasNoChildren \\Drafts");
    w.connect();
    uint64_t start = disk.operations;
    disk.failAfter = at;
    auto type = [&](PrStringView text) {
        PrTextEditChange typed{.start = 0, .end = 0, .text = text};
        return prTextEditBufferApply(prTextEditorDocumentBuffer(w.c.draftText), &typed, 1, PrTextEditOrigin_Local);
    };
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    REQUIRE(w.c.composing);
    w.c.draft.to = "ann@example.com";
    REQUIRE(type("First. "));
    saveDraft(w.c, ProblemSource_Background);
    REQUIRE(type("Second. "));
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.send") == PrStatus_Ok);
    w.settle();
    if (!w.c.composing) {
        // The store took the message durably, with all of its text, whatever write failed after: it outlasts a power
        // loss now, as the next process to open the store finds.
        uint64_t operations = disk.operations - start;
        SimulatedDisk lost = disk;
        for (SimulatedFile& file : lost.files) {
            file.exclusive = 0;
            file.shared = 0;
        }
        lost.failAfter = 0;
        lost.failed = false;
        simulatedDiskLosePower(&lost);
        PrMailStore* store = nullptr;
        REQUIRE(prMailStoreOpen(&lost, "/store", nullptr, &store) == PrStatus_Ok);
        PrMailView* view = prMailStoreView(store);
        PrMailHandoff send{};
        REQUIRE(prMailViewHandoffs(view, w.c.account, &send, 1) == 1);
        CHECK(send.kind == PrMailHandoffKind_Submit);
        CHECK(prStringContains(prStringFromBytes(send.bytes), "Second. First."));
        prMailViewRelease(view);
        prMailStoreClose(store);
        CHECK(closeRequested(w.c));
        return operations;
    }
    CHECK(disk.failed);
    CHECK(w.c.composeStatus == "the message could not be saved to send: the store could not be written");
    REQUIRE(type("Third. "));
    bool closed = closeRequested(w.c);
    uint64_t operations = disk.operations - start;
    if (at != 0)
        CHECK(disk.failed);
    if (closed) {
        CHECK(draftHolds(w, "Third. Second. First."));
    } else {
        // The user is asked, told why, and the draft keeps its text.
        CHECK(disk.failed);
        CHECK(w.c.composing);
        CHECK(!w.c.closingWhy.isEmpty());
        CHECK(!w.c.problems.isEmpty());
        CHECK(prStringContains(prTextEditBufferText(prTextEditorDocumentBuffer(w.c.draftText)), "Third. Second. First."));
        disk.failed = false;
        disk.failAfter = 0;
        CHECK(closeRequested(w.c));
        CHECK(draftHolds(w, "Third. Second. First."));
    }
    return operations;
}

} // namespace courier

PR_ASSUME_NONNULL_END
