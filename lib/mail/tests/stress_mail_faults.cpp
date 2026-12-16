// lib/mail's stress test of its engine's faults (./dev.sh stress mail): a mail engine keeps the store's invariants
// through every fault: a connection cut before, during or after any command that the server receives, a write of the
// store that fails, a power loss at any write, another client's change to INBOX that the server reports with any
// command, as RFC 9051 lets it, and the server's refusal of any command that reads or changes mail. Whatever the fault,
// an edit of messages that the user asked reaches the server, or fails and leaves them as they were; a draft's earlier
// copies go only once its save is made; an error that may pass removes nothing from the store; and once the engine has
// synchronized again, the store holds what the server does. A fake IMAP server keeps an account's folders and answers
// whatever the engine sends, so that a run that a fault breaks goes on to its end. Each scenario runs once without a
// fault, which counts its commands and writes, and then once with each fault.

#include "pr/array.h"
#include "pr/count_of.h"
#include "pr/mail_session.h"
#include "pr/mail_store.h"
#include "pr/net_null.h"
#include "pr/storage.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "mail/src/mail_engine.h"
#include "mail/src/mail_record.h"
#include "mail/src/mail_store.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/simulated_disk.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

constexpr PrMailAccountId kAccount = 1;

// Returns the flags of `flags` that the server and the store keep alike. A message that a change leaves marked deleted
// is marked so on the server alone.
PrMailFlags keptFlags(PrMailFlags flags) {
    return flags & (PrMailFlag_Seen | PrMailFlag_Answered | PrMailFlag_Flagged | PrMailFlag_Draft);
}

// Returns the bytes of a message whose Message-ID is `id`, without angle brackets.
String messageBytes(PrStringView id, PrStringView subject) {
    return format("Message-ID: <{}>\r\nDate: Tue, 01 Dec 2026 09:00:00 +0000\r\nFrom: Ann <ann@example.com>\r\n"
        "To: Bob <bob@example.com>\r\nSubject: {}\r\n\r\nThe body of {}.\r\n", id, subject, subject);
}

// Writes a handoff of `kind` of the message `bytes` to the account's handoffs in `store`.
void putHandoff(PrMailStore* store, PrMailHandoffKind kind, PrStringView bytes) {
    PrMailHandoffDesc desc{.account = kAccount, .kind = kind, .bytes = prStringBytes(bytes)};
    REQUIRE(prMailStoreHandoff(store, &desc));
}

// Returns `id` without the angle brackets around it.
PrStringView bareId(PrStringView id) {
    if (id.size >= 2 && id.data[0] == '<' && id.data[id.size - 1] == '>')
        return prStringSlice(id, 1, id.size - 2);
    return id;
}

// A server's flag names, in the order of PrMailFlags.
constexpr PrStringView kFlagNames[] = {"\\Seen", "\\Answered", "\\Flagged", "\\Deleted", "\\Draft"};

String flagsText(PrMailFlags flags) {
    String text;
    for (uint32_t i = 0; i < uint32_t(countOf(kFlagNames)); ++i) {
        if ((flags & (1u << i)) == 0)
            continue;
        if (!text.isEmpty())
            text.append(' ');
        text.append(kFlagNames[i]);
    }
    return text;
}

PrMailFlags flagOf(PrStringView name) {
    for (uint32_t i = 0; i < uint32_t(countOf(kFlagNames)); ++i) {
        if (name == kFlagNames[i])
            return 1u << i;
    }
    return 0;
}

// Quotes `text` as an IMAP quoted string.
String quoted(PrStringView text) {
    String out = "\"";
    for (char c : text) {
        if (c == '"' || c == '\\')
            out.append('\\');
        out.append(c);
    }
    out.append('"');
    return out;
}

// A command's tokens.
enum : uint8_t {
    TokenKind_Atom,
    TokenKind_String,               // a quoted string, unescaped, or a literal
    TokenKind_Open,
    TokenKind_Close,
};
typedef uint8_t TokenKind;

struct Token {
    TokenKind kind;
    String text;
};

bool isAtomEnd(char c) {
    return c == ' ' || c == '(' || c == ')' || c == '\r' || c == '\n';
}

// Splits the command `text`, with its literals, into tokens. Returns false if it does not parse.
bool tokenize(PrStringView text, Array<Token>& out) {
    size_t i = 0;
    while (i < text.size) {
        char c = text.data[i];
        if (c == ' ' || c == '\r' || c == '\n') {
            ++i;
        } else if (c == '(' || c == ')') {
            out.push(Token{c == '(' ? TokenKind_Open : TokenKind_Close, String()});
            ++i;
        } else if (c == '"') {
            String value;
            for (++i; i < text.size && text.data[i] != '"'; ++i) {
                if (text.data[i] == '\\' && i + 1 < text.size)
                    ++i;
                value.append(text.data[i]);
            }
            if (i == text.size)
                return false;
            ++i;
            out.push(Token{TokenKind_String, value});
        } else if (c == '{') {
            size_t size = 0;
            for (++i; i < text.size && text.data[i] >= '0' && text.data[i] <= '9'; ++i)
                size = size * 10 + size_t(text.data[i] - '0');
            if (i < text.size && text.data[i] == '+')
                ++i;
            if (i + 3 > text.size || text.data[i] != '}' || text.data[i + 1] != '\r' || text.data[i + 2] != '\n')
                return false;
            i += 3;
            if (i + size > text.size)
                return false;
            out.push(Token{TokenKind_String, String(prStringSlice(text, i, size))});
            i += size;
        } else {
            size_t start = i;
            while (i < text.size && !isAtomEnd(text.data[i]))
                ++i;
            out.push(Token{TokenKind_Atom, String(prStringSlice(text, start, i - start))});
        }
    }
    return true;
}

// Returns the number of a set's member `text`, which is `star` for "*".
uint32_t setNumber(PrStringView text, uint32_t star) {
    if (text == "*")
        return star;
    uint32_t number = 0;
    for (char c : text)
        number = number * 10 + uint32_t(c - '0');
    return number;
}

// Returns true if the sequence set `set`, in which "*" is `star`, holds `value`. A range holds the numbers between its
// ends, in either order (RFC 9051 section 9, seq-range).
bool inSet(PrStringView set, uint32_t value, uint32_t star) {
    PrStringView rest = set;
    while (!rest.isEmpty()) {
        PrStringView part, after;
        prStringCutByte(rest, ',', &part, &after);
        rest = after;
        PrStringView low, high;
        bool range = prStringCutByte(part, ':', &low, &high);
        uint32_t a = setNumber(low, star);
        uint32_t b = range ? setNumber(high, star) : a;
        if ((a <= value && value <= b) || (b <= value && value <= a))
            return true;
    }
    return false;
}

// A message on the server.
struct ServerMessage {
    uint32_t uid;
    PrMailFlags flags;
    String bytes;
};

// A folder on the server.
struct ServerFolder {
    String name;
    String use;                 // its special-use attribute, or empty
    uint32_t uidValidity;
    uint32_t uidNext;
    Array<ServerMessage> messages;  // in ascending order of UID, so that its index is its sequence number less one
};

// The faults that a run injects.
enum : uint8_t {
    Fault_None,
    Fault_CutBefore,            // the connection is cut as a command arrives, which the server never applies
    Fault_CutAfter,             // the server applies a command, and the connection is cut before its reply leaves
    Fault_CutHalf,              // the server applies a command, and the connection is cut halfway through its reply
    Fault_CutLast,              // the server applies a command, and the connection is cut before its reply's last byte
    Fault_Write,                // a write of the store fails
    Fault_Power,                // the power fails at a write of the store
    Fault_Other,                // another client changes INBOX as a command arrives (Other)
    Fault_Refuse,               // the server refuses a command that reads or changes mail, once, for now, as one that
                                // is busy does, and applies none of it
    Fault_Reject,               // the server refuses a command that reads or changes mail, once, for good
};
typedef uint8_t Fault;

// What another client does to INBOX in a run of Fault_Other: to the bystander, m0, a message that no scenario places,
// whose UID is the lowest, so that its expunge renumbers every other message; to the target, the first message that the
// scenario places from INBOX; or to neither.
enum : uint8_t {
    Other_ExpungeBystander,
    Other_FlagBystander,        // marks it answered
    Other_ExpungeTarget,
    Other_FlagTarget,           // marks it answered
    Other_Deliver,              // delivers o1
};
typedef uint8_t Other;

constexpr const char* kBystander = "m0@example.com";
constexpr const char* kDelivered = "o1@example.com";

struct Run;

// An IMAP4rev2 server of one account, over the null network. It serves one connection at a time, which it cuts as its
// run asks, and keeps its folders across connections.
struct FakeImap {
    Run* run = nullptr;
    PrNet* net = nullptr;
    Array<ServerFolder> folders;
    bool offersUidplus = true;  // it offers UIDPLUS (RFC 4315)

    // The connection: its stream, the bytes that arrived and are not yet a whole command, and its state.
    PrNetStream* stream = nullptr;
    String input;
    String out;                 // the replies to the command being handled
    int32_t selected = -1;      // the folder that the connection has open, or -1
    bool idling = false;
    String idleTag;
    bool stalled = false;       // the server takes commands and answers none, as a server that hangs
    bool cutting = false;       // the connection is to be cut once the engine waits; it takes nothing more

    uint32_t commands = 0;      // the commands that it received, on every connection

    // The cuts of the connection, each at a command (none at zero): whether the server applies the command, and what
    // leaves of its reply before the cut: 0 nothing, 1 half, 2 all but a byte.
    struct Cut {
        uint32_t at;
        bool applies;
        uint32_t sends;
    };
    Cut cuts[2] = {};

    uint32_t otherAt = 0;       // the command from which another client changes INBOX (Fault_Other), or zero
    uint32_t refuseAt = 0;      // the command from which the server refuses one that reads or changes mail, or zero
    bool rejects = false;       // it refuses that one for good, not for now
    bool refused = false;       // it refused one

    ~FakeImap() { prNetStreamDestroy(stream); }

    int32_t folderIndex(PrStringView name) const {
        for (uint32_t i = 0; i < folders.count(); ++i) {
            if (folders[i].name == name)
                return int32_t(i);
        }
        return -1;
    }

    ServerFolder& folder(PrStringView name) {
        int32_t index = folderIndex(name);
        PR_ASSERT(index >= 0);
        return folders[uint32_t(index)];
    }

    void addFolder(PrStringView name, PrStringView use, uint32_t uidValidity) {
        folders.push(ServerFolder{String(name), String(use), uidValidity, 1, {}});
    }

    // Deletes the folder `name` and its messages, as another client does. The connection must not have it open.
    void removeFolder(PrStringView name) {
        int32_t index = folderIndex(name);
        PR_ASSERT(index >= 0 && index != selected);
        folders.erase(uint32_t(index));
        if (selected > index)
            --selected;
    }

    // Adds a message to `name`, as when mail arrives, and returns its UID. Reports it to a connection that idles in the
    // folder.
    uint32_t deliver(PrStringView name, PrStringView bytes, PrMailFlags flags) {
        ServerFolder& f = folder(name);
        uint32_t uid = f.uidNext++;
        f.messages.push(ServerMessage{uid, flags, String(bytes)});
        report(name, format("* {} EXISTS\r\n", f.messages.count()));
        return uid;
    }

    // Tells the connection of another client's change to `name`, if it has the folder open: at once while it idles, and
    // otherwise with the replies to the command being handled.
    void report(PrStringView name, PrStringView text) {
        if (stream == nullptr || selected < 0 || folders[uint32_t(selected)].name != name)
            return;
        if (idling)
            write(text);
        else
            out.append(text);
    }

    // Returns the UID of the message of `name` whose Message-ID is `id`, or zero.
    uint32_t uidOf(PrStringView name, PrStringView id) {
        for (const ServerMessage& m : folder(name).messages) {
            if (bareId(mailHeaderField(prStringBytes(m.bytes), "Message-ID")) == id)
                return m.uid;
        }
        return 0;
    }

    // Changes the flags of message `uid` of `name`, and removes it, as another client does.
    void otherSetFlags(PrStringView name, uint32_t uid, PrMailFlags flags) {
        ServerFolder& f = folder(name);
        for (uint32_t i = 0; i < f.messages.count(); ++i) {
            if (f.messages[i].uid != uid)
                continue;
            f.messages[i].flags = flags;
            report(name, format("* {} FETCH (UID {} FLAGS ({}))\r\n", i + 1, uid, flagsText(flags)));
        }
    }

    void otherExpunge(PrStringView name, uint32_t uid) {
        ServerFolder& f = folder(name);
        for (uint32_t i = 0; i < f.messages.count(); ++i) {
            if (f.messages[i].uid != uid)
                continue;
            f.messages.erase(i);
            report(name, format("* {} EXPUNGE\r\n", i + 1));
            return;
        }
    }

    // Gives the folder `name` a new UIDVALIDITY, and its messages new UIDs in reverse order, so that the old UIDs name
    // other messages. The connection must not have the folder open.
    void renumber(PrStringView name) {
        PR_ASSERT(stream == nullptr || selected < 0 || folders[uint32_t(selected)].name != name);
        ServerFolder& f = folder(name);
        Array<ServerMessage> renumbered;
        uint32_t first = f.messages.isEmpty() ? 1 : f.messages[0].uid;
        for (uint32_t i = f.messages.count(); i-- > 0;) {
            renumbered.push(f.messages[i]);
            renumbered.last().uid = first + renumbered.count() - 1;
        }
        f.messages = move(renumbered);
        ++f.uidValidity;
    }

    // Starts a connection for the engine, and returns the engine's end.
    PrNetStream* connect() {
        prNetStreamDestroy(stream);
        reset();
        PrNetStream* client = nullptr;
        prNetNullCreatePair(net, onStream, this, nullptr, &stream, &client);
        return client;
    }

    // Cuts the connection.
    void drop() {
        prNetStreamDestroy(stream);
        stream = nullptr;
        reset();
    }

    void reset() {
        input.clear();
        out.clear();
        selected = -1;
        idling = false;
        cutting = false;
    }

    void write(PrStringView text) { prNetStreamWrite(stream, prStringBytes(text)); }

    static void onStream(void* PR_NULLABLE context, PrNetStream* stream, PrNetStreamEvent event);

    void readable();

    // Returns the size of the first whole command in `input`, with its literals, or zero if more bytes are needed. Asks
    // for a synchronizing literal's bytes.
    size_t frame() {
        PrStringView text = input.view();
        size_t at = 0;
        for (;;) {
            size_t end = prStringFindFrom(text, "\r\n", at);
            if (end == text.size)
                return 0;
            PrStringView line = prStringSlice(text, at, end - at);
            size_t open = prStringFindLastByte(line, '{');
            if (line.size == 0 || line.data[line.size - 1] != '}' || open == line.size)
                return end + 2;
            bool synchronizing = line.data[line.size - 2] != '+';
            uint32_t size = setNumber(prStringSlice(line, open + 1, line.size - open - (synchronizing ? 2 : 3)), 0);
            size_t start = end + 2;
            if (text.size < start + size) {
                if (synchronizing && text.size == start)
                    write("+ ready\r\n");
                return 0;
            }
            at = start + size;
        }
    }

    void handle(const Array<Token>& tokens);

    // Returns true if the command reads or changes mail, which a server may refuse for a while, as when it is busy or
    // the account is over its quota.
    static bool refusable(const Array<Token>& tokens) {
        bool uid = tokens[1].text == "UID" && tokens.count() > 2;
        PrStringView verb = tokens[uid ? 2 : 1].text.view();
        constexpr PrStringView kVerbs[] = {
            "LIST", "STATUS", "SELECT", "EXAMINE", "FETCH", "SEARCH", "STORE", "COPY", "MOVE", "EXPUNGE", "APPEND",
        };
        for (PrStringView named : kVerbs) {
            if (verb == named)
                return true;
        }
        return false;
    }
    void fetch(const Array<Token>& tokens, uint32_t first, bool byUid);
    void search(const Array<Token>& tokens, uint32_t first, PrStringView tag);
    void store(const Array<Token>& tokens, uint32_t first, bool byUid);
    void copy(PrStringView set, PrStringView to, bool expunge, PrStringView tag);
    void expunge(PrStringView uids);
    void append(const Array<Token>& tokens);

    String capabilities() const {
        String text = "IMAP4rev2 LITERAL+ LIST-STATUS SPECIAL-USE IDLE MOVE";
        if (offersUidplus)
            text.append(" UIDPLUS");
        return text;
    }

    void status(const ServerFolder& f) {
        uint32_t unseen = 0;
        for (const ServerMessage& m : f.messages)
            unseen += (m.flags & PrMailFlag_Seen) == 0 ? 1 : 0;
        out.append(format("* STATUS {} (MESSAGES {} UNSEEN {})\r\n", quoted(f.name), f.messages.count(), unseen));
    }

    // The highest UID, or zero, in the open folder.
    uint32_t lastUid() const {
        const ServerFolder& f = folders[uint32_t(selected)];
        return f.messages.isEmpty() ? 0 : f.messages.last().uid;
    }
};

// A message's place at the end of a scenario: the folder that holds it, with its flags and subject.
struct Placement {
    const char* id;                 // its Message-ID, without angle brackets
    const char* PR_NULLABLE folder; // the folder that holds it, or null if no folder does
    PrMailFlags flags;
    const char* PR_NULLABLE subject; // its subject, if the scenario saves it more than once
};

// A scenario: what the user and the server's other clients do once the engine has synchronized the account, and where
// the messages end. A message that the scenario does not place stays where it was.
struct Scenario {
    const char* name;
    void (*act)(Run& run);
    Span<const Placement> placements;
};

// What a run without a fault counts, from when the scenario starts acting: the server's commands, and the writes,
// barriers, flushes and syncs of the store's disk, without the user's own.
struct Counts {
    uint32_t commands;
    uint64_t operations;
    uint32_t dropped;           // the changes that the server refused for good (Run::dropped)
};

// An edit or a change that the user made to messages of a folder, by UID: the engine's operation.
struct UserChange {
    uint64_t number;
    String folder;
    Array<uint32_t> uids;
};

// A finished operation of the engine.
struct Finished {
    PrMailOperation operation;
    PrStatus status;
};

// A run of a scenario: its disk, its server, and the engine with its store.
struct Run {
    const Scenario& scenario;
    Fault fault;
    SimulatedDisk disk;
    FakeImap server;
    PrNet* net = prNetNullCreate(manualClock());
    PrMailStore* PR_NULLABLE store = nullptr;
    MailEngine* PR_NULLABLE engine = nullptr;
    PrMailState state = PrMailState_Offline;
    uint32_t dropped = 0;               // the edits that the server refused for good, which the engine dropped and
                                        // reported
    Array<uint64_t> droppedChanges;     // their operations
    Array<UserChange> changes;          // the user's changes to messages by UID
    Array<Finished> finished;
    Array<PrMailOperation> waiting;     // the requests that the engine must finish before it is settled
    Array<ServerFolder> initial;        // the server's folders when the scenario starts acting
    bool acted = false;                 // the user acted, so what the user changed shows
    bool lostPower = false;             // the power failed, so what the user changed may be lost
    bool faulted = false;               // the fault happened
    Other other = Other_Deliver;        // what another client does, in a run of Fault_Other
    bool otherDone = false;             // it did it
    String target;                      // the Message-ID of the target (Other), or empty if the scenario has none
    Array<String> atCut;                // the store's messages when the connection was cut
    bool checksCut = false;
    uint64_t asideOperations = 0;       // the disk's operations that count toward no fault (Aside)

    // A second fault of the server's, a cut or a refusal, `thenAt` commands after the first fault's, or none.
    Fault then = Fault_None;
    uint32_t thenAt = 0;

    Run(const Scenario& s, Fault f, bool uidplus, uint64_t seed) : scenario(s), fault(f) {
        simulatedDiskInit(&disk, seed);
        server.run = this;
        server.net = net;
        server.offersUidplus = uidplus;
        seedServer();
        REQUIRE(prMailStoreOpen(&disk, "/store", nullptr, &store) == PrStatus_Ok);
        start();
    }

    ~Run() {
        mailEngineDestroy(engine);
        server.drop();
        prNetNullRun(net);
        prNetDestroy(net);
        prMailStoreClose(store);
    }

    Run(const Run&) = delete;
    Run& operator=(const Run&) = delete;

    // The account as each scenario finds it: INBOX with five messages, an archive with one, and an empty trash and
    // drafts folder.
    void seedServer() {
        server.addFolder("INBOX", "", 7);
        server.addFolder("Archive", "\\Archive", 3);
        server.addFolder("Trash", "\\Trash", 4);
        server.addFolder("Drafts", "\\Drafts", 5);
        server.addFolder("Sent", "\\Sent", 6);
        server.folder("INBOX").uidNext = 9;
        server.deliver("INBOX", messageBytes(kBystander, "zeroth"), 0);
        server.deliver("INBOX", messageBytes("m1@example.com", "first"), 0);
        server.deliver("INBOX", messageBytes("m2@example.com", "second"), PrMailFlag_Seen);
        server.deliver("INBOX", messageBytes("m3@example.com", "third"), 0);
        server.deliver("INBOX", messageBytes("m4@example.com", "fourth"), PrMailFlag_Seen | PrMailFlag_Flagged);
        server.deliver("Archive", messageBytes("a1@example.com", "archived"), PrMailFlag_Seen);
    }

    void start() {
        MailEngineDesc desc{
            .net = net,
            .store = store,
            .account = kAccount,
            .connect = [](void* PR_NULLABLE context) -> PrNetStream* {
                Run* run = static_cast<Run*>(context);
                run->checkCut();
                return run->server.connect();
            },
            .connectContext = this,
            .username = "user",
            .signIn = PrMailSignIn_Password,
            .secret = [](void* PR_NULLABLE, PrTextBuffer* out) { prTextBufferAppend(out, "secret"); },
            .secretContext = nullptr,
            .event = [](void* PR_NULLABLE context, const PrMailEvent* event) {
                Run* run = static_cast<Run*>(context);
                if (event->kind == PrMailEventKind_State)
                    run->state = event->state;
                else if (event->kind == PrMailEventKind_Finished)
                    run->finished.push(Finished{event->operation, event->status});
                bool failed = event->kind == PrMailEventKind_Finished && event->status != PrStatus_Ok;
                bool edit = event->work == PrMailWork_SetFlags || event->work == PrMailWork_Move ||
                    event->work == PrMailWork_DiscardDraft || event->work == PrMailWork_Append;
                if (failed && edit) {
                    ++run->dropped;
                    run->droppedChanges.push(event->operation);
                }
            },
            .eventContext = this,
        };
        engine = mailEngineCreate(desc);
        mailEngineConnect(engine);
    }

    // Returns true if the power failed, and the process that ran the engine is gone.
    bool down() const { return disk.failed && disk.lossOnFail; }

    // Sets the disk's operations aside while it lives, so that none fails: those of what the user does, and of what the
    // test reads, since a snapshot of the store writes too.
    struct Aside {
        Run& owner;
        uint64_t armed;
        uint64_t before;

        explicit Aside(Run& r) : owner(r), armed(r.disk.failAfter), before(r.disk.operations) { r.disk.failAfter = 0; }

        ~Aside() {
            owner.asideOperations += owner.disk.operations - before;
            owner.disk.failAfter = armed;
        }

        Aside(const Aside&) = delete;
        Aside& operator=(const Aside&) = delete;
    };

    // Does what the user does in `fn`.
    template <typename Fn>
    void user(Fn fn) {
        Aside aside(*this);
        fn();
        acted = true;
    }

    // Starts the process again after the power failed: the disk keeps what the loss left, and the server what it had.
    void restart() {
        faulted = true;
        lostPower = true;
        // The edits that the engine had not made end with it.
        mailEngineDestroy(engine);
        engine = nullptr;
        server.drop();
        prNetNullRun(net);
        prMailStoreClose(store);
        store = nullptr;
        simulatedDiskRestoreLoss(&disk);
        REQUIRE(prMailStoreOpen(&disk, "/store", nullptr, &store) == PrStatus_Ok);
        finished.clear();
        waiting.clear();
        state = PrMailState_Offline;
        start();
    }

    // Returns the handoffs that the engine has yet to deliver: those that the store holds and has not held.
    uint32_t pendingHandoffs() {
        Aside aside(*this);
        PrMailView* view = prMailStoreView(store);
        Array<PrMailHandoff> handoffs(prMailViewHandoffs(view, kAccount, nullptr, 0));
        prMailViewHandoffs(view, kAccount, handoffs.data(), handoffs.count());
        uint32_t pending = 0;
        for (const PrMailHandoff& handoff : handoffs)
            pending += handoff.held ? 0 : 1;
        prMailViewRelease(view);
        return pending;
    }

    // Returns true if the engine has nothing left to do: it idles, what it was asked is done, and the handoffs that the
    // store holds are delivered or held.
    bool quiet() {
        if (server.stream == nullptr || !server.idling || state != PrMailState_Ready)
            return false;
        for (PrMailOperation operation : waiting) {
            if (finishedAs(operation) == nullptr)
                return false;
        }
        return pendingHandoffs() == 0;
    }

    const Finished* PR_NULLABLE finishedAs(PrMailOperation operation) const {
        for (const Finished& f : finished) {
            if (f.operation == operation)
                return &f;
        }
        return nullptr;
    }

    // Runs until the engine has nothing left to do. A disk that failed takes writes again, and the owner checks the
    // engine, which connects again, as a session would.
    void settle() {
        for (uint32_t round = 0; round < 64; ++round) {
            prNetNullRun(net);
            if (down()) {
                restart();
                continue;
            }
            if (server.cutting) {
                atCut = storedMessages();
                checksCut = true;
                server.drop();
                prNetNullRun(net);
            }
            checkCut();
            if (disk.failed) {
                faulted = true;
                disk.failed = false;
            }
            if (quiet())
                return;
            // The owner connects an engine that waits for it, as the session's delay does, and checks one that runs.
            if (state == PrMailState_Damaged || state == PrMailState_Offline)
                mailEngineConnect(engine);
            else
                mailEngineCheck(engine);
        }
        bool connected = server.stream != nullptr;
        bool idles = server.idling;
        uint32_t unfinished = 0;
        for (PrMailOperation operation : waiting)
            unfinished += finishedAs(operation) == nullptr ? 1 : 0;
        CAPTURE(state);
        CAPTURE(connected);
        CAPTURE(idles);
        CAPTURE(unfinished);
        FAIL("the engine never settled");
    }

    // Synchronizes every folder that the server has, until each sync succeeds. After a refusal, which may have been of
    // the listing that a folder that went calls for, the folders are listed again first, as the next connection would.
    void syncAll() {
        for (uint32_t attempt = 0; attempt < 8; ++attempt) {
            Array<PrMailOperation> requested;
            if (server.refused)
                requested.push(mailEngineListFolders(engine, PrMailPriority_Interactive));
            for (const ServerFolder& f : server.folders)
                requested.push(mailEngineSync(engine, f.name, PrMailPriority_Interactive));
            waiting = requested;
            settle();
            waiting.clear();
            bool all = true;
            for (PrMailOperation operation : requested) {
                const Finished* f = finishedAs(operation);
                all = all && f != nullptr && f->status == PrStatus_Ok;
            }
            if (all)
                return;
        }
        FAIL("a sync never succeeded");
    }

    // Returns each message that the store holds, as "folder uid".
    Array<String> storedMessages() {
        Aside aside(*this);
        Array<String> out;
        PrMailView* view = prMailStoreView(store);
        for (uint32_t i = 0; i < prMailViewFolderCount(view, kAccount); ++i) {
            PrMailFolder f = prMailViewFolder(view, kAccount, i);
            uint32_t count = prMailViewMessageCount(view, kAccount, f.name);
            Array<uint32_t> uids(count);
            uint32_t read = prMailViewMessageUids(view, kAccount, f.name, 0, count, uids.data());
            for (uint32_t j = 0; j < read; ++j)
                out.push(format("{} {}", f.name, uids[j]));
        }
        prMailViewRelease(view);
        return out;
    }

    // Checks that the connection's cut removed nothing from the store: an error that may pass removes no record.
    void checkCut() {
        if (!checksCut)
            return;
        checksCut = false;
        Array<String> now = storedMessages();
        for (const String& message : atCut) {
            CAPTURE(message);
            CHECK(now.contains(message));
        }
    }

    // Where the message `id` was when the scenario started acting: its folder, or null, and its flags.
    const ServerFolder* PR_NULLABLE initialPlace(PrStringView id, PrMailFlags* flags) const {
        for (const ServerFolder& f : initial) {
            for (const ServerMessage& m : f.messages) {
                if (bareId(mailHeaderField(prStringBytes(m.bytes), "Message-ID")) == id) {
                    *flags = m.flags;
                    return &f;
                }
            }
        }
        return nullptr;
    }

    // Returns true if the engine dropped a change of the user's to the message `uid` of `folder`, which the server
    // refused, so that the message may be as it was.
    bool droppedChangeOf(PrStringView folder, uint32_t uid) const {
        for (const UserChange& change : changes) {
            if (change.folder == folder && change.uids.contains(uid) && droppedChanges.contains(change.number))
                return true;
        }
        return false;
    }

    // Checks that the store holds what the server holds: each folder's messages, by UID, with their flags. A message
    // that the server keeps marked deleted may be missing from the store.
    void checkStoreMatches() {
        Aside aside(*this);
        PrMailView* view = prMailStoreView(store);
        for (const ServerFolder& f : server.folders) {
            CAPTURE(f.name);
            PrMailFolder found{};
            CHECK(prMailViewFindFolder(view, kAccount, f.name, &found));
            uint32_t count = prMailViewMessageCount(view, kAccount, f.name);
            Array<PrMailSummary> summaries(count);
            uint32_t read = prMailViewMessages(view, kAccount, f.name, 0, count, summaries.data());
            for (const ServerMessage& m : f.messages) {
                CAPTURE(m.uid);
                const PrMailSummary* kept = nullptr;
                for (uint32_t i = 0; i < read; ++i)
                    kept = summaries[i].uid == m.uid ? &summaries[i] : kept;
                if (kept == nullptr) {
                    CHECK((m.flags & PrMailFlag_Deleted) != 0);
                    continue;
                }
                CHECK(flagsText(keptFlags(kept->flags)) == flagsText(keptFlags(m.flags)));
                // A message's bytes, if the store holds them, are the server's.
                PrByteView bytes{};
                if (prMailViewBody(view, kAccount, f.name, m.uid, &bytes))
                    CHECK(prStringFromBytes(bytes) == m.bytes);
            }
            for (uint32_t i = 0; i < read; ++i) {
                bool held = false;
                for (const ServerMessage& m : f.messages)
                    held = held || m.uid == summaries[i].uid;
                CAPTURE(summaries[i].uid);
                CHECK(held);
            }
        }
        // The store lists the server's folders, and no other.
        for (uint32_t i = 0, listed = prMailViewFolderCount(view, kAccount); i < listed; ++i) {
            PrStringView name = prMailViewFolder(view, kAccount, i).name;
            CAPTURE(name);
            CHECK(server.folderIndex(name) >= 0);
        }
        prMailViewRelease(view);
    }

    // Checks that each message is where the scenario places it, once, and that no message is lost or copied twice.
    // After a power failure, an edit that the user asked may be lost with the engine: a message that was on the server
    // may be where it was, or where the scenario places it, and a message that the edit would have saved may be
    // missing.
    void checkPlacements() {
        // Every message that the server holds and has not marked deleted, by Message-ID.
        struct Held {
            String id;
            String folder;
            PrMailFlags flags;
            String subject;
        };
        Array<Held> held;
        for (const ServerFolder& f : server.folders) {
            for (const ServerMessage& m : f.messages) {
                if ((m.flags & PrMailFlag_Deleted) != 0)
                    continue;
                PrByteView bytes = prStringBytes(m.bytes);
                held.push(Held{
                    String(bareId(mailHeaderField(bytes, "Message-ID"))), f.name, m.flags,
                    String(mailHeaderField(bytes, "Subject")),
                });
            }
        }
        // The messages that should be somewhere: those that were, and those that the scenario places.
        Array<String> ids;
        for (const ServerFolder& f : initial) {
            for (const ServerMessage& m : f.messages)
                ids.push(String(bareId(mailHeaderField(prStringBytes(m.bytes), "Message-ID"))));
        }
        for (const Placement& p : scenario.placements) {
            if (!ids.contains(String(p.id)))
                ids.push(String(p.id));
        }
        if (otherDone && other == Other_Deliver)
            ids.push(String(kDelivered));
        for (const Held& h : held) {
            CAPTURE(h.id);
            CHECK(ids.contains(h.id));
        }
        for (const String& id : ids) {
            CAPTURE(id);
            const Placement* placed = nullptr;
            for (const Placement& p : scenario.placements)
                placed = id == PrStringView(p.id) ? &p : placed;
            PrMailFlags initialFlags = 0;
            const ServerFolder* from = initialPlace(id, &initialFlags);
            Array<const Held*> found;
            for (const Held& h : held) {
                if (h.id == id)
                    found.push(&h);
            }
            auto is = [](const Held* h, const char* PR_NULLABLE folder, PrMailFlags flags, const char* PR_NULLABLE subject) {
                return folder != nullptr && h->folder == PrStringView(folder) && keptFlags(h->flags) == keptFlags(flags) &&
                    (subject == nullptr || h->subject == PrStringView(subject));
            };
            const char* PR_NULLABLE was = from != nullptr ? from->name.data() : nullptr;
            uint32_t initialUid = 0;
            if (from != nullptr) {
                for (const ServerMessage& m : from->messages) {
                    if (bareId(mailHeaderField(prStringBytes(m.bytes), "Message-ID")) == id)
                        initialUid = m.uid;
                }
            }
            // The message may be as it was if the power failed, or the engine dropped the user's change of it.
            bool mayBeAsItWas = lostPower || (from != nullptr && droppedChangeOf(from->name, initialUid));
            // What another client did decides where the messages that it changed are. Its change and the user's reach
            // the server in either order: an expunge finds the target only if the user's change left it in INBOX, and a
            // mark of it as answered goes with it wherever it goes.
            if (otherDone && other == Other_Deliver && id == PrStringView(kDelivered)) {
                CHECK((found.count() == 1 && is(found[0], "INBOX", 0, nullptr)));
                continue;
            }
            if (otherDone && other == Other_ExpungeBystander && id == PrStringView(kBystander)) {
                CHECK(found.isEmpty());
                continue;
            }
            if (otherDone && other == Other_FlagBystander && id == PrStringView(kBystander)) {
                CHECK((found.count() == 1 && is(found[0], "INBOX", initialFlags | PrMailFlag_Answered, nullptr)));
                continue;
            }
            if (otherDone && id == target && placed != nullptr && placed->folder != nullptr) {
                const char* to = placed->folder;
                if (other == Other_ExpungeTarget) {
                    bool away = PrStringView(to) != "INBOX";
                    CHECK((found.isEmpty() ||
                        (away && found.count() == 1 && is(found[0], to, placed->flags, placed->subject))));
                    continue;
                }
                if (other == Other_FlagTarget) {
                    CHECK((found.count() == 1 && (is(found[0], to, placed->flags, placed->subject) ||
                        is(found[0], to, placed->flags | PrMailFlag_Answered, placed->subject))));
                    continue;
                }
            }
            // A draft's save or discard that the server refused, or that a power loss took with the engine that would
            // have made it, leaves the draft's copies as they were, and the user is told of a refusal: each is a draft,
            // though none may be left. So does a save that the server would not remove the earlier copies for, or could
            // not without UIDPLUS, which saves the draft all the same: the last save is then one of them.
            bool kept = placed == nullptr || placed->folder != nullptr;
            bool lost = dropped != 0 || lostPower;
            bool refusals = lost || server.refused || !server.offersUidplus;
            bool draft = placed != nullptr && (placed->folder == nullptr || PrStringView(placed->folder) == "Drafts");
            if (refusals && draft && was == nullptr) {
                bool drafts = true, last = !kept;
                for (const Held* h : found) {
                    drafts = drafts && h->folder == "Drafts" && (h->flags & PrMailFlag_Draft) != 0;
                    last = last || is(h, placed->folder, placed->flags, placed->subject);
                }
                CHECK(drafts);
                CHECK((last || lost));
                continue;
            }
            // A message to append whose APPEND a fault left unanswered goes again, and may be there more than once,
            // each as placed.
            if (was == nullptr && found.count() > 1 && placed != nullptr && placed->folder != nullptr) {
                for (const Held* h : found)
                    CHECK(is(h, placed->folder, placed->flags, placed->subject));
                continue;
            }
            CHECK(found.count() <= 1);
            // Returns true if the message is in `folder` with `flags`, or nowhere if `folder` is null.
            auto at = [&](const char* PR_NULLABLE folder, PrMailFlags flags, const char* PR_NULLABLE subject) {
                return folder == nullptr ? found.isEmpty() : found.count() == 1 && is(found[0], folder, flags, subject);
            };
            bool initially = at(was, initialFlags, nullptr);
            bool finally = placed == nullptr ? initially : at(placed->folder, placed->flags, placed->subject);
            // A change that the server refused is dropped, and the user told: the message is as it was. A change of
            // flags that both adds and removes takes two commands, and the server may refuse the second: each flag that
            // it changes is then as it was or as it would be.
            bool between = placed != nullptr && placed->folder != nullptr && was != nullptr &&
                PrStringView(was) == PrStringView(placed->folder) && found.count() == 1 &&
                found[0]->folder == PrStringView(was) &&
                (keptFlags(found[0]->flags ^ initialFlags) & ~keptFlags(initialFlags ^ placed->flags)) == 0;
            // A message that an edit would have saved, which the server refused or a power loss took, is missing.
            bool undone = (mayBeAsItWas && was != nullptr && initially) || (lost && was == nullptr && initially);
            CHECK((finally || undone || (mayBeAsItWas && between)));
        }
    }

    // Does what another client does to INBOX (Other), as the server handles a command.
    void doOther() {
        otherDone = true;
        faulted = true;
        bool bystander = other == Other_ExpungeBystander || other == Other_FlagBystander;
        PrStringView changed = bystander ? PrStringView(kBystander) : target.view();
        uint32_t uid = changed.isEmpty() ? 0 : server.uidOf("INBOX", changed);
        switch (other) {
            case Other_ExpungeBystander:
            case Other_ExpungeTarget:
                if (uid != 0)
                    server.otherExpunge("INBOX", uid);
                break;
            case Other_FlagBystander:
            case Other_FlagTarget:
                for (const ServerMessage& m : server.folder("INBOX").messages) {
                    if (m.uid == uid && uid != 0) {
                        server.otherSetFlags("INBOX", uid, m.flags | PrMailFlag_Answered);
                        break;
                    }
                }
                break;
            case Other_Deliver:
                server.deliver("INBOX", messageBytes(kDelivered, "delivered"), 0);
                break;
        }
    }

    // Runs the scenario, injecting the fault after `at` of what `fault` counts, and checks it. A run without a fault
    // returns its counts. Has the server refuse, or cut the connection, at command `at` if `kind` is one that does,
    // with the cut `slot`.
    void serverFault(Fault kind, uint32_t at, uint32_t slot) {
        if (kind == Fault_Refuse || kind == Fault_Reject) {
            server.refuseAt = at;
            server.rejects = kind == Fault_Reject;
        } else if (kind == Fault_CutBefore || kind == Fault_CutAfter || kind == Fault_CutHalf || kind == Fault_CutLast) {
            uint32_t sends = 0;
            if (kind == Fault_CutHalf)
                sends = 1;
            else if (kind == Fault_CutLast)
                sends = 2;
            server.cuts[slot] = FakeImap::Cut{.at = at, .applies = kind != Fault_CutBefore, .sends = sends};
        }
    }

    Counts play(uint64_t at) {
        settle();
        syncAll();
        initial = server.folders;
        uint32_t commands = server.commands;
        uint64_t operations = disk.operations;
        for (const Placement& p : scenario.placements) {
            PrMailFlags flags = 0;
            const ServerFolder* from = initialPlace(p.id, &flags);
            if (target.isEmpty() && from != nullptr && from->name == "INBOX")
                target = p.id;
        }
        if (fault == Fault_Other)
            server.otherAt = server.commands + uint32_t(at);
        if (fault == Fault_Write || fault == Fault_Power) {
            disk.failAfter = at;
            disk.lossOnFail = fault == Fault_Power;
        }
        serverFault(fault, server.commands + uint32_t(at), 0);
        if (then != Fault_None)
            serverFault(then, server.commands + uint32_t(at) + thenAt, 1);
        scenario.act(*this);
        settle();
        syncAll();
        // A refusal is of the first command after the chosen one that the server may refuse, and there may be none.
        if (fault != Fault_None && fault != Fault_Refuse && fault != Fault_Reject)
            CHECK(faulted);
        // Every handoff reached the server, or is held for the user, whatever the fault: a power loss loses none.
        CHECK(pendingHandoffs() == 0);
        checkStoreMatches();
        checkPlacements();
        return Counts{server.commands - commands, disk.operations - operations - asideOperations, dropped};
    }
};

void FakeImap::onStream(void* PR_NULLABLE context, PrNetStream* stream, PrNetStreamEvent event) {
    FakeImap* server = static_cast<FakeImap*>(context);
    if (stream != server->stream)
        return;
    if (event == PrNetStreamEvent_Open)
        server->write("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    else if (event == PrNetStreamEvent_Readable)
        server->readable();
}

void FakeImap::readable() {
    uint8_t buffer[4096];
    for (size_t size; (size = prNetStreamRead(stream, buffer, sizeof(buffer))) != 0;)
        input.append(PrStringView(reinterpret_cast<const char*>(buffer), size));
    while (stream != nullptr && !cutting && !stalled && !run->down()) {
        if (idling) {
            if (input.count() < 6)
                return;
            PR_ASSERT(prStringStartsWith(input.view(), "DONE\r\n"));
            input = String(prStringFrom(input.view(), 6));
            idling = false;
            write(format("{} OK idled\r\n", idleTag));
            continue;
        }
        size_t size = frame();
        if (size == 0)
            return;
        String command(prStringHead(input.view(), size));
        input = String(prStringFrom(input.view(), size));
        ++commands;
        const Cut* cut = nullptr;
        for (const Cut& each : cuts) {
            if (each.at != 0 && each.at == commands)
                cut = &each;
        }
        if (cut != nullptr) {
            run->faulted = true;
            cutting = true;
            if (!cut->applies)
                return;
        }
        Array<Token> tokens;
        bool parses = tokenize(command.view(), tokens) && tokens.count() >= 2;
        CHECK(parses);
        if (!parses)
            return;
        out.clear();
        // A refusal, of the first command at or after refuseAt that reads or changes mail.
        if (refuseAt != 0 && commands >= refuseAt && !refused && refusable(tokens)) {
            refused = true;
            run->faulted = true;
            write(format("{} NO [{}] refused\r\n", tokens[0].text, rejects ? "CANNOT" : "UNAVAILABLE"));
            continue;
        }
        // Another client's change, which the server reports with this command's replies. An expunge waits for a command
        // during which the server may report one: not a FETCH, STORE or SEARCH by sequence numbers (RFC 9051 section
        // 7.5.1). A change as another folder opens comes after it opens, where the connection does not hear of it.
        PrStringView verb = tokens[1].text.view();
        bool opens = verb == "SELECT" || verb == "EXAMINE";
        bool sequenced = verb == "FETCH" || verb == "STORE" || verb == "SEARCH";
        bool expunges = run->other == Other_ExpungeBystander || run->other == Other_ExpungeTarget;
        bool changes = otherAt != 0 && commands >= otherAt && !run->otherDone && !(expunges && sequenced);
        if (changes && !opens)
            run->doOther();
        handle(tokens);
        if (changes && opens)
            run->doOther();
        if (cut != nullptr && cut->sends != 0 && stream != nullptr && !out.isEmpty())
            write(prStringHead(out.view(), cut->sends == 1 ? out.count() / 2 : out.count() - 1));
        if (cut == nullptr && stream != nullptr)
            write(out.view());

    }
}

void FakeImap::handle(const Array<Token>& tokens) {
    PrStringView tag = tokens[0].text.view();
    PrStringView name = tokens[1].text.view();
    bool byUid = name == "UID";
    uint32_t first = 2;
    if (byUid) {
        name = tokens.count() > 2 ? tokens[2].text.view() : PrStringView{};
        first = 3;
    }
    auto ok = [&](PrStringView text) { out.append(format("{} OK {}\r\n", tag, text)); };
    auto needsOpen = [&] {
        if (selected >= 0)
            return true;
        out.append(format("{} BAD no folder is open\r\n", tag));
        return false;
    };
    if (name == "AUTHENTICATE" || name == "LOGIN") {
        ok(format("[CAPABILITY {}] signed in", capabilities()));
    } else if (name == "CAPABILITY") {
        out.append(format("* CAPABILITY {}\r\n", capabilities()));
        ok("done");
    } else if (name == "ENABLE") {
        out.append("* ENABLED IMAP4rev2\r\n");
        ok("enabled");
    } else if (name == "NOOP") {
        ok("nothing");
    } else if (name == "LIST") {
        bool statuses = false;
        for (uint32_t i = first; i < tokens.count(); ++i)
            statuses = statuses || tokens[i].text == "STATUS";
        for (const ServerFolder& f : folders) {
            String attributes = "\\HasNoChildren";
            if (!f.use.isEmpty())
                attributes.append(format(" {}", f.use));
            out.append(format("* LIST ({}) \"/\" {}\r\n", attributes, quoted(f.name)));
            if (statuses)
                status(f);
        }
        ok("listed");
    } else if (name == "STATUS") {
        int32_t index = folderIndex(tokens[first].text);
        if (index < 0) {
            out.append(format("{} NO [NONEXISTENT] no such folder\r\n", tag));
            return;
        }
        status(folders[uint32_t(index)]);
        ok("status");
    } else if (name == "SELECT" || name == "EXAMINE") {
        selected = folderIndex(tokens[first].text);
        if (selected < 0) {
            out.append(format("{} NO [NONEXISTENT] no such folder\r\n", tag));
            return;
        }
        const ServerFolder& f = folders[uint32_t(selected)];
        out.append(format("* FLAGS (\\Seen \\Answered \\Flagged \\Deleted \\Draft)\r\n* {} EXISTS\r\n"
            "* OK [UIDVALIDITY {}] valid\r\n* OK [UIDNEXT {}] next\r\n", f.messages.count(), f.uidValidity,
            f.uidNext));
        ok("[READ-WRITE] selected");
    } else if (name == "IDLE") {
        idling = true;
        idleTag = tag;
        out.append("+ idling\r\n");
    } else if (name == "FETCH") {
        if (needsOpen()) {
            fetch(tokens, first, byUid);
            ok("fetched");
        }
    } else if (name == "SEARCH") {
        if (needsOpen()) {
            search(tokens, first, tag);
            ok("searched");
        }
    } else if (name == "STORE") {
        if (needsOpen()) {
            store(tokens, first, byUid);
            ok("stored");
        }
    } else if (name == "COPY" || name == "MOVE") {
        if (needsOpen())
            copy(tokens[first].text, tokens[first + 1].text, name == "MOVE", tag);
    } else if (name == "EXPUNGE") {
        if (needsOpen()) {
            expunge(byUid ? tokens[first].text.view() : PrStringView{});
            ok("expunged");
        }
    } else if (name == "APPEND") {
        append(tokens);
        PrStringView to = tokens[2].text;
        if (folderIndex(to) < 0) {
            out.append(format("{} NO [TRYCREATE] no such folder\r\n", tag));
            return;
        }
        const ServerFolder& f = folder(to);
        if (offersUidplus)
            ok(format("[APPENDUID {} {}] appended", f.uidValidity, f.messages.last().uid));
        else
            ok("appended");
    } else if (name == "LOGOUT") {
        out.append("* BYE leaving\r\n");
        ok("logged out");
    } else {
        out.append(format("{} BAD unknown command\r\n", tag));
    }
}

void FakeImap::fetch(const Array<Token>& tokens, uint32_t first, bool byUid) {
    ServerFolder& f = folders[uint32_t(selected)];
    PrStringView set = tokens[first].text;
    Array<String> items;
    for (uint32_t i = first + 1; i < tokens.count(); ++i) {
        if (tokens[i].kind == TokenKind_Atom)
            items.push(tokens[i].text);
    }
    if (byUid && !items.contains(String("UID")))
        items.insert(0, String("UID"));
    for (uint32_t i = 0; i < f.messages.count(); ++i) {
        const ServerMessage& m = f.messages[i];
        if (!inSet(set, byUid ? m.uid : i + 1, byUid ? lastUid() : f.messages.count()))
            continue;
        String parts;
        for (const String& item : items) {
            if (!parts.isEmpty())
                parts.append(' ');
            PrByteView bytes = prStringBytes(m.bytes);
            if (item == "UID") {
                parts.append(format("UID {}", m.uid));
            } else if (item == "FLAGS") {
                parts.append(format("FLAGS ({})", flagsText(m.flags)));
            } else if (item == "INTERNALDATE") {
                parts.append("INTERNALDATE \"01-Dec-2026 09:00:00 +0000\"");
            } else if (item == "RFC822.SIZE") {
                parts.append(format("RFC822.SIZE {}", m.bytes.count()));
            } else if (item == "ENVELOPE") {
                parts.append(format("ENVELOPE ({} {} ((\"Ann\" NIL \"ann\" \"example.com\")) NIL NIL "
                    "((\"Bob\" NIL \"bob\" \"example.com\")) NIL NIL NIL {})",
                    quoted(mailHeaderField(bytes, "Date")), quoted(mailHeaderField(bytes, "Subject")),
                    quoted(mailHeaderField(bytes, "Message-ID"))));
            } else if (item == "BODY.PEEK[]") {
                parts.append("BODY[] {");
                parts.append(format("{}", m.bytes.count()));
                parts.append("}\r\n");
                parts.append(m.bytes);
            } else {
                FAIL_CHECK("the engine fetched an item that the server does not know");
            }
        }
        out.append(format("* {} FETCH ({})\r\n", i + 1, parts));
    }
}

void FakeImap::search(const Array<Token>& tokens, uint32_t first, PrStringView tag) {
    const ServerFolder& f = folders[uint32_t(selected)];
    uint32_t i = first;
    if (i < tokens.count() && tokens[i].text == "RETURN") {
        ++i;
        if (i < tokens.count() && tokens[i].kind == TokenKind_Open) {
            while (i < tokens.count() && tokens[i].kind != TokenKind_Close)
                ++i;
            ++i;
        }
    }
    String found;
    for (const ServerMessage& m : f.messages) {
        bool matches = true;
        PrByteView bytes = prStringBytes(m.bytes);
        for (uint32_t c = i; c < tokens.count() && matches;) {
            PrStringView key = tokens[c].text;
            if (key == "ALL") {
                ++c;
            } else if (key == "DELETED" || key == "UNDELETED") {
                matches = ((m.flags & PrMailFlag_Deleted) != 0) == (key == "DELETED");
                ++c;
            } else if (key == "HEADER") {
                if (c + 2 >= tokens.count())
                    return;
                matches = prStringContains(mailHeaderField(bytes, tokens[c + 1].text), tokens[c + 2].text);
                c += 3;
            } else {
                FAIL_CHECK("the engine searched by a key that the server does not know");
                return;
            }
        }
        if (!matches)
            continue;
        found.append(found.isEmpty() ? " ALL " : ",");
        found.append(format("{}", m.uid));
    }
    out.append(format("* ESEARCH (TAG {}) UID{}\r\n", quoted(tag), found));
}

void FakeImap::store(const Array<Token>& tokens, uint32_t first, bool byUid) {
    ServerFolder& f = folders[uint32_t(selected)];
    PrStringView set = tokens[first].text;
    PrStringView mode = tokens[first + 1].text;
    PrMailFlags flags = 0;
    for (uint32_t i = first + 2; i < tokens.count(); ++i)
        flags |= flagOf(tokens[i].text);
    bool silent = prStringEndsWith(mode, ".SILENT");
    for (uint32_t i = 0; i < f.messages.count(); ++i) {
        ServerMessage& m = f.messages[i];
        if (!inSet(set, byUid ? m.uid : i + 1, byUid ? lastUid() : f.messages.count()))
            continue;
        if (mode.data[0] == '+')
            m.flags |= flags;
        else if (mode.data[0] == '-')
            m.flags &= ~flags;
        else
            m.flags = flags;
        if (!silent)
            out.append(format("* {} FETCH (UID {} FLAGS ({}))\r\n", i + 1, m.uid, flagsText(m.flags)));
    }
}

// Copies the messages `set` of the open folder to `to`, and removes them after if `expunge`, as MOVE does.
void FakeImap::copy(PrStringView set, PrStringView to, bool expunge, PrStringView tag) {
    int32_t target = folderIndex(to);
    if (target < 0) {
        out.append(format("{} NO [TRYCREATE] no such folder\r\n", tag));
        return;
    }
    ServerFolder& from = folders[uint32_t(selected)];
    ServerFolder& into = folders[uint32_t(target)];
    String sources, copies;
    for (uint32_t i = 0; i < from.messages.count(); ++i) {
        const ServerMessage& m = from.messages[i];
        if (!inSet(set, m.uid, lastUid()))
            continue;
        uint32_t uid = into.uidNext++;
        into.messages.push(ServerMessage{uid, keptFlags(m.flags), m.bytes});
        sources.append(sources.isEmpty() ? "" : ",");
        sources.append(format("{}", m.uid));
        copies.append(copies.isEmpty() ? "" : ",");
        copies.append(format("{}", uid));
    }
    String code;
    if (offersUidplus && !sources.isEmpty())
        code = format("[COPYUID {} {} {}] ", into.uidValidity, sources, copies);
    if (!expunge) {
        out.append(format("{} OK {}copied\r\n", tag, code));
        return;
    }
    if (!code.isEmpty())
        out.append(format("* OK {}moving\r\n", code));
    for (uint32_t i = from.messages.count(); i-- > 0;) {
        if (inSet(set, from.messages[i].uid, lastUid())) {
            from.messages.erase(i);
            out.append(format("* {} EXPUNGE\r\n", i + 1));
        }
    }
    out.append(format("{} OK moved\r\n", tag));
}

// Removes the open folder's messages marked deleted, or only those of `uids` if it is not empty.
void FakeImap::expunge(PrStringView uids) {
    ServerFolder& f = folders[uint32_t(selected)];
    uint32_t star = lastUid();
    for (uint32_t i = f.messages.count(); i-- > 0;) {
        const ServerMessage& m = f.messages[i];
        if ((m.flags & PrMailFlag_Deleted) == 0 || (!uids.isEmpty() && !inSet(uids, m.uid, star)))
            continue;
        f.messages.erase(i);
        out.append(format("* {} EXPUNGE\r\n", i + 1));
    }
}

void FakeImap::append(const Array<Token>& tokens) {
    int32_t index = folderIndex(tokens[2].text);
    if (index < 0)
        return;
    PrMailFlags flags = 0;
    for (uint32_t i = 3; i < tokens.count() && tokens[i].kind != TokenKind_Close; ++i)
        flags |= flagOf(tokens[i].text);
    ServerFolder& f = folders[uint32_t(index)];
    f.messages.push(ServerMessage{f.uidNext++, flags, tokens.last().text});
    if (selected == index)
        out.append(format("* {} EXISTS\r\n", f.messages.count()));
}

// INBOX, as each scenario finds it.
constexpr uint32_t kM1 = 10, kM2 = 11, kM3 = 12, kM4 = 13;

// Returns the numbering of `folder`'s UIDs in the store now (PrMailFolder::uidValidity), which changes to its messages
// name.
uint32_t numberingOf(PrMailStore* store, PrStringView folder) {
    PrMailView* view = prMailStoreView(store);
    PrMailFolder found{};
    uint32_t numbering = prMailViewFindFolder(view, kAccount, folder, &found) ? found.uidValidity : 0;
    prMailViewRelease(view);
    return numbering;
}

void act(Run& run, PrStringView folder, uint32_t uid, PrMailFlags add, PrMailFlags remove) {
    run.user([&] {
        PrMailOperation operation = mailEngineSetFlags(run.engine, folder, numberingOf(run.store, folder), &uid, 1, add, remove);
        UserChange change{.number = operation, .folder = String(folder)};
        change.uids.push(uid);
        run.changes.push(static_cast<UserChange&&>(change));
        run.waiting.push(operation);
    });
}

void actMove(Run& run, PrStringView folder, Span<const uint32_t> uids, PrStringView to) {
    run.user([&] {
        uint32_t numbering = numberingOf(run.store, folder);
        PrMailOperation operation = mailEngineMove(run.engine, folder, numbering, uids.data(), uids.count(), to);
        UserChange change{.number = operation, .folder = String(folder)};
        for (uint32_t uid : uids)
            change.uids.push(uid);
        run.changes.push(static_cast<UserChange&&>(change));
        run.waiting.push(operation);
    });
}

constexpr Placement kFlags[] = {
    {"m1@example.com", "INBOX", PrMailFlag_Seen, nullptr},
    {"m2@example.com", "INBOX", 0, nullptr},
    {"m4@example.com", "INBOX", PrMailFlag_Seen | PrMailFlag_Answered, nullptr},
};

constexpr Placement kMoves[] = {
    {"m1@example.com", "Archive", 0, nullptr},
    {"m2@example.com", "Archive", PrMailFlag_Seen, nullptr},
    {"m3@example.com", nullptr, 0, nullptr},
};

constexpr Placement kDrafts[] = {
    {"d1@example.com", "Drafts", PrMailFlag_Draft | PrMailFlag_Seen, "second save"},
    {"d2@example.com", nullptr, 0, nullptr},
};

constexpr Placement kSent[] = {{"s1@example.com", "Sent", PrMailFlag_Seen, nullptr}};

// Downloaded bytes move no message: the scenario places one where it was, and the store's bytes are checked against the
// server's.
constexpr Placement kBodies[] = {{"m1@example.com", "INBOX", 0, nullptr}};

// Another client deletes Archive and its message, and the user's move to it, which the server refuses, is undone.
constexpr Placement kVanished[] = {{"a1@example.com", nullptr, 0, nullptr}, {"m1@example.com", "INBOX", 0, nullptr}};

constexpr Placement kOthers[] = {
    {"m1@example.com", "INBOX", PrMailFlag_Seen, nullptr},
    {"m2@example.com", "INBOX", PrMailFlag_Seen | PrMailFlag_Answered, nullptr},
    {"m3@example.com", nullptr, 0, nullptr},
    {"n1@example.com", "INBOX", 0, nullptr},
};

// The user's change to INBOX's first message waits while the server renumbers INBOX, so it applies to none: the message
// that its UID now names is another.
constexpr Placement kRenumbered[] = {
    {"m1@example.com", "INBOX", 0, nullptr},
    {"m4@example.com", "INBOX", PrMailFlag_Seen | PrMailFlag_Flagged, nullptr},
};

const Scenario kScenarios[] = {
    {
        "flags",
        [](Run& run) {
            act(run, "INBOX", kM1, PrMailFlag_Seen, 0);
            act(run, "INBOX", kM2, 0, PrMailFlag_Seen);
            act(run, "INBOX", kM4, PrMailFlag_Answered, PrMailFlag_Flagged);
        },
        kFlags,
    },
    {
        "moves",
        [](Run& run) {
            const uint32_t archived[] = {kM1, kM2};
            actMove(run, "INBOX", archived, "Archive");
            const uint32_t deleted[] = {kM3};
            actMove(run, "INBOX", deleted, "");
        },
        kMoves,
    },
    {
        "drafts",
        [](Run& run) {
            String first = messageBytes("d1@example.com", "first save");
            String given = messageBytes("d2@example.com", "given up");
            String second = messageBytes("d1@example.com", "second save");
            run.user([&] {
                putHandoff(run.store, PrMailHandoffKind_Draft, first.view());
                putHandoff(run.store, PrMailHandoffKind_Draft, given.view());
            });
            run.settle();
            run.user([&] {
                putHandoff(run.store, PrMailHandoffKind_Draft, second.view());
                REQUIRE(prMailStoreDiscard(run.store, "d2@example.com"));
                run.waiting.push(mailEngineDiscardDraft(run.engine, "d2@example.com"));
            });
        },
        kDrafts,
    },
    {
        "sent",
        [](Run& run) {
            // A message that its sender sent, whose copy goes to the sent folder.
            String bytes = messageBytes("s1@example.com", "sent");
            run.user([&] { putHandoff(run.store, PrMailHandoffKind_Sent, bytes.view()); });
        },
        kSent,
    },
    {
        "bodies",
        [](Run& run) {
            const uint32_t uids[] = {kM1, kM2, kM4};
            run.waiting.push(mailEngineFetchBodies(run.engine, "INBOX", uids, 3, PrMailPriority_Interactive));
        },
        kBodies,
    },
    {
        "vanished",
        [](Run& run) {
            run.server.removeFolder("Archive");
            const uint32_t moved[] = {kM1};
            actMove(run, "INBOX", moved, "Archive");
        },
        kVanished,
    },
    {
        "other clients",
        [](Run& run) {
            run.server.otherSetFlags("INBOX", kM2, PrMailFlag_Seen | PrMailFlag_Answered);
            run.server.otherExpunge("INBOX", kM3);
            run.server.deliver("INBOX", messageBytes("n1@example.com", "arrived"), 0);
            act(run, "INBOX", kM1, PrMailFlag_Seen, 0);
        },
        kOthers,
    },
    {
        "renumbered",
        [](Run& run) {
            run.server.stalled = true;
            act(run, "INBOX", kM1, PrMailFlag_Flagged, 0);
            prNetNullRun(run.net);
            run.server.drop();
            run.server.renumber("INBOX");
            run.server.stalled = false;
        },
        kRenumbered,
    },
};

// The servers that each scenario runs against, all with MOVE, which a move needs: with UIDPLUS, and without it.
struct Offer {
    bool uidplus;
};
constexpr Offer kOffers[] = {{true}, {false}};

constexpr Fault kCuts[] = {Fault_CutBefore, Fault_CutAfter, Fault_CutHalf, Fault_CutLast};

// Runs `scenario` against `offer` without a fault, and returns what it counts.
Counts countRun(const Scenario& scenario, Offer offer) {
    Run run(scenario, Fault_None, offer.uidplus, 1);
    return run.play(0);
}

// Plays each scenario with the server refusing each command in turn that reads or changes mail, with `fault`.
void playRefusals(Fault fault) {
    for (const Scenario& scenario : kScenarios) {
        for (Offer offer : kOffers) {
            PrStringView named = scenario.name;
            CAPTURE(named);
            CAPTURE(offer.uidplus);
            Counts counts = countRun(scenario, offer);
            uint32_t refused = 0;
            for (uint32_t at = 1; at <= counts.commands; ++at) {
                CAPTURE(at);
                Run run(scenario, fault, offer.uidplus, 1);
                run.play(at);
                refused += run.server.refused ? 1 : 0;
                // What the server refused for now goes again: the run drops only what the scenario drops unfaulted.
                if (fault == Fault_Refuse)
                    CHECK(run.dropped == counts.dropped);
            }
            CHECK(refused != 0);
        }
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an engine ends where its server does, through each scenario, with no fault") {
    for (const Scenario& scenario : kScenarios) {
        for (Offer offer : kOffers) {
            PrStringView named = scenario.name;
            CAPTURE(named);
            CAPTURE(offer.uidplus);
            Counts counts = countRun(scenario, offer);
            CHECK(counts.commands > 0);
        }
    }
}

TEST_CASE("an engine keeps the invariants of its store when the connection is cut before, during or after any command") {
    for (const Scenario& scenario : kScenarios) {
        for (Offer offer : kOffers) {
            PrStringView named = scenario.name;
            CAPTURE(named);
            CAPTURE(offer.uidplus);
            Counts counts = countRun(scenario, offer);
            for (uint32_t at = 1; at <= counts.commands; ++at) {
                for (Fault fault : kCuts) {
                    CAPTURE(at);
                    CAPTURE(fault);
                    Run run(scenario, fault, offer.uidplus, 1);
                    run.play(at);
                }
            }
        }
    }
}

TEST_CASE("an engine keeps the invariants of its store when any write of the store fails") {
    for (const Scenario& scenario : kScenarios) {
        for (Offer offer : kOffers) {
            PrStringView named = scenario.name;
            CAPTURE(named);
            CAPTURE(offer.uidplus);
            Counts counts = countRun(scenario, offer);
            for (uint64_t at = 1; at <= counts.operations; ++at) {
                CAPTURE(at);
                Run run(scenario, Fault_Write, offer.uidplus, 1);
                run.play(at);
            }
        }
    }
}

TEST_CASE("an engine keeps the invariants of its store when the power fails at any write of the store") {
    for (const Scenario& scenario : kScenarios) {
        for (Offer offer : kOffers) {
            PrStringView named = scenario.name;
            CAPTURE(named);
            CAPTURE(offer.uidplus);
            Counts counts = countRun(scenario, offer);
            for (uint64_t at = 1; at <= counts.operations; ++at) {
                CAPTURE(at);
                Run run(scenario, Fault_Power, offer.uidplus, at);
                run.play(at);
            }
        }
    }
}

TEST_CASE("an engine keeps the invariants of its store when another client changes INBOX during any command") {
    constexpr Other kOtherActs[] = {
        Other_ExpungeBystander, Other_FlagBystander, Other_ExpungeTarget, Other_FlagTarget, Other_Deliver,
    };
    for (const Scenario& scenario : kScenarios) {
        for (Offer offer : kOffers) {
            PrStringView named = scenario.name;
            CAPTURE(named);
            CAPTURE(offer.uidplus);
            Counts counts = countRun(scenario, offer);
            for (Other other : kOtherActs) {
                for (uint32_t at = 1; at <= counts.commands; ++at) {
                    CAPTURE(other);
                    CAPTURE(at);
                    Run run(scenario, Fault_Other, offer.uidplus, 1);
                    run.other = other;
                    run.play(at);
                }
            }
        }
    }
}

TEST_CASE("an engine keeps the invariants of its store when a cut connection is followed by a refusal or another cut") {
    // The scenarios of the user's own changes, whose recovery from one fault meets the next.
    const PrStringView names[] = {"drafts", "sent"};
    constexpr Fault kThen[] = {Fault_Refuse, Fault_Reject, Fault_CutBefore, Fault_CutAfter};
    for (const Scenario& scenario : kScenarios) {
        bool chosen = false;
        for (PrStringView name : names)
            chosen = chosen || PrStringView(scenario.name) == name;
        if (!chosen)
            continue;
        Offer offer{.uidplus = true};
        PrStringView named = scenario.name;
        CAPTURE(named);
        Counts counts = countRun(scenario, offer);
        for (uint32_t at = 1; at <= counts.commands; ++at) {
            for (Fault fault : kCuts) {
                for (Fault then : kThen) {
                    // The commands after the cut are those of the engine's recovery, of which a few suffice.
                    for (uint32_t later = 1; later <= 8; ++later) {
                        CAPTURE(at);
                        CAPTURE(fault);
                        CAPTURE(then);
                        CAPTURE(later);
                        Run run(scenario, fault, offer.uidplus, 1);
                        run.then = then;
                        run.thenAt = later;
                        run.play(at);
                    }
                }
            }
        }
    }
}

TEST_CASE("an engine loses no change of the user's when the server refuses any command for now") {
    playRefusals(Fault_Refuse);
}

TEST_CASE("an engine keeps the invariants of its store when the server refuses any command for good") {
    playRefusals(Fault_Reject);
}
