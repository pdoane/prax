// DNS: looking up the records of domain names (RFC 1035) through a resolver.
//
// A resolver is a backend interface: the platform's resolver, a DNS-over-HTTPS server (RFC 8484), or one that the host
// provides. A query asks for the records of one type at one name, and delivers its answer once, on the loop of the
// resolver's network (pr/net.h). A record's data is its RDATA in wire format, with any domain names in it expanded in
// full, so the readers here can parse it without the message that carried it.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A resolver, created by prDnsResolverCreate (pr/dns_select.h) or by a backend's constructor. Use it on its network's
// loop.
typedef struct PrDnsResolver PrDnsResolver;

// A pending query.
typedef struct PrDnsQuery PrDnsQuery;

// The record types that this header can parse. A query may ask for any type.
enum {
    PrDnsType_A = 1,
    PrDnsType_Cname = 5,
    PrDnsType_Txt = 16,
    PrDnsType_Aaaa = 28,
    PrDnsType_Srv = 33,
};
typedef uint16_t PrDnsType;

// Why a query returned no records.
enum {
    PrDnsError_None,            // the query succeeded, with records or without (NODATA)
    PrDnsError_NoName,          // the name does not exist (NXDOMAIN)
    PrDnsError_Server,          // the server failed or refused to answer (SERVFAIL, REFUSED)
    PrDnsError_Network,         // the resolver could not reach a server, or timed out
    PrDnsError_Malformed,       // the answer could not be parsed
    PrDnsError_InvalidName,     // the requested name is not a valid domain name
};
typedef uint8_t PrDnsError;

// A record in an answer. `name` is the owner name, in lowercase without a final dot, and `ttl` is how many seconds it
// may be cached. CNAME records that led to the answer are included as records too. A record whose owner name has a
// label that holds a dot, which this text cannot tell from a separator, is left out.
typedef struct PrDnsRecord {
    PrStringView name;
    PrDnsType type;
    uint32_t ttl;
    PrByteView data;
} PrDnsRecord;

// The answer to a query: its records, valid only during the call that delivers them, or the reason there are none.
typedef struct PrDnsAnswer {
    PrDnsError error;
    const PrDnsRecord* PR_NULLABLE records;
    uint32_t recordCount;
} PrDnsAnswer;

// Called once, on the network's loop, with a query's answer. The query may be destroyed during the call.
typedef void (*PrDnsAnswerFn)(void* PR_NULLABLE context, PrDnsQuery* query, const PrDnsAnswer* answer);

// A query: the records of `type` at `name`, a domain name with or without a final dot.
typedef struct PrDnsQueryDesc {
    PrStringView name;
    PrDnsType type;
    PrDnsAnswerFn answer;
    void* PR_NULLABLE context;
} PrDnsQueryDesc;

// Frees the resolver. Destroy its queries first. Call this on the network's loop.
void prDnsResolverDestroy(PrDnsResolver* PR_NULLABLE resolver);

// Starts a query for the records that `desc` describes, and sets `*out` to it. The answer arrives later on the
// network's loop. An invalid domain name is answered with InvalidName, also later. Call this on the network's loop.
void prDnsQueryCreate(PrDnsResolver* resolver, const PrDnsQueryDesc* desc, PrDnsQuery* PR_NULLABLE* PR_NONNULL out);

// Frees the query. If it has not been answered, it is abandoned and its answer is never delivered. Call this on the
// network's loop.
void prDnsQueryDestroy(PrDnsQuery* PR_NULLABLE query);

// Returns true if `name` is a valid domain name to query: labels of 1 to 63 bytes separated by dots, with an optional
// final dot, and at most 253 bytes not counting that dot.
bool prDnsNameIsValid(PrStringView name);

// Appends the text of a TXT record's data to `out`: its character-strings concatenated without a separator, as SPF,
// DMARC and BIMI read them. Returns false and appends nothing if the data is not valid TXT data.
bool prDnsTxtAppend(PrByteView data, PrTextBuffer* out);

// The data of an SRV record (RFC 2782): the priority and weight that choose among hosts, and the host and port of the
// service. `target` is a domain name in lowercase without a final dot, or "." if the service is not offered.
typedef struct PrDnsSrv {
    uint16_t priority;
    uint16_t weight;
    uint16_t port;
    PrStringView target;
} PrDnsSrv;

// Parses an SRV record's data into `*out`, appending its target to `scratch`. Returns false and appends nothing if the
// data is not valid SRV data. `out->target` points into `scratch`, and remains valid until it grows or is reset.
bool prDnsSrvRead(PrByteView data, PrTextBuffer* scratch, PrDnsSrv* out);

// Returns a description of an error, such as "no such name", for display.
PrStringView prDnsErrorName(PrDnsError error);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
