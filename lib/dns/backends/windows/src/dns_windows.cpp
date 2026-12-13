// The Windows platform resolver (dns_windows.h).

#include "pr/dns_windows.h"

#include "pr/alloc.h"
#include "pr/dns_backend.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"
#include "pr/windows_string.h"

#include "dns/backends/shared/src/dns_shared_message.h"

#include <windows.h>
#include <windns.h>

namespace pr_impl {

namespace {

// A resolver. Each query that the DNS client holds keeps a reference to it, as its owner does until it destroys it, and
// the last to let go frees it, so that a query abandoned with the resolver can still find the mutex when the client
// completes it. `mutex` guards the fields after it, and the `abandoned` of the queries that the client holds.
struct WindowsResolver : PrDnsResolver {
    PrNet* net;
    PrMutex mutex;
    uint32_t references;
};

// A query. The DNS client completes it on a thread of its own, which posts the answer to the loop. A query destroyed
// before its post runs is abandoned, and the completion or the post frees it. The client writes `results` and reads
// `cancel` until it completes the query.
struct WindowsQuery : PrDnsQuery {
    WindowsResolver* PR_NULLABLE resolver;  // null once the answer is delivered, when the query belongs to the loop
    PrDnsAnswerFn answer;
    void* PR_NULLABLE context;
    PrDnsType type;
    PrRawString name;
    RawArray<wchar_t> wideName;
    DNS_QUERY_RESULT results;
    DNS_QUERY_CANCEL cancel;
    DnsReply result;
    bool abandoned;
};

void freeQuery(WindowsQuery* query) {
    prRawStringReset(&query->name);
    query->wideName.reset();
    query->result.reset();
    prMemoryFree(query);
}

void deliver(void* PR_NULLABLE context) {
    WindowsQuery* query = static_cast<WindowsQuery*>(context);
    if (query->abandoned) {
        freeQuery(query);
        return;
    }
    // From here on, only the loop uses the query, which is freed when it is destroyed.
    query->resolver = nullptr;
    PrDnsAnswer answer = query->result.view();
    query->answer(query->context, query, &answer);
}

// Drops a reference to the resolver, with its mutex held, and frees it if that was the last.
void release(WindowsResolver* resolver) {
    bool last = --resolver->references == 0;
    prMutexUnlock(&resolver->mutex);
    if (!last)
        return;
    prMutexReset(&resolver->mutex);
    prMemoryFree(resolver);
}

// Appends the wire form of the domain name `name`, as the DNS client writes it, to `out`. Returns false if it is not a
// domain name.
bool writeName(const wchar_t* PR_NULLABLE name, RawArray<char>* scratch, RawArray<uint8_t>* out) {
    if (name == nullptr)
        return false;
    return dnsNameWrite(windowsNarrow(name, uint32_t(wcslen(name)), *scratch), out);
}

// Writes the record's data to `out` in wire format, with its domain names expanded, as a DNS message carries it.
// Returns false for a type whose data the DNS client parses into a form that this does not convert back, or for data
// that a message could not carry.
bool writeData(const DNS_RECORDW& record, RawArray<char>* scratch, RawArray<uint8_t>* out) {
    auto writeU16 = [&](uint16_t value) {
        out->push(uint8_t(value >> 8));
        out->push(uint8_t(value));
    };
    switch (record.wType) {
        case PrDnsType_A:
            // The address is in network order in memory.
            out->append(reinterpret_cast<const uint8_t*>(&record.Data.A.IpAddress), 4);
            return true;
        case PrDnsType_Aaaa:
            out->append(reinterpret_cast<const uint8_t*>(&record.Data.AAAA.Ip6Address), 16);
            return true;
        case PrDnsType_Cname:
            return writeName(record.Data.CNAME.pNameHost, scratch, out);
        case PrDnsType_Txt:
            for (DWORD i = 0; i < record.Data.TXT.dwStringCount; ++i) {
                const wchar_t* text = record.Data.TXT.pStringArray[i];
                PrStringView bytes = windowsNarrow(text, text != nullptr ? uint32_t(wcslen(text)) : 0, *scratch);
                if (bytes.size > 255)
                    return false;
                out->push(uint8_t(bytes.size));
                out->append(reinterpret_cast<const uint8_t*>(bytes.data), uint32_t(bytes.size));
            }
            return record.Data.TXT.dwStringCount != 0;
        case PrDnsType_Srv:
            writeU16(record.Data.SRV.wPriority);
            writeU16(record.Data.SRV.wWeight);
            writeU16(record.Data.SRV.wPort);
            return writeName(record.Data.SRV.pNameTarget, scratch, out);
        default: return false;
    }
}

// Reads the DNS client's status and records into the query's answer. The answer holds the records that answer the
// question, as the other backends' do (dnsReplyChain).
void readResult(WindowsQuery* query, DNS_STATUS status, const DNS_RECORDW* PR_NULLABLE records) {
    DnsReply& result = query->result;
    switch (status) {
        case ERROR_SUCCESS:
        case DNS_INFO_NO_RECORDS: result.error = PrDnsError_None; break;
        case DNS_ERROR_RCODE_NAME_ERROR: result.error = PrDnsError_NoName; break;
        case DNS_ERROR_RCODE_SERVER_FAILURE:
        case DNS_ERROR_RCODE_REFUSED: result.error = PrDnsError_Server; break;
        case DNS_ERROR_RCODE_FORMAT_ERROR:
        case DNS_ERROR_BAD_PACKET: result.error = PrDnsError_Malformed; break;
        default: result.error = PrDnsError_Network; break;
    }
    if (result.error == PrDnsError_None) {
        DnsReply all{};
        RawArray<char> scratch;
        RawArray<uint8_t> data;
        PrTextBuffer owner{};
        for (const DNS_RECORDW* record = records; record != nullptr; record = record->pNext) {
            if (record->Flags.S.Section != DnsSectionAnswer || record->pName == nullptr)
                continue;
            if (record->wType != query->type && record->wType != PrDnsType_Cname)
                continue;
            data.clear();
            if (!writeData(*record, &scratch, &data))
                continue;
            prTextBufferClear(&owner);
            PrStringView name = windowsNarrow(record->pName, uint32_t(wcslen(record->pName)), scratch);
            if (!dnsNamePresentationRead(name, &owner))
                continue;
            all.add(prTextBufferView(&owner), record->wType, record->dwTtl, PrByteView{data.data, data.count});
        }
        all.finish();
        dnsReplyChain(all, prRawStringView(&query->name), query->type, &result);
        all.reset();
        scratch.reset();
        data.reset();
        prTextBufferReset(&owner);
    }
    result.finish();
}

void readResults(WindowsQuery* query) {
    DNS_QUERY_RESULT& results = query->results;
    readResult(query, results.QueryStatus, reinterpret_cast<const DNS_RECORDW*>(results.pQueryRecords));
    if (results.pQueryRecords != nullptr)
        DnsFree(results.pQueryRecords, DnsFreeRecordList);
}

// Called by the DNS client, on a thread of its own, when it completes a query that it did not complete at once. No
// answer is posted for a query whose owner destroyed it, since the loop may be gone.
void WINAPI complete(void* context, DNS_QUERY_RESULT*) {
    WindowsQuery* query = static_cast<WindowsQuery*>(context);
    WindowsResolver* resolver = query->resolver;
    readResults(query);
    prMutexLock(&resolver->mutex);
    if (query->abandoned)
        freeQuery(query);
    else
        prNetPost(resolver->net, deliver, query);
    release(resolver);
}

void destroyQuery(PrDnsQuery* base) {
    WindowsQuery* query = static_cast<WindowsQuery*>(base);
    // A query whose post has run belongs to the loop. Otherwise the completion or the post frees it. A pending query is
    // left for the DNS client to complete rather than cancelled, since its completion may free it while the
    // cancellation reads it.
    if (query->resolver == nullptr) {
        freeQuery(query);
        return;
    }
    prMutexLock(&query->resolver->mutex);
    query->abandoned = true;
    prMutexUnlock(&query->resolver->mutex);
}

void queryCreate(PrDnsResolver* base, const PrDnsQueryDesc* desc, PrDnsQuery* PR_NULLABLE* PR_NONNULL out) {
    WindowsResolver* resolver = static_cast<WindowsResolver*>(base);
    WindowsQuery* query = allocZeroed<WindowsQuery>();
    query->destroyFn = destroyQuery;
    query->resolver = resolver;
    query->answer = desc->answer;
    query->context = desc->context;
    query->type = desc->type;
    query->name = prRawStringCopy(desc->name);
    *out = query;
    // The name is asked with its final dot, so that the client does not also try the system's search domains. A name
    // with bytes that are not UTF-8 is one that the client's text cannot express.
    PrStringView name = desc->name;
    bool valid = prDnsNameIsValid(name);
    if (valid && name.data[name.size - 1] == '.')
        --name.size;
    PrTextBuffer absolute{};
    prTextBufferAppend(&absolute, name);
    prTextBufferAppendChar(&absolute, '.');
    valid = valid && windowsWiden(prTextBufferView(&absolute), query->wideName);
    prTextBufferReset(&absolute);
    if (!valid) {
        query->result.error = PrDnsError_InvalidName;
        query->result.finish();
        prNetPost(resolver->net, deliver, query);
        return;
    }
    DNS_QUERY_REQUEST request{
        .Version = DNS_QUERY_REQUEST_VERSION1,
        .QueryName = query->wideName.data,
        .QueryType = desc->type,
        .QueryOptions = DNS_QUERY_STANDARD,
        .pQueryCompletionCallback = complete,
        .pQueryContext = query,
    };
    query->results.Version = DNS_QUERY_RESULTS_VERSION1;
    // The completion may run before DnsQueryEx returns, and it releases the reference that the query takes here.
    prMutexLock(&resolver->mutex);
    ++resolver->references;
    prMutexUnlock(&resolver->mutex);
    if (DnsQueryEx(&request, &query->results, &query->cancel) == DNS_REQUEST_PENDING)
        return;
    // The client completed the query at once, as from its cache, and will not call the completion.
    prMutexLock(&resolver->mutex);
    --resolver->references;
    prMutexUnlock(&resolver->mutex);
    readResults(query);
    prNetPost(resolver->net, deliver, query);
}

// Lets go of the owner's reference. Every query has been destroyed, so the completions of those that the DNS client
// holds free them, and the last frees the resolver.
void destroyResolver(PrDnsResolver* base) {
    WindowsResolver* resolver = static_cast<WindowsResolver*>(base);
    prMutexLock(&resolver->mutex);
    release(resolver);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrDnsResolver* prDnsWindowsCreate(PrNet* net) {
    WindowsResolver* resolver = allocZeroed<WindowsResolver>();
    resolver->destroyFn = destroyResolver;
    resolver->queryCreateFn = queryCreate;
    resolver->net = net;
    resolver->references = 1;
    prMutexInit(&resolver->mutex);
    return resolver;
}
