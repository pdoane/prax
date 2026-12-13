// Mail senders (mail_send.h).

#include "mail/src/mail_send.h"

#include "pr/alloc.h"
#include "pr/atomic.h"
#include "pr/file.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/sasl.h"
#include "pr/smtp.h"
#include "pr/smtp_starttls.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "mail/src/mail_handoff.h"
#include "mail/src/mail_record.h"
#include "mail/src/mail_store.h"

namespace pr_impl {

// The steps of sending a message: the connection's requests, in order.
enum {
    SendStage_Connecting,
    SendStage_SigningIn,
    SendStage_Sending,              // the message is going to the server
    SendStage_Quitting,             // the store recorded what became of the message
};
typedef uint8_t SendStage;

struct MailSender;

// What the store's watcher reaches the sender through. The watcher may run on any thread, so it posts to the loop, and
// the post holds a reference, since the sender may be gone when it runs.
struct SenderWake {
    Atomic<uint32_t> references;
    PrNet* net;
    PrMailAccountId account;
    MailSender* PR_NULLABLE sender;   // null once the sender is destroyed; read and written on the loop
};

struct MailSender {
    MailSenderDesc desc;
    PrRawString domain;
    PrRawString username;
    SenderWake* wake;

    bool waiting;                            // a try failed: nothing starts until the owner resumes the sender
    MailAcknowledgements acknowledged;       // nothing more is sent until the store records them
    PrSmtpClient* PR_NULLABLE client;
    PrSmtpStartTls* PR_NULLABLE startTls;   // the connection's STARTTLS exchange, or null if it has none
    PrSaslClient* PR_NULLABLE sasl;
    SendStage stage;
    bool reporting;                   // in a call of the owner's MailSentFn, which calls no function of the sender

    // The message being sent, a copy of the store's: its Message-ID, the number of the write that it copies, the
    // envelope, and the bytes that go to the server, without the Bcc field.
    PrRawString messageId;
    uint64_t number;
    PrRawString from;
    RawArray<PrRawString> recipients;
    MailBytes bytes;
};

namespace {

void start(MailSender& s);

void releaseWake(SenderWake* wake) {
    if (wake->references.fetchSub(1) == 1)
        prMemoryFree(wake);
}

// The store changed: the sender looks for a message to send.
void storeChanged(void* PR_NULLABLE context, PrMailAccountId account) {
    SenderWake* wake = static_cast<SenderWake*>(context);
    if (account != wake->account)
        return;
    wake->references.fetchAdd(1);
    prNetPost(wake->net, [](void* PR_NULLABLE posted) {
        SenderWake* woken = static_cast<SenderWake*>(posted);
        if (woken->sender != nullptr)
            start(*woken->sender);
        releaseWake(woken);
    }, wake);
}

// Forgets the message being sent.
void clearMessage(MailSender& s) {
    prRawStringReset(&s.messageId);
    s.number = 0;
    prRawStringReset(&s.from);
    for (PrRawString& recipient : s.recipients)
        prRawStringReset(&recipient);
    s.recipients.clear();
    s.bytes.clear();
}

// Closes the connection.
void close(MailSender& s) {
    prSmtpClientDestroy(s.client);
    s.client = nullptr;
    prSmtpStartTlsRelease(s.startTls);
    s.startTls = nullptr;
    prSaslClientDestroy(s.sasl);
    s.sasl = nullptr;
}

// Closes the connection, and starts the next message.
void next(MailSender& s) {
    close(s);
    clearMessage(s);
    start(s);
}

// Reports what became of the message being sent, or of none for a failure of the store before one starts. A try that
// failed leaves the sender waiting for its owner.
void report(MailSender& s, PrMailSendOutcome outcome, PrStringView reason) {
    s.waiting = outcome == PrMailSendOutcome_Deferred;
    MailSendReport sent{.messageId = prRawStringView(&s.messageId), .outcome = outcome, .reason = reason};
    s.reporting = true;
    s.desc.sent(s.desc.sentContext, &sent);
    s.reporting = false;
}

// Ends the message's connection with QUIT, once the store records what became of it.
void quit(MailSender& s) {
    s.stage = SendStage_Quitting;
    prSmtpClientQuit(s.client);
}

// Leaves the message waiting, as the connection failed or the server refused it for now, and closes the connection.
void defer(MailSender& s, PrStringView why) {
    // The reason may be the connection's, as why STARTTLS failed, which closing it frees.
    PrTextBuffer reason{};
    prTextBufferAppend(&reason, why);
    report(s, PrMailSendOutcome_Deferred, prTextBufferView(&reason));
    prTextBufferReset(&reason);
    next(s);
}

// Holds the message, which the server refused for good, with `why`, and ends its connection. A hold that the store
// cannot record leaves the message waiting, for the server to refuse again once the owner resumes the sender.
void hold(MailSender& s, PrStringView why) {
    PrStatus status = mailHandoffHold(s.desc.store, prRawStringView(&s.messageId), s.number, why);
    bool kept = status == PrStatus_Ok || status == PrStatus_NotFound;
    report(s, kept ? PrMailSendOutcome_Held : PrMailSendOutcome_Deferred, why);
    if (s.client != nullptr)
        quit(s);
    else
        next(s);
}

void signIn(MailSender& s) {
    // A token signs in only with XOAUTH2, and a password with the strongest mechanism that the server offers.
    PrStringView offered = prSmtpClientExtension(s.client, "AUTH");
    RawArray<PrStringView> names;
    for (size_t at = 0; at < offered.size;) {
        size_t end = at + prStringFindByte(prStringFrom(offered, at), ' ');
        names.push(prStringSlice(offered, at, end - at));
        at = end + 1;
    }
    PrSaslMechanism mechanism = PrSaslMechanism_Count;
    if (s.desc.signIn == PrMailSignIn_Password) {
        mechanism = prSaslMechanismChoose(names.data, names.count);
    } else {
        for (PrStringView name : names) {
            if (prSaslMechanismFromName(name) == PrSaslMechanism_XOauth2)
                mechanism = PrSaslMechanism_XOauth2;
        }
    }
    names.reset();
    if (mechanism == PrSaslMechanism_Count) {
        if (s.desc.signIn == PrMailSignIn_Token)
            defer(s, "the server does not take OAuth tokens");
        else
            defer(s, "the server offers no way to sign in that the sender knows");
        return;
    }
    PrTextBuffer secret = {};
    s.desc.secret(s.desc.secretContext, &secret);
    PrSaslClientDesc desc = {
        .mechanism = mechanism,
        .username = prRawStringView(&s.username),
        .password = prTextBufferView(&secret),
        .authorization = "",
        .nonce = "",
    };
    s.sasl = prSaslClientCreate(&desc);
    prTextBufferReset(&secret);
    s.stage = SendStage_SigningIn;
    prSmtpClientAuthenticate(s.client, s.sasl, mechanism);
}

// Sends the message.
void send(MailSender& s) {
    s.stage = SendStage_Sending;
    RawArray<PrStringView> recipients;
    for (const PrRawString& recipient : s.recipients)
        recipients.push(prRawStringView(&recipient));
    PrSmtpMessage smtp = {
        .from = prRawStringView(&s.from),
        .recipients = recipients.data,
        .recipientCount = recipients.count,
        .bytes = mailBytesView(s.bytes),
    };
    bool sent = prSmtpClientSend(s.client, &smtp) != 0;
    recipients.reset();
    if (!sent)
        hold(s, "the message has an address that cannot be sent to");
}

// Returns true if an SMTP reply with `code` refuses for now (RFC 5321 section 4.2.1).
bool refusesForNow(uint16_t code) {
    return code >= 400 && code < 500;
}

// Handles the server's refusal of a request, with the reply that says why: the message's own refusal for good holds it,
// and any other leaves it waiting. A 421 is the server's closing the connection, whatever command it answers (RFC 5321
// section 3.8): no refusal of the message.
void refused(MailSender& s, PrStringView what, const PrSmtpReply& reply) {
    PrTextBuffer why = {};
    prTextBufferAppend(&why, what);
    prTextBufferAppend(&why, ": ");
    prTextBufferAppend(&why, reply.text);
    if (s.stage != SendStage_Sending || reply.code == 421 || refusesForNow(reply.code))
        defer(s, prTextBufferView(&why));
    else
        hold(s, prTextBufferView(&why));
    prTextBufferReset(&why);
}

// The server accepted the message.
void done(MailSender& s) {
    PrStatus status =
        mailAcknowledge(s.desc.store, s.acknowledged, prRawStringView(&s.messageId), s.number, s.desc.copySent);
    PrStringView why{};
    if (status != PrStatus_Ok && status != PrStatus_NotFound)
        why = "the message was sent, but the store could not record so yet";
    report(s, PrMailSendOutcome_Sent, why);
    quit(s);
}

void onEvent(void* PR_NULLABLE context, PrSmtpClient*, const PrSmtpEvent* event) {
    MailSender& s = *static_cast<MailSender*>(context);
    // The store recorded what became of the message before QUIT went. Whatever the server answers, the sender is done
    // with the connection, and does not wait for the server to close it, which one that refused QUIT may never do.
    if (s.stage == SendStage_Quitting) {
        next(s);
        return;
    }
    switch (event->kind) {
        case PrSmtpEventKind_Ready:
            signIn(s);
            break;
        case PrSmtpEventKind_Done:
            if (s.stage == SendStage_SigningIn)
                send(s);
            else if (s.stage == SendStage_Sending)
                done(s);
            break;
        case PrSmtpEventKind_Failed:
            if (s.stage == SendStage_SigningIn) {
                refused(s, "signing in to send failed", event->reply);
            } else if (!event->recipient.isNull()) {
                PrTextBuffer what = {};
                prTextBufferAppend(&what, event->recipient);
                prTextBufferAppend(&what, " was refused");
                refused(s, prTextBufferView(&what), event->reply);
                prTextBufferReset(&what);
            } else if (s.stage == SendStage_Sending) {
                refused(s, "the server refused the message", event->reply);
            }
            break;
        case PrSmtpEventKind_Closed: {
            // Once the message's body went out, the server may have taken it: it goes again all the same, since a
            // duplicate is better than a loss.
            if (s.stage == SendStage_Sending && event->bodySent) {
                defer(s, "the connection closed before the server confirmed the message");
                break;
            }
            if (s.stage == SendStage_Sending) {
                defer(s, "the connection closed before the message went");
                break;
            }
            // A server that refused the session says why.
            if (event->reply.code != 0) {
                PrTextBuffer why = {};
                prTextBufferAppend(&why, "the server refused the connection: ");
                prTextBufferAppend(&why, event->reply.text);
                defer(s, prTextBufferView(&why));
                prTextBufferReset(&why);
                break;
            }
            // If the connection closed before STARTTLS finished, report why STARTTLS failed.
            PrStringView failure = s.startTls != nullptr ? prSmtpStartTlsFailure(s.startTls) : PrStringView{};
            defer(s, !failure.isEmpty() ? failure : PrStringView("the connection to the server closed"));
            break;
        }
    }
}

// Connects to send the message that the sender copied.
void connect(MailSender& s) {
    s.stage = SendStage_Connecting;
    PrTlsPrelude prelude{};
    if (s.desc.startTls) {
        s.startTls = prSmtpStartTlsCreate();
        prelude = prSmtpStartTlsPrelude(s.startTls);
    }
    PrNetStream* stream = s.desc.connect(s.desc.connectContext, prelude);
    if (stream == nullptr) {
        defer(s, "cannot connect to the server");
        return;
    }
    PrSmtpClientDesc desc = {
        .net = s.desc.net,
        .stream = stream,
        .domain = prRawStringView(&s.domain),
        .event = onEvent,
        .context = &s,
        .greeted = s.desc.startTls,
    };
    s.client = prSmtpClientCreate(&desc);
}

// The store failed the sender before it started a message: it reports the failure as every message deferred
// (MailSendReport::messageId), and waits for its owner.
void storeFailed(MailSender& s, PrStringView why) {
    report(s, PrMailSendOutcome_Deferred, why);
}

// Starts sending the account's first submission that is not held, unless the sender is sending one, or waits for its
// owner. The submissions go in the order they were written, which one that waits holds up.
void start(MailSender& s) {
    if (s.client != nullptr || s.waiting)
        return;
    if (!mailAcknowledgementsRecord(s.desc.store, s.acknowledged)) {
        storeFailed(s, "the store could not record that a message was sent");
        return;
    }
    PrStatus failed = PrStatus_Ok;
    PrStorageSnapshot* snapshot = mailStoreSnapshot(s.desc.store, &failed);
    RawArray<MailHandoffRecord> handoffs{};
    mailHandoffsOf(snapshot, s.desc.account, handoffs, &failed);
    if (failed != PrStatus_Ok) {
        handoffs.reset();
        prStorageSnapshotRelease(snapshot);
        storeFailed(s, failed == PrStatus_InvalidData ? "part of the store is damaged" : "the store could not be read");
        return;
    }
    for (const MailHandoffRecord& record : handoffs) {
        if (record.kind != PrMailHandoffKind_Submit || record.held)
            continue;
        s.messageId = prRawStringCopy(record.messageId);
        s.number = record.number;
        s.from = prRawStringCopy(record.from);
        MailReader reader{record.recipients, false};
        for (uint32_t i = 0; i < record.recipientCount; ++i)
            s.recipients.push(prRawStringCopy(mailReadString(reader)));
        // The Bcc field stays in the store's copy, for the Sent folder, and goes to no recipient.
        mailWithoutField(record.bytes, "Bcc", s.bytes);
        break;
    }
    handoffs.reset();
    prStorageSnapshotRelease(snapshot);
    if (s.number != 0)
        connect(s);
}

} // namespace

MailSender* mailSenderCreate(const MailSenderDesc& desc) {
    MailSender* sender = allocZeroed<MailSender>();
    sender->desc = desc;
    sender->domain = prRawStringCopy(desc.domain);
    sender->username = prRawStringCopy(desc.username);
    sender->desc.domain = PrStringView{};
    sender->desc.username = PrStringView{};
    SenderWake* wake = allocZeroed<SenderWake>();
    wake->references.storeRelaxed(1);
    wake->net = desc.net;
    wake->account = desc.account;
    wake->sender = sender;
    sender->wake = wake;
    mailStoreWatch(desc.store, storeChanged, wake);
    // The messages that the store holds already go once the owner has the sender: it hears nothing during this call.
    storeChanged(wake, desc.account);
    return sender;
}

void mailSenderDestroy(MailSender* PR_NULLABLE sender) {
    if (sender == nullptr)
        return;
    PR_ASSERT(!sender->reporting);
    mailStoreUnwatch(sender->desc.store, sender->wake);
    sender->wake->sender = nullptr;
    releaseWake(sender->wake);
    close(*sender);
    clearMessage(*sender);
    mailAcknowledgementsReset(sender->acknowledged);
    sender->recipients.reset();
    sender->bytes.reset();
    prRawStringReset(&sender->domain);
    prRawStringReset(&sender->username);
    prMemoryFree(sender);
}

void mailSenderResume(MailSender* sender) {
    PR_ASSERT(!sender->reporting);
    sender->waiting = false;
    start(*sender);
}

void mailSenderCheck(MailSender* sender) {
    PR_ASSERT(!sender->reporting);
    start(*sender);
}

} // namespace pr_impl
