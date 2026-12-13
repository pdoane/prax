// The DNS-over-HTTPS resolver (dns_https.h).

#include "pr/dns_https.h"

#include "pr/alloc.h"
#include "pr/dns_backend.h"
#include "pr/net.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"

#include "dns/backends/shared/src/dns_shared_message.h"

namespace pr_impl {

namespace {

// The largest response message accepted from a server.
constexpr size_t kMaxMessage = 65535;

struct HttpsResolver : PrDnsResolver {
    PrNet* net;
    PrHttp* http;
    PrRawString url;
};

// A query: its message, the HTTP exchange that carries it, and the received answer. A query answered without an
// exchange posts its answer to the loop. If the query is destroyed while that post is pending, the post frees it.
struct HttpsQuery : PrDnsQuery {
    HttpsResolver* resolver;
    PrRawString name;
    PrDnsType type;
    PrDnsAnswerFn answer;
    void* PR_NULLABLE context;
    RawArray<uint8_t> message;
    PrHttpExchange* PR_NULLABLE exchange;
    RawArray<uint8_t> response;
    PrDnsError posted;          // the error of an answer pending on the loop
    bool posting;
    bool abandoned;             // destroyed while its post is pending
};

void freeQuery(HttpsQuery* query) {
    prHttpExchangeDestroy(query->exchange);
    prRawStringReset(&query->name);
    query->message.reset();
    query->response.reset();
    prMemoryFree(query);
}

void destroyQuery(PrDnsQuery* base) {
    HttpsQuery* query = static_cast<HttpsQuery*>(base);
    if (query->posting) {
        query->abandoned = true;
        return;
    }
    freeQuery(query);
}

// Delivers a posted answer that has no records.
void deliverPosted(void* PR_NULLABLE context) {
    HttpsQuery* query = static_cast<HttpsQuery*>(context);
    query->posting = false;
    if (query->abandoned) {
        freeQuery(query);
        return;
    }
    PrDnsAnswer answer{.error = query->posted};
    query->answer(query->context, query, &answer);
}

void post(HttpsQuery* query, PrDnsError error) {
    query->posted = error;
    query->posting = true;
    prNetPost(query->resolver->net, deliverPosted, query);
}

// Delivers the answer from a finished exchange. The callback may destroy the query.
void deliver(HttpsQuery* query, PrDnsError error) {
    prHttpExchangeDestroy(query->exchange);
    query->exchange = nullptr;
    DnsReply answer{};
    answer.error = error;
    if (error == PrDnsError_None) {
        dnsMessageRead(PrByteView{query->response.data, query->response.count}, prRawStringView(&query->name),
            query->type, 0, &answer);
    }
    PrDnsAnswer view = answer.view();
    query->answer(query->context, query, &view);
    answer.reset();
}

void exchangeEvent(void* PR_NULLABLE context, PrHttpExchange* exchange, PrHttpEvent event) {
    HttpsQuery* query = static_cast<HttpsQuery*>(context);
    switch (event) {
        case PrHttpEvent_Response: {
            // Only a DNS message answers the query (RFC 8484 section 6), not a page that a server sends in its place.
            bool message = false;
            for (uint32_t i = 0; i < prHttpExchangeHeaderCount(exchange); ++i) {
                PrHttpHeader header = prHttpExchangeHeader(exchange, i);
                if (prAsciiEqualsFold(header.name, "content-type"))
                    message = prAsciiEqualsFold(prStringTrim(prStringHead(header.value,
                        prStringFindByte(header.value, ';'))), "application/dns-message");
            }
            if (prHttpExchangeStatus(exchange) != 200 || !message)
                deliver(query, PrDnsError_Server);
            return;
        }
        case PrHttpEvent_Readable:
        case PrHttpEvent_End: {
            uint8_t chunk[4096];
            for (size_t read; (read = prHttpExchangeRead(exchange, chunk, sizeof chunk)) != 0;) {
                if (query->response.count + read > kMaxMessage) {
                    deliver(query, PrDnsError_Malformed);
                    return;
                }
                query->response.append(chunk, uint32_t(read));
            }
            if (event == PrHttpEvent_End)
                deliver(query, PrDnsError_None);
            return;
        }
        case PrHttpEvent_Fail:
            deliver(query, PrDnsError_Network);
            return;
        default:
            return;
    }
}

void queryCreate(PrDnsResolver* base, const PrDnsQueryDesc* desc, PrDnsQuery* PR_NULLABLE* PR_NONNULL out) {
    HttpsResolver* resolver = static_cast<HttpsResolver*>(base);
    HttpsQuery* query = allocZeroed<HttpsQuery>();
    query->destroyFn = destroyQuery;
    query->resolver = resolver;
    query->name = prRawStringCopy(desc->name);
    query->type = desc->type;
    query->answer = desc->answer;
    query->context = desc->context;
    *out = query;
    // Use id zero, so that HTTP caches can serve identical queries from one entry (RFC 8484 section 4.1).
    if (!dnsMessageQuery(desc->name, desc->type, 0, &query->message)) {
        post(query, PrDnsError_InvalidName);
        return;
    }
    const PrHttpHeader headers[] = {{"Content-Type", "application/dns-message"}, {"Accept", "application/dns-message"}};
    PrHttpRequestDesc request{
        .method = "POST",
        .url = prRawStringView(&resolver->url),
        .headers = headers,
        .headerCount = 2,
        .body = PrByteView{query->message.data, query->message.count},
        .event = exchangeEvent,
        .context = query,
    };
    if (prHttpExchangeCreate(resolver->http, &request, &query->exchange) != PrStatus_Ok)
        post(query, PrDnsError_Network);
}

void destroyResolver(PrDnsResolver* base) {
    HttpsResolver* resolver = static_cast<HttpsResolver*>(base);
    prRawStringReset(&resolver->url);
    prMemoryFree(resolver);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrDnsResolver* prDnsHttpsCreate(const PrDnsHttpsDesc* desc) {
    HttpsResolver* resolver = allocZeroed<HttpsResolver>();
    resolver->destroyFn = destroyResolver;
    resolver->queryCreateFn = queryCreate;
    resolver->net = prHttpNet(desc->http);
    resolver->http = desc->http;
    resolver->url = prRawStringCopy(desc->url);
    return resolver;
}
