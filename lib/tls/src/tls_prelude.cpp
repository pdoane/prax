// Preludes for sessions whose backend runs over a transport it is given (tls_prelude.h).

#include "tls/src/tls_prelude.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"

namespace pr_impl {

namespace {

// The most bytes read from the plaintext connection at once, and so the most that one step receives.
constexpr uint32_t kReadChunkBytes = 4096;

// A session that runs its prelude, and then stands in for the backend's session. The desc's strings and bytes are
// copied, because the backend's session is connected after prTlsConnect returns. `unsent` holds what the client wrote
// before the backend's session existed.
//
// While `holds` is nonzero, the session's memory outlives its destruction. That covers the time one of its handlers is
// running, because a client may destroy the session from inside one.
struct PreludeSession : PrTlsSession {
    PrTls* tls;
    PrTlsPrelude prelude;
    PrNetStreamFn PR_NULLABLE event;
    void* PR_NULLABLE context;
    PrNetStream* PR_NULLABLE plain;
    PrTlsSession* PR_NULLABLE inner;
    PrRawString host;
    PrRawString serverName;
    uint16_t port;
    RawArray<PrRawString> protocols;
    RawArray<RawArray<uint8_t>> anchors;
    RawArray<uint8_t> unsent;
    PrNetError error;
    PrTlsFailure failure;
    uint32_t holds;
    bool failed;
    bool finishing;
    bool started;                   // the first step has run, so bytes may reach the prelude (start)
    bool dead;
};

PreludeSession* sessionOf(PrNetStream* stream) {
    return static_cast<PreludeSession*>(reinterpret_cast<PrTlsSession*>(stream));
}

const PreludeSession* sessionOf(const PrNetStream* stream) {
    return static_cast<const PreludeSession*>(reinterpret_cast<const PrTlsSession*>(stream));
}

void freeSession(PreludeSession* session) {
    if (session->prelude.release != nullptr)
        session->prelude.release(session->prelude.context);
    prRawStringReset(&session->host);
    prRawStringReset(&session->serverName);
    for (PrRawString& protocol : session->protocols)
        prRawStringReset(&protocol);
    session->protocols.reset();
    for (RawArray<uint8_t>& anchor : session->anchors)
        anchor.reset();
    session->anchors.reset();
    session->unsent.reset();
    prMemoryFree(session);
}

void hold(PreludeSession* session) {
    ++session->holds;
}

void release(PreludeSession* session) {
    PR_ASSERT(session->holds != 0);
    if (--session->holds == 0 && session->dead)
        freeSession(session);
}

void deliver(PreludeSession* session, PrNetStreamEvent event) {
    if (!session->dead && session->event != nullptr)
        session->event(session->context, &session->stream, event);
}

// Fails the session during its prelude, and delivers Fail.
void fail(PreludeSession* session, PrNetError error, PrTlsFailure failure = PrTlsFailure_Prelude) {
    if (session->failed)
        return;
    session->failed = true;
    session->error = error;
    session->failure = failure;
    deliver(session, PrNetStreamEvent_Fail);
}

// Forwards an event from the backend's session as this session's own.
void innerEvent(void* PR_NULLABLE context, PrNetStream*, PrNetStreamEvent event) {
    PreludeSession* session = static_cast<PreludeSession*>(context);
    hold(session);
    deliver(session, event);
    release(session);
}

// Once the prelude is done, connects the backend over the plaintext connection and passes it what the client wrote.
void secure(PreludeSession* session) {
    RawArray<PrStringView> protocols{};
    for (const PrRawString& protocol : session->protocols)
        protocols.push(prRawStringView(&protocol));
    RawArray<PrByteView> anchors{};
    for (const RawArray<uint8_t>& anchor : session->anchors)
        anchors.push(PrByteView{anchor.data, anchor.count});
    PrTlsSessionDesc desc{
        .transport = session->plain,
        .host = prRawStringView(&session->host),
        .port = session->port,
        .serverName = prRawStringView(&session->serverName),
        .protocols = protocols.data,
        .protocolCount = protocols.count,
        .anchors = anchors.data,
        .anchorCount = anchors.count,
        .event = innerEvent,
        .context = session,
    };
    PrTlsSession* inner = nullptr;
    PrStatus status = session->tls->connectFn(session->tls, &desc, &inner);
    protocols.reset();
    anchors.reset();
    // The prelude went as it should, so this is TLS's own failure, which checkFn foresees for any settings it refuses.
    if (status != PrStatus_Ok) {
        fail(session, PrNetError_Protocol, PrTlsFailure_Handshake);
        return;
    }
    // The backend's session now owns the connection.
    session->plain = nullptr;
    session->inner = inner;
    PrNetStream* stream = prTlsSessionAsStream(inner);
    if (session->unsent.count != 0)
        prNetStreamWrite(stream, PrByteView{session->unsent.data, session->unsent.count});
    session->unsent.reset();
    if (session->finishing)
        prNetStreamFinish(stream);
}

// Runs one prelude step on `received`, and sends what the step writes. Returns false once the prelude is over.
bool step(PreludeSession* session, PrByteView received) {
    PrTextBuffer send = {};
    PrTlsPreludeStep next = session->prelude.step(session->prelude.context, received, &send);
    PrStringView written = prTextBufferView(&send);
    if (written.size != 0)
        prNetStreamWrite(session->plain, prStringBytes(written));
    prTextBufferReset(&send);
    switch (next) {
        case PrTlsPreludeStep_More:
            return true;
        case PrTlsPreludeStep_Secure: {
            // Bytes after the reply that ends the prelude, which the server sent before TLS began, are an attempt to
            // pass plaintext off as part of the TLS session. Those that arrived with the reply the step refuses; those
            // that arrived after it, in the next chunk, are refused here, before they could stall the handshake that
            // the backend starts on a transport that has bytes waiting.
            uint8_t extra = 0;
            if (prNetStreamRead(session->plain, &extra, 1) != 0) {
                fail(session, PrNetError_Protocol);
                return false;
            }
            secure(session);
            return false;
        }
        default:
            fail(session, PrNetError_Protocol);
            return false;
    }
}

// Handles an event from the plaintext connection during the prelude.
void plainEvent(void* PR_NULLABLE context, PrNetStream* plain, PrNetStreamEvent event) {
    PreludeSession* session = static_cast<PreludeSession*>(context);
    // Bytes that arrive before the first step wait for it, which reads them.
    if (session->failed || session->inner != nullptr || (event == PrNetStreamEvent_Readable && !session->started))
        return;
    hold(session);
    switch (event) {
        case PrNetStreamEvent_Readable: {
            uint8_t chunk[kReadChunkBytes];
            for (size_t read; !session->dead && session->plain != nullptr && !session->failed &&
                    (read = prNetStreamRead(plain, chunk, sizeof(chunk))) != 0;) {
                if (!step(session, PrByteView{chunk, read}))
                    break;
            }
            break;
        }
        case PrNetStreamEvent_End:
            fail(session, PrNetError_Reset);
            break;
        case PrNetStreamEvent_Fail:
            fail(session, prNetStreamError(plain));
            break;
        default:
            break;
    }
    release(session);
}

// Runs the prelude's first step, which receives no bytes, and then reads what the connection already holds: a stream
// that the caller gave may hold bytes that arrived before it was given, of which no event will tell, as the greeting
// that a server sends first.
void start(void* PR_NULLABLE context) {
    PreludeSession* session = static_cast<PreludeSession*>(context);
    session->started = true;
    if (!session->dead && session->plain != nullptr && !session->failed)
        step(session, PrByteView{});
    if (!session->dead && session->plain != nullptr && !session->failed && session->inner == nullptr)
        plainEvent(session, session->plain, PrNetStreamEvent_Readable);
    release(session);
}

// PreludeSession functions

void destroySession(PrNetStream* stream) {
    PreludeSession* session = sessionOf(stream);
    PR_ASSERT(!session->dead);
    session->dead = true;
    if (session->inner != nullptr)
        prNetStreamDestroy(prTlsSessionAsStream(session->inner));
    prNetStreamDestroy(session->plain);
    session->inner = nullptr;
    session->plain = nullptr;
    if (session->holds == 0)
        freeSession(session);
}

void setEventSession(PrNetStream* stream, PrNetStreamFn PR_NULLABLE event, void* PR_NULLABLE context) {
    PreludeSession* session = sessionOf(stream);
    session->event = event;
    session->context = context;
}

size_t readSession(PrNetStream* stream, uint8_t* output, size_t capacity) {
    PreludeSession* session = sessionOf(stream);
    return session->inner != nullptr ? prNetStreamRead(prTlsSessionAsStream(session->inner), output, capacity) : 0;
}

void writeSession(PrNetStream* stream, PrByteView bytes) {
    PreludeSession* session = sessionOf(stream);
    if (session->inner != nullptr) {
        prNetStreamWrite(prTlsSessionAsStream(session->inner), bytes);
    } else if (!session->failed) {
        PR_ASSERT(bytes.size <= UINT32_MAX - session->unsent.count);
        session->unsent.append(bytes.data, uint32_t(bytes.size));
    }
}

PrStatus finishSession(PrNetStream* stream) {
    PreludeSession* session = sessionOf(stream);
    if (session->inner != nullptr)
        return prNetStreamFinish(prTlsSessionAsStream(session->inner));
    session->finishing = true;
    return PrStatus_Ok;
}

size_t queuedSession(const PrNetStream* stream) {
    const PreludeSession* session = sessionOf(stream);
    if (session->inner != nullptr)
        return prNetStreamQueued(prTlsSessionAsStream(session->inner));
    return session->unsent.count + (session->plain != nullptr ? prNetStreamQueued(session->plain) : 0);
}

PrNetError errorSession(const PrNetStream* stream) {
    const PreludeSession* session = sessionOf(stream);
    if (session->inner != nullptr)
        return prNetStreamError(prTlsSessionAsStream(session->inner));
    return session->error;
}

PrTlsSessionInfo infoSession(const PrTlsSession* tlsSession) {
    const PreludeSession* session = static_cast<const PreludeSession*>(tlsSession);
    if (session->inner != nullptr)
        return prTlsSessionInfo(session->inner);
    return PrTlsSessionInfo{.failure = session->failure};
}

} // namespace

PrStatus tlsPreludeConnect(PrTls* tls, const PrTlsSessionDesc* desc, PrTlsSession* PR_NULLABLE* PR_NONNULL out) {
    // Settings that the backend would refuse fail now, as they do without a prelude, before any plaintext is sent.
    if (tls->checkFn != nullptr) {
        PrStatus checked = tls->checkFn(tls, desc);
        if (checked != PrStatus_Ok)
            return checked;
    }
    PreludeSession* session = allocZeroed<PreludeSession>();
    session->stream.destroyFn = destroySession;
    session->stream.setEventFn = setEventSession;
    session->stream.readFn = readSession;
    session->stream.writeFn = writeSession;
    session->stream.finishFn = finishSession;
    session->stream.queuedFn = queuedSession;
    session->stream.errorFn = errorSession;
    session->infoFn = infoSession;
    session->tls = tls;
    session->prelude = desc->prelude;
    session->event = desc->event;
    session->context = desc->context;
    session->host = prRawStringCopy(desc->host);
    session->serverName = prRawStringCopy(desc->serverName.data != nullptr ? desc->serverName : desc->host);
    session->port = desc->port;
    for (uint32_t i = 0; i < desc->protocolCount; ++i)
        session->protocols.push(prRawStringCopy(desc->protocols[i]));
    for (uint32_t i = 0; i < desc->anchorCount; ++i) {
        RawArray<uint8_t> anchor{};
        anchor.append(desc->anchors[i].data, uint32_t(desc->anchors[i].size));
        session->anchors.push(anchor);
    }
    if (desc->transport != nullptr) {
        session->plain = desc->transport;
        prNetStreamSetEvent(session->plain, plainEvent, session);
    } else {
        PrNetConnectDesc connect{.host = desc->host, .port = desc->port, .event = plainEvent, .context = session};
        PrStatus status = prNetConnect(tls->net, &connect, &session->plain);
        if (status != PrStatus_Ok) {
            // When this fails, prTlsConnect releases the prelude itself, so freeing the session must not.
            session->prelude.release = nullptr;
            freeSession(session);
            return status;
        }
    }
    // Run the prelude's first step from the loop after this returns, so that its effects reach the client from a
    // callback. What it sends is held until the connection opens.
    hold(session);
    prNetPost(tls->net, start, session);
    *out = session;
    return PrStatus_Ok;
}

} // namespace pr_impl
