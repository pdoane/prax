// Code shared by resolvers that exchange DNS messages: building query messages and parsing answer records.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/dns.h"
#include "pr/raw_array.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// An answer's records, which own their bytes. Add every record, then finish the answer, which points the records' views
// into its bytes.
struct DnsReply {
    PrDnsError error;
    RawArray<PrDnsRecord> records;
    RawArray<uint32_t> starts;      // for each record, the offsets of its name and data in `bytes`
    RawArray<uint8_t> bytes;

    // Adds a record owned by `name`, in lowercase without a final dot, whose data has its domain names expanded.
    void add(PrStringView name, PrDnsType type, uint32_t ttl, PrByteView data);

    // Points the records' views into the bytes. Call after adding every record.
    void finish();

    PrDnsAnswer view() const;
    void reset();
};

// Adds to `out` the records of the finished answer `all` that answer the question for `type` at `name`: the chain of
// CNAMEs from `name`, and the records of `type` at the name that the chain ends at (RFC 1034 section 3.6.2). Records
// about other names, which a server may add, are left out. A chain that leads to a name that text cannot express ends
// there, with only its CNAMEs.
void dnsReplyChain(const DnsReply& all, PrStringView name, PrDnsType type, DnsReply* out);

// Appends the wire form of `name`, a domain name with or without a final dot, to `out`, keeping the labels' case.
// Returns false if `name` is not a valid domain name.
bool dnsNameWrite(PrStringView name, RawArray<uint8_t>* out);

// Appends the domain name in `presentation`, as a system resolver writes it (RFC 1035 section 5.1), to `out` as a
// record's name: lowercase, without escapes or a final dot. Returns false, having appended part of it, if the text is
// not in presentation form or the name has a label that holds a dot, which the result could not tell from a separator.
bool dnsNamePresentationRead(PrStringView presentation, PrTextBuffer* out);

// The buffer size for an absolute name as text: up to 253 bytes, each escaped in four, the final dot and a NUL.
constexpr size_t kDnsAbsoluteName = 253 * 4 + 2;

// Writes the domain name `name` to `out` as an absolute name with a final dot and a NUL, for system resolvers' C
// interfaces, which read a name in its presentation form (RFC 1035 section 5.1). A label's backslash, and any byte that
// is not a printable ASCII character other than a space, such as a NUL, is escaped as \DDD, so that the resolver
// queries the name as written. Without the final dot, a resolver would also try the system's search domains. Returns
// false if `name` is not a valid domain name.
bool dnsNameAbsolute(PrStringView name, char (&out)[kDnsAbsoluteName]);

// Writes a query message with id `id` for the records of `type` at `name`, with recursion desired, to `out`. Returns
// false if `name` is not a valid domain name.
bool dnsMessageQuery(PrStringView name, PrDnsType type, uint16_t id, RawArray<uint8_t>* out);

// Parses `message` as the answer to query `id` for the records of `type` at `name`, into `*out`, and finishes it. The
// answer holds the answer section's records of that type and the CNAMEs that led to them. Sets the answer's error from
// the message's response code, or to Malformed if the message cannot be parsed or answers a different question.
void dnsMessageRead(PrByteView message, PrStringView name, PrDnsType type, uint16_t id, DnsReply* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
