// DNS: pr/dns.h's dispatch to backends, and parsers for record data.

#include "pr/dns.h"

#include "pr/ascii.h"
#include "pr/dns_backend.h"

namespace pr_impl {

namespace {

// The maximum name length, without the final dot, and the maximum label length (RFC 1035 section 2.3.4).
constexpr size_t kMaxName = 253;
constexpr size_t kMaxLabel = 63;

// Appends the uncompressed domain name at `at` in `data` to `out`, in lowercase without a final dot, and advances `at`
// past it. Returns false if the data ends inside the name or the name is compressed.
bool readName(PrByteView data, size_t* at, PrTextBuffer* out) {
    size_t written = 0;
    for (;;) {
        if (*at >= data.size)
            return false;
        uint8_t length = data.data[(*at)++];
        if (length == 0)
            break;
        if (length > kMaxLabel || *at + length > data.size)
            return false;
        if (written != 0)
            prTextBufferAppendChar(out, '.');
        for (uint8_t i = 0; i < length; ++i)
            prTextBufferAppendChar(out, prAsciiLower(char(data.data[*at + i])));
        *at += length;
        written += length + 1;
    }
    if (written == 0)
        prTextBufferAppendChar(out, '.');
    return true;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prDnsResolverDestroy(PrDnsResolver* PR_NULLABLE resolver) {
    if (resolver != nullptr)
        resolver->destroyFn(resolver);
}

void prDnsQueryCreate(PrDnsResolver* resolver, const PrDnsQueryDesc* desc, PrDnsQuery* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    resolver->queryCreateFn(resolver, desc, out);
}

void prDnsQueryDestroy(PrDnsQuery* PR_NULLABLE query) {
    if (query != nullptr)
        query->destroyFn(query);
}

bool prDnsNameIsValid(PrStringView name) {
    if (name.size != 0 && name.data[name.size - 1] == '.')
        --name.size;
    if (name.size == 0 || name.size > kMaxName)
        return false;
    size_t label = 0;
    for (size_t i = 0; i < name.size; ++i) {
        char c = name.data[i];
        if (c == '.') {
            if (label == 0)
                return false;
            label = 0;
            continue;
        }
        // A label may hold any byte except a dot (RFC 2181 section 11), so service names such as _bimi and
        // internationalized domains in their ASCII form are queried as written.
        if (++label > kMaxLabel)
            return false;
    }
    return label != 0;
}

bool prDnsTxtAppend(PrByteView data, PrTextBuffer* out) {
    // The data is one or more character-strings, each a length byte followed by that many bytes (RFC 1035 section
    // 3.3.14).
    size_t at = 0;
    while (at < data.size) {
        size_t length = data.data[at];
        if (at + 1 + length > data.size)
            return false;
        at += 1 + length;
    }
    if (data.size == 0)
        return false;
    for (at = 0; at < data.size;) {
        size_t length = data.data[at];
        prTextBufferAppend(out, PrStringView{reinterpret_cast<const char*>(data.data + at + 1), length});
        at += 1 + length;
    }
    return true;
}

bool prDnsSrvRead(PrByteView data, PrTextBuffer* scratch, PrDnsSrv* out) {
    *out = PrDnsSrv{};
    if (data.size < 7)
        return false;
    auto bigEndian16 = [&](size_t at) { return uint16_t((data.data[at] << 8) | data.data[at + 1]); };
    size_t start = scratch->size;
    size_t at = 6;
    if (!readName(data, &at, scratch) || at != data.size) {
        prTextBufferResize(scratch, uint32_t(start));
        return false;
    }
    *out = PrDnsSrv{
        .priority = bigEndian16(0),
        .weight = bigEndian16(2),
        .port = bigEndian16(4),
        .target = PrStringView{scratch->data + start, scratch->size - start},
    };
    return true;
}

PrStringView prDnsErrorName(PrDnsError error) {
    switch (error) {
        case PrDnsError_None: return "no error";
        case PrDnsError_NoName: return "no such name";
        case PrDnsError_Server: return "the server failed";
        case PrDnsError_Network: return "no server answered";
        case PrDnsError_Malformed: return "the answer could not be read";
        case PrDnsError_InvalidName: return "not a domain name";
        default: return "unknown";
    }
}
