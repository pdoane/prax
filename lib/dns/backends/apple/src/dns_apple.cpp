// The Apple platform resolver (dns_apple.h).

#include "pr/dns_apple.h"

#include "pr/alloc.h"
#include "pr/dns_backend.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"

#include "dns/backends/shared/src/dns_shared_message.h"

#include <dispatch/dispatch.h>
#include <dns_sd.h>

namespace pr_impl {

namespace {

constexpr uint16_t kClassIn = 1;

// A resolver: the serial dispatch queue on which its queries' replies arrive.
struct AppleResolver : PrDnsResolver {
    PrNet* net;
    dispatch_queue_t queue;
};

// A query. The service's replies arrive on the resolver's queue, which collects them in `result` until the last reply
// of a batch, and then posts the answer to the loop. The queue owns the fields after `service` until the post. A query
// destroyed before the post runs is abandoned, and the post frees it.
struct AppleQuery : PrDnsQuery {
    AppleResolver* resolver;
    PrDnsAnswerFn answer;
    void* PR_NULLABLE context;
    PrRawString name;
    PrDnsType type;
    DNSServiceRef PR_NULLABLE service;
    DnsReply result;
    bool answered;                  // a record of the type asked for arrived, not only CNAMEs on the way to it
    bool posted;
    bool abandoned;
};

void freeQuery(AppleQuery* query) {
    prRawStringReset(&query->name);
    query->result.reset();
    prMemoryFree(query);
}

void deliver(void* PR_NULLABLE context) {
    AppleQuery* query = static_cast<AppleQuery*>(context);
    if (query->abandoned) {
        freeQuery(query);
        return;
    }
    // From here on, only the loop uses the query.
    query->resolver = nullptr;
    PrDnsAnswer answer = query->result.view();
    query->answer(query->context, query, &answer);
}

// Stops the service and posts the answer to the loop. Called on the resolver's queue.
void finish(AppleQuery* query, PrDnsError error) {
    if (query->service != nullptr) {
        DNSServiceRefDeallocate(query->service);
        query->service = nullptr;
    }
    query->result.error = error;
    if (error != PrDnsError_None)
        query->result.reset();
    query->result.finish();
    query->posted = true;
    prNetPost(query->resolver->net, deliver, query);
}

void DNSSD_API reply(DNSServiceRef, DNSServiceFlags flags, uint32_t, DNSServiceErrorType error, const char* fullname,
        uint16_t type, uint16_t recordClass, uint16_t length, const void* data, uint32_t ttl, void* context) {
    AppleQuery* query = static_cast<AppleQuery*>(context);
    if (query->posted)
        return;
    switch (error) {
        case kDNSServiceErr_NoError:
            break;
        case kDNSServiceErr_NoSuchName:
            finish(query, PrDnsError_NoName);
            return;
        case kDNSServiceErr_NoSuchRecord:
            // The name has no records of this type: an answer with no records.
            if ((flags & kDNSServiceFlagsMoreComing) == 0)
                finish(query, PrDnsError_None);
            return;
        case kDNSServiceErr_Timeout:
            finish(query, PrDnsError_Network);
            return;
        default:
            finish(query, PrDnsError_Server);
            return;
    }
    bool asked = type == query->type || type == PrDnsType_Cname;
    if ((flags & kDNSServiceFlagsAdd) != 0 && recordClass == kClassIn && asked) {
        // The service gives the record's name in presentation form, and the data with names expanded. A record whose
        // name the text cannot express is left out, as the other backends leave it out.
        PrTextBuffer name{};
        if (dnsNamePresentationRead(fullname, &name)) {
            query->result.add(prTextBufferView(&name), type, ttl, PrByteView{static_cast<const uint8_t*>(data), length});
            query->answered = query->answered || type == query->type;
        }
        prTextBufferReset(&name);
    }
    // With intermediates, a CNAME may arrive in a batch of its own, before the service has looked up its target. The
    // answer waits for the target's records, or for the service to report that it has none, or to time out.
    if ((flags & kDNSServiceFlagsMoreComing) == 0 && (query->answered || query->type == PrDnsType_Cname))
        finish(query, PrDnsError_None);
}

// Starts the service for a query. Called on the resolver's queue.
void start(void* PR_NULLABLE context) {
    AppleQuery* query = static_cast<AppleQuery*>(context);
    if (query->abandoned)
        return;
    char absolute[kDnsAbsoluteName];
    dnsNameAbsolute(prRawStringView(&query->name), absolute);
    DNSServiceFlags flags = kDNSServiceFlagsReturnIntermediates | kDNSServiceFlagsTimeout;
    DNSServiceErrorType error = DNSServiceQueryRecord(&query->service, flags, kDNSServiceInterfaceIndexAny,
        absolute, query->type, kClassIn, reply, query);
    if (error == kDNSServiceErr_NoError)
        error = DNSServiceSetDispatchQueue(query->service, query->resolver->queue);
    if (error != kDNSServiceErr_NoError)
        finish(query, PrDnsError_Network);
}

// Stops the service of a destroyed query, and frees the query unless its post is pending, in which case the post frees
// it. Called on the resolver's queue.
void abandon(void* PR_NULLABLE context) {
    AppleQuery* query = static_cast<AppleQuery*>(context);
    query->abandoned = true;
    if (query->service != nullptr) {
        DNSServiceRefDeallocate(query->service);
        query->service = nullptr;
    }
}

void destroyQuery(PrDnsQuery* base) {
    AppleQuery* query = static_cast<AppleQuery*>(base);
    if (query->resolver == nullptr) {
        freeQuery(query);
        return;
    }
    // Once the queue has abandoned the query, it never touches it again. If the query has posted, the post frees it;
    // otherwise it will never post.
    dispatch_sync_f(query->resolver->queue, query, abandon);
    if (!query->posted)
        freeQuery(query);
}

void queryCreate(PrDnsResolver* base, const PrDnsQueryDesc* desc, PrDnsQuery* PR_NULLABLE* PR_NONNULL out) {
    AppleResolver* resolver = static_cast<AppleResolver*>(base);
    AppleQuery* query = allocZeroed<AppleQuery>();
    query->destroyFn = destroyQuery;
    query->resolver = resolver;
    query->answer = desc->answer;
    query->context = desc->context;
    query->type = desc->type;
    *out = query;
    if (!prDnsNameIsValid(desc->name)) {
        query->result.error = PrDnsError_InvalidName;
        query->result.finish();
        query->posted = true;
        prNetPost(resolver->net, deliver, query);
        return;
    }
    query->name = prRawStringCopy(desc->name);
    dispatch_async_f(resolver->queue, query, start);
}

void destroyResolver(PrDnsResolver* base) {
    AppleResolver* resolver = static_cast<AppleResolver*>(base);
    // Every query has been destroyed, so nothing more arrives on the queue.
    dispatch_release(resolver->queue);
    prMemoryFree(resolver);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrDnsResolver* prDnsAppleCreate(PrNet* net) {
    AppleResolver* resolver = allocZeroed<AppleResolver>();
    resolver->destroyFn = destroyResolver;
    resolver->queryCreateFn = queryCreate;
    resolver->net = net;
    resolver->queue = dispatch_queue_create("prax.dns", DISPATCH_QUEUE_SERIAL);
    return resolver;
}
