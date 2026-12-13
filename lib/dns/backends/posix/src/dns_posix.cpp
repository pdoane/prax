// The POSIX resolver (dns_posix.h).

#include "pr/dns_posix.h"

#include "pr/alloc.h"
#include "pr/dns_backend.h"
#include "pr/mutex.h"
#include "pr/random.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/thread.h"

#include "dns/backends/shared/src/dns_shared_message.h"

#include <arpa/nameser.h>
#include <netinet/in.h>
#include <resolv.h>

namespace pr_impl {

namespace {

// The largest DNS message that the resolver reads.
constexpr size_t kMaxMessage = 65535;

// The most threads that a resolver runs queries on, so that a name whose servers do not answer delays only its own
// query.
constexpr uint32_t kMaxWorkers = 4;

struct PosixQuery;

// A resolver: the threads that run queries, and the queries waiting for them. The threads are detached, so that a query
// that waits out the system resolver's timeouts never holds up destroying the resolver. Each holds a reference to the
// resolver, as its owner does until it destroys it, and the last to let go frees it. `mutex` guards the fields after
// it.
struct PosixResolver : PrDnsResolver {
    PrNet* net;
    PrMutex mutex;
    PrCondition waiting;
    RawArray<PosixQuery*> queue;
    uint32_t workers;
    uint32_t idle;                  // workers waiting for a query
    uint32_t references;
    bool stopping;                  // the owner destroyed the resolver, after every query, and may destroy `net`
};

// A query. A resolver's thread answers it and posts the answer to the loop. A query destroyed before its post runs is
// abandoned, and the thread or the post frees it.
struct PosixQuery : PrDnsQuery {
    PosixResolver* resolver;
    PrRawString name;
    PrDnsType type;
    PrDnsAnswerFn answer;
    void* PR_NULLABLE context;
    DnsReply result;
    bool abandoned;             // guarded by the resolver's mutex until the post runs
};

void freeQuery(PosixQuery* query) {
    prRawStringReset(&query->name);
    query->result.reset();
    prMemoryFree(query);
}

void deliver(void* PR_NULLABLE context) {
    PosixQuery* query = static_cast<PosixQuery*>(context);
    if (query->abandoned) {
        freeQuery(query);
        return;
    }
    // From here on, only the loop uses the query, which is freed when it is destroyed.
    query->resolver = nullptr;
    PrDnsAnswer answer = query->result.view();
    query->answer(query->context, query, &answer);
}

// Looks up the query's records, on the resolver's thread.
void ask(PosixQuery* query) {
    DnsReply& result = query->result;
    PrStringView name = prRawStringView(&query->name);
    char absolute[kDnsAbsoluteName];
    if (!dnsNameAbsolute(name, absolute)) {
        result.error = PrDnsError_InvalidName;
        result.finish();
        return;
    }
    struct __res_state state {};
    if (res_ninit(&state) != 0) {
        result.error = PrDnsError_Network;
        result.finish();
        return;
    }
    // The query goes out whole, and its answer is read as the other backends read theirs, so that a server's failure,
    // which res_nquery reports as it reports a timeout, reads as the server's (dnsMessageRead).
    uint16_t id = 0;
    prRandomBytes(&id, sizeof id);
    RawArray<uint8_t> asked;
    RawArray<uint8_t> message;
    message.resize(uint32_t(kMaxMessage));
    int size = -1;
    if (dnsMessageQuery(name, query->type, id, &asked))
        size = res_nsend(&state, asked.data, int(asked.count), message.data, int(message.count));
    if (size < 0) {
        result.error = PrDnsError_Network;
        result.finish();
    } else {
        dnsMessageRead(PrByteView{message.data, size_t(size)}, name, query->type, id, &result);
    }
    asked.reset();
#if defined(__APPLE__)
    // Apple's resolver allocates in res_ninit what only res_ndestroy frees.
    res_ndestroy(&state);
#else
    res_nclose(&state);
#endif
    message.reset();
}

// Drops a reference to the resolver, with its mutex held, and frees it if that was the last.
void release(PosixResolver* resolver) {
    bool last = --resolver->references == 0;
    prMutexUnlock(&resolver->mutex);
    if (!last)
        return;
    resolver->queue.reset();
    prConditionReset(&resolver->waiting);
    prMutexReset(&resolver->mutex);
    prMemoryFree(resolver);
}

// Answers queries until the resolver is destroyed. A query whose owner destroyed it is freed unanswered, and no answer
// is posted once the resolver is destroyed, since the loop may be gone.
void serve(void* PR_NULLABLE context) {
    PosixResolver* resolver = static_cast<PosixResolver*>(context);
    prMutexLock(&resolver->mutex);
    for (;;) {
        while (resolver->queue.count == 0 && !resolver->stopping) {
            ++resolver->idle;
            prConditionWait(&resolver->waiting, &resolver->mutex);
            --resolver->idle;
        }
        if (resolver->queue.count == 0)
            break;
        PosixQuery* query = resolver->queue.data[0];
        resolver->queue.erase(0);
        if (query->abandoned) {
            freeQuery(query);
            continue;
        }
        prMutexUnlock(&resolver->mutex);
        ask(query);
        prMutexLock(&resolver->mutex);
        if (query->abandoned)
            freeQuery(query);
        else
            prNetPost(resolver->net, deliver, query);
    }
    release(resolver);
}

void destroyQuery(PrDnsQuery* base) {
    PosixQuery* query = static_cast<PosixQuery*>(base);
    // A query whose post has run belongs to the loop. A query whose post is pending is freed by the post.
    if (query->resolver == nullptr) {
        freeQuery(query);
        return;
    }
    prMutexLock(&query->resolver->mutex);
    query->abandoned = true;
    prMutexUnlock(&query->resolver->mutex);
}

void queryCreate(PrDnsResolver* base, const PrDnsQueryDesc* desc, PrDnsQuery* PR_NULLABLE* PR_NONNULL out) {
    PosixResolver* resolver = static_cast<PosixResolver*>(base);
    PosixQuery* query = allocZeroed<PosixQuery>();
    query->destroyFn = destroyQuery;
    query->resolver = resolver;
    query->name = prRawStringCopy(desc->name);
    query->type = desc->type;
    query->answer = desc->answer;
    query->context = desc->context;
    *out = query;
    prMutexLock(&resolver->mutex);
    resolver->queue.push(query);
    if (resolver->idle == 0 && resolver->workers < kMaxWorkers) {
        ++resolver->workers;
        ++resolver->references;
        PrThread thread;
        prThreadStart(&thread, serve, resolver);
        prThreadDetach(&thread);
    }
    prConditionSignal(&resolver->waiting);
    prMutexUnlock(&resolver->mutex);
}

// Stops the threads, without waiting for them. Every query has been destroyed, so the threads free the queries that
// they hold, and the posts that are pending free theirs.
void destroyResolver(PrDnsResolver* base) {
    PosixResolver* resolver = static_cast<PosixResolver*>(base);
    prMutexLock(&resolver->mutex);
    resolver->stopping = true;
    prConditionBroadcast(&resolver->waiting);
    release(resolver);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrDnsResolver* PR_NULLABLE prDnsPosixCreate(PrNet* net) {
    if (!prThreadSupported())
        return nullptr;
    PosixResolver* resolver = allocZeroed<PosixResolver>();
    resolver->destroyFn = destroyResolver;
    resolver->queryCreateFn = queryCreate;
    resolver->net = net;
    resolver->references = 1;
    prMutexInit(&resolver->mutex);
    prConditionInit(&resolver->waiting);
    return resolver;
}
