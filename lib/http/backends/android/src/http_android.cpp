// HTTP exchanges by Android's own client (http_android.h). The class org.prax.http.HttpConnection makes the calls of an
// exchange's connection, which block, on a thread that the exchange starts, and this file passes what they return to
// the loop.

#include "pr/http_android.h"

#include "pr/alloc.h"
#include "pr/android_java.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/http_backend.h"
#include "pr/mem.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/thread.h"
#include "pr/url.h"

#include "http/backends/shared/src/http_shared_request.h"

namespace pr_impl {

namespace {

// The most content bytes that an exchange holds that arrived and were not read. Its thread reads no more until the
// client makes room.
constexpr uint32_t kBodyMaxBytes = 256 * 1024;

// The bytes of a request's content that its thread hands to Java at a time, each of which shows that the exchange goes
// on.
constexpr uint32_t kWriteBytes = 64 * 1024;

constexpr uint32_t kDefaultExchangesPerOrigin = 6;
constexpr uint32_t kDefaultTotalExchanges = 64;
constexpr double kDefaultTimeoutMilliseconds = 30000;

// The local references that a call into Java makes at most, but for the elements of its arrays.
constexpr jint kLocalReferences = 16;

// The methods that the system sends, by whether a request of the method may have content.
constexpr PrStringView kContentMethods[] = {"POST", "PUT", "PATCH", "DELETE", "OPTIONS"};
constexpr PrStringView kPlainMethods[] = {"GET", "HEAD", "TRACE"};

struct Exchange;

// A source. Its owner, each exchange and its posted pump hold a reference, and the last to let go frees it, since an
// exchange's thread, which calls Java by the source's identifiers, may outlive its owner. The loop uses the rest.
struct AndroidHttp : PrHttp {
    Atomic<uint32_t> references;
    jobject source;                 // HttpSource, a global reference
    jclass connection;              // HttpConnection, a global reference
    jclass string;                  // java.lang.String, a global reference
    jmethodID create;
    jmethodID write;
    jmethodID respond;
    jmethodID hasContent;
    jmethodID read;
    jmethodID cancel;
    jfieldID content;
    jfieldID status;
    jfieldID http2;
    jfieldID error;
    uint32_t perOrigin;
    uint32_t total;
    double timeout;
    RawArray<Exchange*> queue;      // exchanges waiting to start, in the order they were made
    RawArray<Exchange*> running;    // exchanges whose thread runs, and that have not ended
    bool pumpPosted;
    bool dead;
};

// A header field of the response.
struct Field {
    PrRawString name;
    PrRawString value;
};

// An exchange. Its owner, its thread and its posted notice hold a reference each, and the last to let go frees it.
struct Exchange : PrHttpExchange {
    AndroidHttp* http;
    Atomic<uint32_t> references;

    // Set before the thread starts.
    jobject PR_NULLABLE java;       // HttpConnection, a global reference
    PrRawString origin;
    PrRawString body;
    bool sendsBody;

    // The response's head, which the thread writes before it sets `responded`.
    uint16_t status;
    bool http2;
    RawArray<Field> fields;

    // What the thread and the loop share.
    PrMutex mutex;
    PrCondition room;               // `content` has room, or the exchange was abandoned
    RawArray<uint8_t> content;      // content that arrived, from `contentStart`
    uint32_t contentStart;
    PrNetError failure;             // why the thread failed
    bool noticePosted;
    bool responded;
    bool arrived;                   // content arrived while none was waiting to be read
    bool ended;                     // the thread is done, with the content or for `failure`
    bool abandoned;                 // the client, or the time, is through with the exchange

    // What the loop uses.
    PrHttpExchangeFn PR_NULLABLE event;
    void* PR_NULLABLE context;
    PrNetTimer* PR_NULLABLE timer;  // fires once the exchange waited on the server too long
    PrNetError error;
    bool delivered;                 // Response was delivered
    bool finished;                  // End or Fail was
    bool dead;
};

// The environment of a thread. A source exists only in a process with a virtual machine, so there is one.
JNIEnv* threadEnv() {
    JNIEnv* env = prAndroidJavaEnv();
    PR_ASSERT(env != nullptr);
    return env;
}

void releaseHttp(AndroidHttp* http) {
    if (http->references.fetchSub(1) != 1)
        return;
    JNIEnv* env = threadEnv();
    const jobject references[] = {http->source, http->connection, http->string};
    for (jobject reference : references) {
        if (reference != nullptr)
            env->DeleteGlobalRef(reference);
    }
    http->queue.reset();
    http->running.reset();
    prMemoryFree(http);
}

void releaseExchange(Exchange* exchange) {
    if (exchange->references.fetchSub(1) != 1)
        return;
    if (exchange->java != nullptr)
        threadEnv()->DeleteGlobalRef(exchange->java);
    for (uint32_t i = 0; i < exchange->fields.count; ++i) {
        prRawStringReset(&exchange->fields.data[i].name);
        prRawStringReset(&exchange->fields.data[i].value);
    }
    exchange->fields.reset();
    exchange->content.reset();
    prRawStringReset(&exchange->origin);
    prRawStringReset(&exchange->body);
    prConditionReset(&exchange->room);
    prMutexReset(&exchange->mutex);
    releaseHttp(exchange->http);
    prMemoryFree(exchange);
}

// The exchange's thread

void notice(void* PR_NULLABLE context);

// Tells the loop, with the exchange's mutex held, that the exchange went on. An abandoned exchange tells it nothing,
// since the network may be gone.
void tellLoop(Exchange* exchange) {
    if (exchange->abandoned || exchange->noticePosted)
        return;
    exchange->noticePosted = true;
    exchange->references.fetchAdd(1);
    prNetPost(exchange->http->net, notice, exchange);
}

// Returns why the connection's last call failed.
PrNetError errorOf(JNIEnv* env, const Exchange* exchange) {
    if (prAndroidJavaThrew(env))
        return PrNetError_Io;
    int error = env->GetIntField(exchange->java, exchange->http->error);
    return error != 0 ? PrNetError(error) : PrNetError(PrNetError_Io);
}

// Sends the request's content. Returns false on failure.
bool sendBody(JNIEnv* env, Exchange* exchange) {
    PrStringView body = prRawStringView(&exchange->body);
    // Java only reads the bytes. A request may have content of no bytes, as a POST does.
    static uint8_t none;
    uint8_t* bytes = body.size != 0 ? reinterpret_cast<uint8_t*>(const_cast<char*>(body.data)) : &none;
    jobject buffer = env->NewDirectByteBuffer(bytes, jlong(body.size));
    bool sent = buffer != nullptr;
    uint32_t start = 0;
    do {
        uint32_t end = body.size - start < kWriteBytes ? uint32_t(body.size) : start + kWriteBytes;
        sent = sent && env->CallBooleanMethod(exchange->java, exchange->http->write, buffer, jint(start), jint(end));
        sent = sent && !env->ExceptionCheck();
        start = end;
        prMutexLock(&exchange->mutex);
        tellLoop(exchange);
        prMutexUnlock(&exchange->mutex);
    } while (sent && start != body.size);
    env->DeleteLocalRef(buffer);
    return sent;
}

// Waits for the response's head, and copies it. Returns false on failure.
bool receiveHead(JNIEnv* env, Exchange* exchange) {
    const AndroidHttp* http = exchange->http;
    jobjectArray fields = static_cast<jobjectArray>(env->CallObjectMethod(exchange->java, http->respond));
    if (env->ExceptionCheck() || fields == nullptr)
        return false;
    jsize count = env->GetArrayLength(fields);
    for (jsize i = 0; i + 1 < count; i += 2) {
        jstring name = static_cast<jstring>(env->GetObjectArrayElement(fields, i));
        jstring value = static_cast<jstring>(env->GetObjectArrayElement(fields, i + 1));
        exchange->fields.push(Field{prAndroidStringFrom(env, name), prAndroidStringFrom(env, value)});
        env->DeleteLocalRef(name);
        env->DeleteLocalRef(value);
    }
    env->DeleteLocalRef(fields);
    exchange->status = uint16_t(env->GetIntField(exchange->java, http->status));
    exchange->http2 = env->GetBooleanField(exchange->java, http->http2);
    prMutexLock(&exchange->mutex);
    exchange->responded = true;
    tellLoop(exchange);
    prMutexUnlock(&exchange->mutex);
    return true;
}

// Reads the response's content, as far as the client makes room for it. Returns false on failure.
bool receiveContent(JNIEnv* env, Exchange* exchange) {
    const AndroidHttp* http = exchange->http;
    if (!env->CallBooleanMethod(exchange->java, http->hasContent))
        return true;
    jbyteArray chunk = static_cast<jbyteArray>(env->GetObjectField(exchange->java, http->content));
    int size = 0;
    for (;;) {
        prMutexLock(&exchange->mutex);
        while (!exchange->abandoned && exchange->content.count - exchange->contentStart >= kBodyMaxBytes)
            prConditionWait(&exchange->room, &exchange->mutex);
        bool abandoned = exchange->abandoned;
        prMutexUnlock(&exchange->mutex);
        size = abandoned ? 0 : env->CallIntMethod(exchange->java, http->read);
        if (env->ExceptionCheck())
            size = -1;
        if (size <= 0)
            break;
        prMutexLock(&exchange->mutex);
        if (exchange->contentStart == exchange->content.count) {
            exchange->content.clear();
            exchange->contentStart = 0;
            exchange->arrived = true;
        }
        uint32_t at = exchange->content.count;
        exchange->content.resize(at + uint32_t(size));
        env->GetByteArrayRegion(chunk, 0, size, reinterpret_cast<jbyte*>(exchange->content.data + at));
        tellLoop(exchange);
        prMutexUnlock(&exchange->mutex);
    }
    env->DeleteLocalRef(chunk);
    return size == 0;
}

void run(void* PR_NULLABLE context) {
    Exchange* exchange = static_cast<Exchange*>(context);
    JNIEnv* env = threadEnv();
    bool completed = (!exchange->sendsBody || sendBody(env, exchange)) && receiveHead(env, exchange) &&
        receiveContent(env, exchange);
    PrNetError failure = completed ? PrNetError(PrNetError_None) : errorOf(env, exchange);
    prMutexLock(&exchange->mutex);
    exchange->failure = failure;
    exchange->ended = true;
    tellLoop(exchange);
    prMutexUnlock(&exchange->mutex);
    releaseExchange(exchange);
}

// The loop

void pump(void* PR_NULLABLE context);

void schedulePump(AndroidHttp* http) {
    if (http->pumpPosted || http->queue.count == 0)
        return;
    http->pumpPosted = true;
    http->references.fetchAdd(1);
    prNetPost(http->net, pump, http);
}

void deliver(Exchange* exchange, PrHttpEvent event) {
    if (!exchange->dead && exchange->event != nullptr)
        exchange->event(exchange->context, exchange, event);
}

// Tells the exchange's thread that nothing waits for it, and ends what it waits for.
void abandon(Exchange* exchange) {
    prMutexLock(&exchange->mutex);
    bool running = !exchange->abandoned && !exchange->ended;
    exchange->abandoned = true;
    prConditionSignal(&exchange->room);
    prMutexUnlock(&exchange->mutex);
    if (!running)
        return;
    JNIEnv* env = threadEnv();
    env->CallVoidMethod(exchange->java, exchange->http->cancel);
    prAndroidJavaThrew(env);
}

// Leaves the exchange's place to one that waits.
void leave(Exchange* exchange) {
    AndroidHttp* http = exchange->http;
    prNetTimerDestroy(exchange->timer);
    exchange->timer = nullptr;
    http->running.removeFirst(exchange);
    schedulePump(http);
}

void finish(Exchange* exchange, PrNetError error) {
    exchange->finished = true;
    exchange->error = error;
    leave(exchange);
    deliver(exchange, error != PrNetError_None ? PrHttpEvent_Fail : PrHttpEvent_End);
}

// Delivers what the exchange's thread did since the last notice.
void notice(void* PR_NULLABLE context) {
    Exchange* exchange = static_cast<Exchange*>(context);
    prMutexLock(&exchange->mutex);
    exchange->noticePosted = false;
    bool responded = exchange->responded;
    bool arrived = exchange->arrived;
    bool ended = exchange->ended;
    PrNetError failure = exchange->failure;
    exchange->arrived = false;
    prMutexUnlock(&exchange->mutex);
    // The notice's reference holds the exchange through its events, which may destroy it.
    if (!exchange->dead && !exchange->finished) {
        prNetTimerSet(exchange->timer, exchange->http->timeout);
        if (responded && !exchange->delivered) {
            exchange->delivered = true;
            deliver(exchange, PrHttpEvent_Response);
        }
        if (arrived)
            deliver(exchange, PrHttpEvent_Readable);
        if (ended && !exchange->dead)
            finish(exchange, failure);
    }
    releaseExchange(exchange);
}

// Fails the exchange once it waited on the server too long. An exchange whose client leaves its content unread is not
// waiting on the server, and its time starts again.
void silent(void* PR_NULLABLE context) {
    Exchange* exchange = static_cast<Exchange*>(context);
    prMutexLock(&exchange->mutex);
    bool waits = !exchange->noticePosted && exchange->content.count - exchange->contentStart < kBodyMaxBytes;
    prMutexUnlock(&exchange->mutex);
    if (!waits) {
        prNetTimerSet(exchange->timer, exchange->http->timeout);
        return;
    }
    exchange->references.fetchAdd(1);
    abandon(exchange);
    finish(exchange, PrNetError_TimedOut);
    releaseExchange(exchange);
}

// Starts the exchanges that the source's limits leave room for, in the order they were made.
void pump(void* PR_NULLABLE context) {
    AndroidHttp* http = static_cast<AndroidHttp*>(context);
    http->pumpPosted = false;
    for (uint32_t i = 0; !http->dead && i < http->queue.count && http->running.count < http->total;) {
        Exchange* exchange = http->queue.data[i];
        uint32_t running = 0;
        for (uint32_t k = 0; k < http->running.count; ++k) {
            if (prRawStringView(&http->running.data[k]->origin) == prRawStringView(&exchange->origin))
                ++running;
        }
        if (running >= http->perOrigin) {
            ++i;
            continue;
        }
        http->queue.erase(i);
        http->running.push(exchange);
        exchange->timer = prNetTimerCreate(http->net, silent, exchange);
        prNetTimerSet(exchange->timer, http->timeout);
        exchange->references.fetchAdd(1);
        PrThread thread;
        prThreadStart(&thread, run, exchange);
        prThreadDetach(&thread);
    }
    releaseHttp(http);
}

// Exchange functions

void destroyExchange(PrHttpExchange* handle) {
    Exchange* exchange = static_cast<Exchange*>(handle);
    PR_ASSERT(!exchange->dead);
    exchange->dead = true;
    if (exchange->timer != nullptr) {
        abandon(exchange);
        leave(exchange);
    } else if (!exchange->finished) {
        exchange->http->queue.removeFirst(exchange);
    }
    releaseExchange(exchange);
}

uint16_t exchangeStatus(const PrHttpExchange* handle) {
    const Exchange* exchange = static_cast<const Exchange*>(handle);
    return exchange->delivered ? exchange->status : 0;
}

uint32_t exchangeHeaderCount(const PrHttpExchange* handle) {
    const Exchange* exchange = static_cast<const Exchange*>(handle);
    return exchange->delivered ? exchange->fields.count : 0;
}

PrHttpHeader exchangeHeader(const PrHttpExchange* handle, uint32_t index) {
    const Field& field = static_cast<const Exchange*>(handle)->fields.data[index];
    return PrHttpHeader{prRawStringView(&field.name), prRawStringView(&field.value)};
}

size_t exchangeRead(PrHttpExchange* handle, uint8_t* output, size_t capacity) {
    Exchange* exchange = static_cast<Exchange*>(handle);
    prMutexLock(&exchange->mutex);
    uint32_t available = exchange->content.count - exchange->contentStart;
    uint32_t taken = capacity < available ? uint32_t(capacity) : available;
    prMemCopy(output, exchange->content.data + exchange->contentStart, taken);
    exchange->contentStart += taken;
    bool resumed = available >= kBodyMaxBytes && available - taken < kBodyMaxBytes;
    if (resumed)
        prConditionSignal(&exchange->room);
    prMutexUnlock(&exchange->mutex);
    // From here on, the exchange waits on the server again.
    if (resumed && exchange->timer != nullptr)
        prNetTimerSet(exchange->timer, exchange->http->timeout);
    return taken;
}

PrNetError exchangeError(const PrHttpExchange* handle) {
    return static_cast<const Exchange*>(handle)->error;
}

PrStringView exchangeProtocol(const PrHttpExchange* handle) {
    const Exchange* exchange = static_cast<const Exchange*>(handle);
    if (exchange->delivered && exchange->http2)
        return "h2";
    return "http/1.1";
}

// Source functions

// Returns whether the system sends a request of `method`, and sets `*hasBody` to whether it has content, if of no
// bytes, as `size` bytes of content give it.
bool methodIsSent(PrStringView method, size_t size, bool* hasBody) {
    for (PrStringView sent : kContentMethods) {
        if (method == sent) {
            *hasBody = size != 0 || method == "POST" || method == "PUT" || method == "PATCH";
            return size <= INT32_MAX;
        }
    }
    *hasBody = false;
    for (PrStringView sent : kPlainMethods) {
        if (method == sent)
            return size == 0;
    }
    return false;
}

// Returns an HttpConnection, a local reference in the caller's frame, that sends the request of `desc`, or null for one
// that Java rejects.
jobject PR_NULLABLE makeConnection(JNIEnv* env, const AndroidHttp* http, const PrHttpRequestDesc* desc,
        const PrUrl* url, PrStringView origin, bool hasBody) {
    PrTextBuffer address{};
    prTextBufferAppend(&address, origin);
    prTextBufferAppend(&address, prUrlPath(url));
    PrStringView query = prUrlQuery(url);
    if (query.data != nullptr) {
        prTextBufferAppendChar(&address, '?');
        prTextBufferAppend(&address, query);
    }
    jstring javaUrl = prAndroidStringTo(env, prTextBufferView(&address));
    prTextBufferReset(&address);
    jstring method = prAndroidStringTo(env, httpSharedRequestMethod(desc));
    uint32_t count = 0;
    for (uint32_t i = 0; i < desc->headerCount; ++i)
        count += httpSharedFieldIsFraming(desc->headers[i].name) ? 0 : 1;
    jobjectArray fields = env->NewObjectArray(jsize(count * 2), http->string, nullptr);
    if (prAndroidJavaThrew(env) || javaUrl == nullptr || method == nullptr)
        return nullptr;
    jsize at = 0;
    for (uint32_t i = 0; i < desc->headerCount; ++i) {
        if (httpSharedFieldIsFraming(desc->headers[i].name))
            continue;
        const PrStringView texts[] = {desc->headers[i].name, desc->headers[i].value};
        for (PrStringView text : texts) {
            // A null view is a value of no text.
            jstring string = prAndroidStringTo(env, text.data != nullptr ? text : "");
            if (prAndroidJavaThrew(env) || string == nullptr)
                return nullptr;
            env->SetObjectArrayElement(fields, at++, string);
            env->DeleteLocalRef(string);
        }
    }
    jobject connection = env->NewObject(http->connection, http->create, http->source, javaUrl, method, fields,
        hasBody ? jint(desc->body.size) : -1);
    return prAndroidJavaThrew(env) ? nullptr : connection;
}

PrStatus createExchange(PrHttp* base, const PrHttpRequestDesc* desc, PrHttpExchange* PR_NULLABLE* PR_NONNULL out) {
    AndroidHttp* http = static_cast<AndroidHttp*>(base);
    PrUrl* url = nullptr;
    PrStatus status = httpSharedRequestCheck(desc, &url);
    if (url == nullptr)
        return status;
    bool hasBody = false;
    if (!methodIsSent(httpSharedRequestMethod(desc), desc->body.size, &hasBody)) {
        prUrlDestroy(url);
        return PrStatus_NotSupported;
    }
    PrRawString origin = prUrlOrigin(url);
    JNIEnv* env = threadEnv();
    jobject java = nullptr;
    if (env->PushLocalFrame(kLocalReferences) == 0) {
        jobject connection = makeConnection(env, http, desc, url, prRawStringView(&origin), hasBody);
        java = connection != nullptr ? env->NewGlobalRef(connection) : nullptr;
        env->PopLocalFrame(nullptr);
    }
    prAndroidJavaThrew(env);
    prUrlDestroy(url);
    if (java == nullptr) {
        prRawStringReset(&origin);
        return PrStatus_InvalidData;
    }
    Exchange* exchange = allocZeroed<Exchange>();
    exchange->destroyFn = destroyExchange;
    exchange->statusFn = exchangeStatus;
    exchange->headerCountFn = exchangeHeaderCount;
    exchange->headerFn = exchangeHeader;
    exchange->readFn = exchangeRead;
    exchange->errorFn = exchangeError;
    exchange->protocolFn = exchangeProtocol;
    exchange->http = http;
    http->references.fetchAdd(1);
    exchange->references.store(1);
    exchange->java = java;
    exchange->origin = origin;
    exchange->sendsBody = hasBody;
    exchange->body = prRawStringCopy(prStringFromBytes(desc->body));
    exchange->event = desc->event;
    exchange->context = desc->context;
    prMutexInit(&exchange->mutex);
    prConditionInit(&exchange->room);
    http->queue.push(exchange);
    schedulePump(http);
    *out = exchange;
    return PrStatus_Ok;
}

// The pump leaves in the queue only the exchanges that the limits hold back. Until a posted pump runs, the queue may
// hold exchanges that it will start.
uint32_t waitingCount(const PrHttp* source) {
    const AndroidHttp* http = static_cast<const AndroidHttp*>(source);
    return http->pumpPosted ? 0 : http->queue.count;
}

void destroyHttp(PrHttp* base) {
    AndroidHttp* http = static_cast<AndroidHttp*>(base);
    PR_ASSERT(http->queue.count == 0 && http->running.count == 0);
    http->dead = true;
    releaseHttp(http);
}

// Returns a global reference in place of the local reference `object`.
template <typename T>
T PR_NULLABLE globalOf(JNIEnv* env, T PR_NULLABLE object) {
    if (object == nullptr)
        return nullptr;
    T held = static_cast<T>(env->NewGlobalRef(object));
    env->DeleteLocalRef(object);
    return held;
}

// Finds what the source calls in Java, and makes its HttpSource. Returns false if the package lacks the classes, or for
// an anchor that is no certificate.
bool findJava(JNIEnv* env, AndroidHttp* http, const PrHttpDesc* desc) {
    http->connection = globalOf(env, prAndroidJavaClass(env, "org.prax.http.HttpConnection"));
    http->string = globalOf(env, env->FindClass("java/lang/String"));
    jclass type = prAndroidJavaClass(env, "org.prax.http.HttpSource");
    if (http->connection == nullptr || type == nullptr)
        return false;
    http->create = env->GetMethodID(http->connection, "<init>",
        "(Lorg/prax/http/HttpSource;Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;I)V");
    http->write = env->GetMethodID(http->connection, "write", "(Ljava/nio/ByteBuffer;II)Z");
    http->respond = env->GetMethodID(http->connection, "respond", "()[Ljava/lang/String;");
    http->hasContent = env->GetMethodID(http->connection, "hasContent", "()Z");
    http->read = env->GetMethodID(http->connection, "read", "()I");
    http->cancel = env->GetMethodID(http->connection, "cancel", "()V");
    http->content = env->GetFieldID(http->connection, "content", "[B");
    http->status = env->GetFieldID(http->connection, "status", "I");
    http->http2 = env->GetFieldID(http->connection, "http2", "Z");
    http->error = env->GetFieldID(http->connection, "error", "I");
    jmethodID create = env->GetMethodID(type, "<init>", "([[BI)V");
    jobjectArray anchors = prAndroidByteArraysTo(env, desc->anchors, desc->anchorCount);
    if (prAndroidJavaThrew(env) || anchors == nullptr)
        return false;
    jint timeout = http->timeout < INT32_MAX ? jint(http->timeout) : INT32_MAX;
    jobject source = env->NewObject(type, create, anchors, timeout != 0 ? timeout : 1);
    if (prAndroidJavaThrew(env))
        return false;
    http->source = globalOf(env, source);
    env->DeleteLocalRef(anchors);
    env->DeleteLocalRef(type);
    return true;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// HttpConnection names an error by its value.
static_assert(PrNetError_NameNotResolved == 1 && PrNetError_Refused == 2 && PrNetError_Unreachable == 3 &&
    PrNetError_TimedOut == 4 && PrNetError_Reset == 5 && PrNetError_Protocol == 6 && PrNetError_Blocked == 7 &&
    PrNetError_Io == 8);

PrHttp* PR_NULLABLE prHttpAndroidCreate(const PrHttpDesc* desc) {
    JNIEnv* env = prAndroidJavaEnv();
    if (env == nullptr || desc->hostRuleCount != 0 || desc->publicOnly)
        return nullptr;
    AndroidHttp* http = allocZeroed<AndroidHttp>();
    http->net = desc->net;
    http->destroyFn = destroyHttp;
    http->exchangeCreateFn = createExchange;
    http->waitingCountFn = waitingCount;
    http->references.store(1);
    http->perOrigin = desc->connectionsPerOrigin != 0 ? desc->connectionsPerOrigin : kDefaultExchangesPerOrigin;
    http->total = desc->totalConnections != 0 ? desc->totalConnections : kDefaultTotalExchanges;
    http->timeout = desc->timeout > 0 ? desc->timeout : kDefaultTimeoutMilliseconds;
    if (!findJava(env, http, desc)) {
        releaseHttp(http);
        return nullptr;
    }
    return http;
}
