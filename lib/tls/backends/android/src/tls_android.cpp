// TLS sessions by Android's SSLEngine, over streams (tls_android.h). The class org.prax.tls.TlsEngine drives the
// engine, and this file moves its bytes.

#include "pr/tls_android.h"

#include "pr/alloc.h"
#include "pr/android_java.h"
#include "pr/assert.h"
#include "pr/mem.h"
#include "pr/net_address.h"

#include "tls/backends/shared/src/tls_shared.h"

namespace pr_impl {

namespace {

// The most plaintext of a record, and room for the largest record and the most that one step of a handshake sends.
constexpr uint32_t kPlainBytes = 16 * 1024;
constexpr uint32_t kRecordBytes = 32 * 1024;

// The local references that a call into Java makes at most, but for the elements of its arrays.
constexpr jint kLocalReferences = 16;

// What a call of TlsEngine's did, which the class names alike.
enum {
    Did_Again = 1,          // another call may do more without more bytes
    Did_Opened = 2,
    Did_Ended = 4,          // the peer's close_notify arrived
    Did_Failed = 8,
};
typedef uint8_t Did;

// TlsEngine names a failure by its value.
static_assert(PrTlsFailure_Untrusted == 1 && PrTlsFailure_Expired == 2 && PrTlsFailure_NameMismatch == 3 &&
    PrTlsFailure_Handshake == 4 && PrTlsFailure_Protocol == 6);

struct AndroidTls : PrTls {
    jclass type;                    // TlsEngine, a global reference
    jclass string;                  // java.lang.String, a global reference
    jmethodID create;
    jmethodID start;
    jmethodID step;
    jmethodID write;
    jmethodID close;
    jmethodID isTls13;
    jmethodID protocol;
    jfieldID consumed;
    jfieldID sent;
    jfieldID received;
    jfieldID failure;

    // The buffers that the sessions' engines write to, or read plaintext from, during a call, and the global references
    // to the ByteBuffers over them. The sessions share them, since all of them run on the network's loop.
    uint8_t outgoing[kRecordBytes];
    uint8_t plain[kRecordBytes];
    jobject outgoingBuffer;
    jobject plainBuffer;
};

// A session, whose `engine`, a TlsEngine, reads the transport's bytes from `incoming`, up to `incomingEnd`.
struct Session : TlsSharedSession {
    AndroidTls* tls;
    jobject PR_NULLABLE java;       // a global reference
    PrRawString chosen;             // the application protocol
    uint32_t incomingEnd;
    uint8_t incoming[kRecordBytes];
};

// The environment of the loop's thread. A source exists only in a process with a virtual machine, so there is one.
JNIEnv* loopEnv() {
    JNIEnv* env = prAndroidJavaEnv();
    PR_ASSERT(env != nullptr);
    return env;
}

void freeSession(Session* session) {
    if (session->java != nullptr)
        loopEnv()->DeleteGlobalRef(session->java);
    prRawStringReset(&session->chosen);
    session->received.reset();
    session->unsent.reset();
    prMemoryFree(session);
}

// Sends what a call of the engine's wrote for the transport.
void flushOutgoing(JNIEnv* env, Session* session) {
    uint32_t sent = uint32_t(env->GetIntField(session->java, session->tls->sent));
    if (sent != 0 && session->transport != nullptr)
        prNetStreamWrite(session->transport, PrByteView{session->tls->outgoing, sent});
}

// Sends what a call of the engine's wrote, and returns what the call did, which is a failure for one that threw what it
// does not handle, as it does without memory.
Did finishCall(JNIEnv* env, Session* session, int did) {
    if (prAndroidJavaThrew(env))
        return Did_Failed;
    flushOutgoing(env, session);
    return Did(did);
}

PrTlsFailure failureOf(JNIEnv* env, const Session* session) {
    int failure = env->GetIntField(session->java, session->tls->failure);
    return failure != 0 ? PrTlsFailure(failure) : PrTlsFailure(PrTlsFailure_Protocol);
}

// Encrypts `bytes`, from a call of the client's.
void writePlain(Session* session, const uint8_t* bytes, size_t size) {
    AndroidTls* tls = session->tls;
    JNIEnv* env = loopEnv();
    while (size != 0) {
        uint32_t chunk = size < kPlainBytes ? uint32_t(size) : kPlainBytes;
        prMemCopy(tls->plain, bytes, chunk);
        Did did = finishCall(env, session, env->CallIntMethod(session->java, tls->write, jint(chunk)));
        if ((did & Did_Failed) != 0) {
            tlsSharedFailLater(session, PrNetError_Protocol, failureOf(env, session));
            return;
        }
        // The engine may send something of its own first, and take none of the bytes.
        uint32_t consumed = uint32_t(env->GetIntField(session->java, tls->consumed));
        bytes += consumed;
        size -= consumed;
    }
}

void sendCloseNotify(Session* session) {
    session->finished = true;
    JNIEnv* env = loopEnv();
    env->CallVoidMethod(session->java, session->tls->close);
    finishCall(env, session, 0);
    // A transport that cannot end its sending side ends when the session is destroyed.
    if (session->transport != nullptr)
        prNetStreamFinish(session->transport);
}

void completeHandshake(JNIEnv* env, Session* session) {
    AndroidTls* tls = session->tls;
    session->state = TlsSharedState_Open;
    session->version = env->CallBooleanMethod(session->java, tls->isTls13) ? PrTlsVersion_Tls13 : PrTlsVersion_Tls12;
    jstring protocol = static_cast<jstring>(env->CallObjectMethod(session->java, tls->protocol));
    if (!prAndroidJavaThrew(env) && protocol != nullptr) {
        session->chosen = prAndroidStringFrom(env, protocol);
        PrStringView chosen = prRawStringView(&session->chosen);
        session->protocol = chosen.size != 0 ? chosen : PrStringView{};
        env->DeleteLocalRef(protocol);
    }
    if (session->unsent.count != 0) {
        writePlain(session, session->unsent.data, session->unsent.count);
        session->unsent.reset();
    }
    if (session->finishing && session->state == TlsSharedState_Open)
        sendCloseNotify(session);
    tlsSharedDeliver(session, PrNetStreamEvent_Open);
}

// Takes the engine's steps on what arrived, the handshake's and then the records', and delivers the events that they
// cause.
void advance(Session* session) {
    AndroidTls* tls = session->tls;
    JNIEnv* env = loopEnv();
    bool waiting = session->received.count > session->receivedStart;
    bool arrived = false;
    bool failed = false;
    uint32_t start = 0;
    while (!session->ended) {
        if (session->received.count - session->receivedStart >= kTlsSharedReceivedMaxBytes) {
            session->stalled = true;
            break;
        }
        Did did = finishCall(env, session,
            env->CallIntMethod(session->java, tls->step, jint(start), jint(session->incomingEnd)));
        if ((did & Did_Failed) != 0) {
            failed = true;
            break;
        }
        start += uint32_t(env->GetIntField(session->java, tls->consumed));
        uint32_t received = uint32_t(env->GetIntField(session->java, tls->received));
        if (received != 0) {
            if (session->receivedStart != 0 && session->receivedStart == session->received.count) {
                session->received.clear();
                session->receivedStart = 0;
            }
            session->received.append(tls->plain, received);
            arrived = true;
        }
        if ((did & Did_Ended) != 0)
            session->ended = true;
        if ((did & Did_Opened) != 0) {
            completeHandshake(env, session);
            if (session->dead || session->state != TlsSharedState_Open)
                return;
        }
        if ((did & Did_Again) == 0)
            break;
    }
    prMemMove(session->incoming, session->incoming + start, session->incomingEnd - start);
    session->incomingEnd -= start;
    if (failed) {
        tlsSharedFail(session, PrNetError_Protocol, failureOf(env, session));
        return;
    }
    if (session->state != TlsSharedState_Open)
        return;
    if (arrived && !waiting)
        tlsSharedDeliver(session, PrNetStreamEvent_Readable);
    if (session->ended && !session->dead)
        tlsSharedDeliver(session, PrNetStreamEvent_End);
}

// Moves what the transport received into the engine until the session holds as much plaintext as it may. Then, if the
// transport ended without the peer's close_notify, fails the session.
void drainTransport(Session* session) {
    while (session->transport != nullptr && !session->stalled && !session->ended) {
        // The engine takes every whole record, and rejects one that is longer than a record may be, so there is room.
        size_t room = kRecordBytes - session->incomingEnd;
        PR_ASSERT(room != 0);
        size_t got = prNetStreamRead(session->transport, session->incoming + session->incomingEnd, room);
        if (got == 0)
            break;
        session->incomingEnd += uint32_t(got);
        advance(session);
        if (session->dead || session->state == TlsSharedState_Failed)
            return;
    }
    if (session->transportEnded && !session->stalled && !session->ended) {
        bool handshaking = session->state == TlsSharedState_Handshaking;
        tlsSharedFail(session, PrNetError_Protocol, handshaking ? PrTlsFailure_Handshake : PrTlsFailure_Truncated);
    }
}

// Session functions

void destroySession(PrNetStream* base) {
    Session* session = static_cast<Session*>(tlsSharedSessionFromStream(base));
    PR_ASSERT(!session->dead);
    session->dead = true;
    prNetStreamDestroy(session->transport);
    session->transport = nullptr;
    if (session->holds == 0)
        freeSession(session);
}

void writeSession(PrNetStream* base, PrByteView bytes) {
    Session* session = static_cast<Session*>(tlsSharedSessionFromStream(base));
    // The engine ended what the session sends as the peer ended.
    if (session->state == TlsSharedState_Failed || session->finishing || session->ended)
        return;
    session->writableOwed = true;
    if (session->state == TlsSharedState_Handshaking) {
        PR_ASSERT(bytes.size <= UINT32_MAX - session->unsent.count);
        session->unsent.append(bytes.data, uint32_t(bytes.size));
        return;
    }
    writePlain(session, bytes.data, bytes.size);
}

constexpr TlsSharedEngine kEngine = {
    .advance = [](TlsSharedSession* session) { advance(static_cast<Session*>(session)); },
    .drainTransport = [](TlsSharedSession* session) { drainTransport(static_cast<Session*>(session)); },
    .sendCloseNotify = [](TlsSharedSession* session) { sendCloseNotify(static_cast<Session*>(session)); },
    .free = [](TlsSharedSession* session) { freeSession(static_cast<Session*>(session)); },
};

// Source functions

void freeTls(JNIEnv* env, AndroidTls* tls) {
    const jobject references[] = {tls->type, tls->string, tls->outgoingBuffer, tls->plainBuffer};
    for (jobject reference : references) {
        if (reference != nullptr)
            env->DeleteGlobalRef(reference);
    }
    prMemoryFree(tls);
}

void destroyTls(PrTls* base) {
    freeTls(loopEnv(), static_cast<AndroidTls*>(base));
}

// Returns a TlsEngine, a local reference in the caller's frame, that `desc` describes and that reads from the
// `incoming` buffer, or null for a name or an anchor that Java rejects.
jobject PR_NULLABLE makeEngine(JNIEnv* env, const AndroidTls* tls, const PrTlsSessionDesc* desc, uint8_t* incoming) {
    PrStringView name = desc->serverName.data != nullptr ? desc->serverName : desc->host;
    PrNetAddress address;
    bool isAddress = prNetAddressParse(name, &address);
    jstring javaName = prAndroidStringTo(env, name);
    jobjectArray protocols = env->NewObjectArray(jsize(desc->protocolCount), tls->string, nullptr);
    if (prAndroidJavaThrew(env) || javaName == nullptr)
        return nullptr;
    for (uint32_t i = 0; i < desc->protocolCount; ++i) {
        PR_ASSERT(desc->protocols[i].size != 0 && desc->protocols[i].size <= 255);
        jstring protocol = prAndroidStringTo(env, desc->protocols[i]);
        env->SetObjectArrayElement(protocols, jsize(i), protocol);
        env->DeleteLocalRef(protocol);
    }
    jobjectArray anchors = prAndroidByteArraysTo(env, desc->anchors, desc->anchorCount);
    jobject buffer = env->NewDirectByteBuffer(incoming, kRecordBytes);
    if (prAndroidJavaThrew(env) || anchors == nullptr)
        return nullptr;
    jobject engine = env->NewObject(tls->type, tls->create, javaName, jboolean(isAddress), protocols, anchors, buffer,
        tls->outgoingBuffer, tls->plainBuffer);
    return prAndroidJavaThrew(env) ? nullptr : engine;
}

PrStatus checkTls(PrTls* base, const PrTlsSessionDesc* desc) {
    AndroidTls* tls = static_cast<AndroidTls*>(base);
    JNIEnv* env = loopEnv();
    if (env->PushLocalFrame(kLocalReferences) != 0) {
        prAndroidJavaThrew(env);
        return PrStatus_InvalidState;
    }
    // The engine takes no step, so nothing is read from its buffer.
    bool made = makeEngine(env, tls, desc, tls->plain) != nullptr;
    env->PopLocalFrame(nullptr);
    return made ? PrStatus_Ok : PrStatus_InvalidData;
}

PrStatus connectTls(PrTls* base, const PrTlsSessionDesc* desc, PrTlsSession* PR_NULLABLE* PR_NONNULL out) {
    AndroidTls* tls = static_cast<AndroidTls*>(base);
    JNIEnv* env = loopEnv();
    Session* session = allocZeroed<Session>();
    session->engine = &kEngine;
    session->net = tls->net;
    session->tls = tls;
    session->event = desc->event;
    session->context = desc->context;
    session->stream.destroyFn = destroySession;
    session->stream.setEventFn = tlsSharedSetEvent;
    session->stream.readFn = tlsSharedRead;
    session->stream.writeFn = writeSession;
    session->stream.finishFn = tlsSharedFinish;
    session->stream.queuedFn = tlsSharedQueued;
    session->stream.errorFn = tlsSharedError;
    session->infoFn = tlsSharedInfo;
    if (env->PushLocalFrame(kLocalReferences) == 0) {
        jobject engine = makeEngine(env, tls, desc, session->incoming);
        session->java = engine != nullptr ? env->NewGlobalRef(engine) : nullptr;
        env->PopLocalFrame(nullptr);
    }
    prAndroidJavaThrew(env);
    if (session->java == nullptr) {
        freeSession(session);
        return PrStatus_InvalidData;
    }
    if (desc->transport != nullptr) {
        session->transport = desc->transport;
        prNetStreamSetEvent(desc->transport, tlsSharedTransportEvent, session);
    } else {
        PrNetConnectDesc connect{
            .host = desc->host,
            .port = desc->port,
            .event = tlsSharedTransportEvent,
            .context = session,
        };
        PrStatus status = prNetConnect(tls->net, &connect, &session->transport);
        if (status != PrStatus_Ok) {
            freeSession(session);
            return status;
        }
    }
    // The client's first flight is written now, and the transport queues it until it opens.
    Did did = finishCall(env, session, env->CallIntMethod(session->java, tls->start));
    while ((did & Did_Again) != 0)
        did = finishCall(env, session, env->CallIntMethod(session->java, tls->step, 0, 0));
    if ((did & Did_Failed) != 0)
        tlsSharedFailLater(session, PrNetError_Protocol, PrTlsFailure_Handshake);
    *out = session;
    return PrStatus_Ok;
}

// Returns a global reference to a ByteBuffer over the kRecordBytes at `memory`, or null without memory.
jobject PR_NULLABLE makeBuffer(JNIEnv* env, uint8_t* memory) {
    jobject buffer = env->NewDirectByteBuffer(memory, kRecordBytes);
    if (buffer == nullptr)
        return nullptr;
    jobject held = env->NewGlobalRef(buffer);
    env->DeleteLocalRef(buffer);
    return held;
}

// Finds what the source calls in Java. Returns false if the package lacks it.
bool findJava(JNIEnv* env, AndroidTls* tls) {
    jclass type = prAndroidJavaClass(env, "org.prax.tls.TlsEngine");
    if (type == nullptr)
        return false;
    tls->type = static_cast<jclass>(env->NewGlobalRef(type));
    env->DeleteLocalRef(type);
    jclass string = env->FindClass("java/lang/String");
    tls->string = static_cast<jclass>(env->NewGlobalRef(string));
    env->DeleteLocalRef(string);
    tls->create = env->GetMethodID(tls->type, "<init>", "(Ljava/lang/String;Z[Ljava/lang/String;[[B"
        "Ljava/nio/ByteBuffer;Ljava/nio/ByteBuffer;Ljava/nio/ByteBuffer;)V");
    tls->start = env->GetMethodID(tls->type, "start", "()I");
    tls->step = env->GetMethodID(tls->type, "step", "(II)I");
    tls->write = env->GetMethodID(tls->type, "write", "(I)I");
    tls->close = env->GetMethodID(tls->type, "close", "()V");
    tls->isTls13 = env->GetMethodID(tls->type, "isTls13", "()Z");
    tls->protocol = env->GetMethodID(tls->type, "protocol", "()Ljava/lang/String;");
    tls->consumed = env->GetFieldID(tls->type, "consumed", "I");
    tls->sent = env->GetFieldID(tls->type, "sent", "I");
    tls->received = env->GetFieldID(tls->type, "received", "I");
    tls->failure = env->GetFieldID(tls->type, "failure", "I");
    tls->outgoingBuffer = makeBuffer(env, tls->outgoing);
    tls->plainBuffer = makeBuffer(env, tls->plain);
    return !prAndroidJavaThrew(env) && tls->outgoingBuffer != nullptr && tls->plainBuffer != nullptr;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrTls* PR_NULLABLE prTlsAndroidCreate(PrNet* net) {
    JNIEnv* env = prAndroidJavaEnv();
    if (env == nullptr)
        return nullptr;
    AndroidTls* tls = allocZeroed<AndroidTls>();
    tls->net = net;
    tls->destroyFn = destroyTls;
    tls->connectFn = connectTls;
    tls->checkFn = checkTls;
    if (!findJava(env, tls)) {
        freeTls(env, tls);
        return nullptr;
    }
    return tls;
}
