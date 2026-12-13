// Who sent a message (pr/mail_identity.h).

#include "pr/mail_identity.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/count_of.h"
#include "pr/digest_sha256.h"
#include "pr/memory.h"
#include "pr/mime_header.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/url.h"

namespace pr_impl {

// DMARC results, whose domains are kept in `text`.
struct MailDmarcResults {
    RawArray<char> text;
    RawArray<PrMailDmarcEntry> items;
};

namespace {

constexpr PrStringView kDmarcNames[] = {"none", "pass", "fail", "temperror", "permerror"};

// Returns true if the host of the URL `location` is a public domain: a domain with a registrable domain
// (prUrlHostRegistrableDomain), which an IP address and a name such as localhost have not.
bool isPublic(PrStringView location) {
    PrUrl* url = nullptr;
    if (prUrlCreate(location, nullptr, PrCharset_Utf8, &url) != PrStatus_Ok)
        return false;
    PrStringView registrable = prUrlHostRegistrableDomain(prUrlHost(url));
    bool found = !registrable.isNull() && !registrable.isEmpty();
    prUrlDestroy(url);
    return found;
}

PrMailDmarc dmarcOf(PrStringView name) {
    for (uint32_t i = 0; i < countOf(kDmarcNames); ++i) {
        if (prAsciiEqualsFold(name, kDmarcNames[i]))
            return PrMailDmarc(i);
    }
    return PrMailDmarc_None;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrMailDmarcResults : MailDmarcResults {};

PrStringView prMailDmarcName(PrMailDmarc result) {
    return result <= PrMailDmarc_PermError ? kDmarcNames[result] : kDmarcNames[0];
}

PrMailDmarcResults* prMailDmarcResultsCreate(const PrStringView* fields, uint32_t count, PrStringView trusted) {
    PrMailDmarcResults* results = allocZeroed<PrMailDmarcResults>();
    RawArray<uint32_t> starts{};
    // Only the trusted server's own fields, the run of them that is topmost: a receiving server removes fields that
    // claim its name (RFC 8601 section 5), but not those that claim another name in its domain, which a sender can
    // write, and it adds its own above what came with the message. The name is read as the field writes it, first,
    // before any comment: a field that a server would not take for its own, as one whose name follows a comment, is no
    // field of its.
    auto ours = [&](PrStringView field) {
        PrStringView value = prStringTrimStart(field);
        if (trusted.size == 0 || !prAsciiStartsWithFold(value, trusted))
            return false;
        PrStringView after = prStringFrom(value, trusted.size);
        return after.isEmpty() || after.data[0] == ';' || prAsciiIsSpace(after.data[0]);
    };
    uint32_t first = 0;
    while (first < count && !ours(fields[first]))
        ++first;
    for (uint32_t f = first; f < count && ours(fields[f]); ++f) {
        PrMimeAuthResults* read = prMimeAuthResultsCreate(fields[f]);
        for (uint32_t i = 0; i < prMimeAuthResultsCount(read); ++i) {
            const PrMimeAuthResult& result = prMimeAuthResultsItems(read)[i];
            if (result.method != "dmarc")
                continue;
            PrStringView from = prStringTrim(prMimeAuthResultProperty(&result, "header", "from"));
            starts.push(results->text.count);
            for (char c : from)
                results->text.push(prAsciiLower(c));
            results->items.push(PrMailDmarcEntry{.domain = {}, .result = dmarcOf(result.result)});
        }
        prMimeAuthResultsDestroy(read);
    }
    // The domains point into `text` once it no longer grows.
    for (uint32_t i = 0; i < results->items.count; ++i) {
        uint32_t end = i + 1 < starts.count ? starts.data[i + 1] : results->text.count;
        results->items.data[i].domain = PrStringView(results->text.data + starts.data[i], end - starts.data[i]);
    }
    starts.reset();
    return results;
}

void prMailDmarcResultsDestroy(PrMailDmarcResults* PR_NULLABLE results) {
    if (results == nullptr)
        return;
    results->text.reset();
    results->items.reset();
    prMemoryFree(results);
}

uint32_t prMailDmarcResultsCount(const PrMailDmarcResults* results) {
    return results->items.count;
}

const PrMailDmarcEntry* prMailDmarcResultsItems(const PrMailDmarcResults* results) {
    return results->items.data;
}

const PrMailDmarcEntry* PR_NULLABLE prMailDmarcResultsFor(const PrMailDmarcResults* results, PrStringView domain) {
    for (const PrMailDmarcEntry& entry : results->items) {
        if (prAsciiEqualsFold(entry.domain, domain))
            return &entry;
    }
    for (const PrMailDmarcEntry& entry : results->items) {
        if (prMailDomainIsWithin(domain, entry.domain))
            return &entry;
    }
    return nullptr;
}

bool prMailDmarcVerifiesSender(const PrMailDmarcResults* results, PrStringView from) {
    PrMimeAddressList* list = prMimeAddressListCreate(from);
    bool verified = false;
    if (prMimeAddressListCount(list) == 1) {
        const PrMailDmarcEntry* covering =
            prMailDmarcResultsFor(results, prMimeAddressDomain(prMimeAddressListItems(list)[0].address));
        verified = covering != nullptr && covering->result == PrMailDmarc_Pass;
    }
    prMimeAddressListDestroy(list);
    return verified;
}

bool prMailDomainIsWithin(PrStringView domain, PrStringView parent) {
    if (parent.size == 0 || domain.size < parent.size)
        return false;
    size_t start = domain.size - parent.size;
    return prAsciiEqualsFold(prStringFrom(domain, start), parent) && (start == 0 || domain.data[start - 1] == '.');
}

void prMailDmarcRecordName(PrStringView domain, PrTextBuffer* out) {
    prTextBufferAppend(out, "_dmarc.");
    prTextBufferAppend(out, domain);
}

bool prMailDmarcPolicyFromRecords(const PrStringView* records, uint32_t count, bool subdomain, PrMailDmarcPolicy* out) {
    *out = PrMailDmarcPolicy_None;
    auto policyOf = [](PrStringView value) -> PrMailDmarcPolicy {
        if (prAsciiEqualsFold(value, "reject"))
            return PrMailDmarcPolicy_Reject;
        if (prAsciiEqualsFold(value, "quarantine"))
            return PrMailDmarcPolicy_Quarantine;
        return PrMailDmarcPolicy_None;
    };
    for (uint32_t r = 0; r < count; ++r) {
        PrStringView rest = prStringTrim(records[r]);
        bool first = true;
        bool dmarc = false;
        PrStringView p{}, sp{}, pct{};
        while (!rest.isEmpty()) {
            size_t end = prStringFindByte(rest, ';');
            PrStringView tag = prStringTrim(prStringHead(rest, end));
            rest = end < rest.size ? prStringFrom(rest, end + 1) : PrStringView{};
            size_t equals = prStringFindByte(tag, '=');
            if (equals == tag.size)
                continue;
            PrStringView name = prStringTrim(prStringHead(tag, equals));
            PrStringView value = prStringTrim(prStringFrom(tag, equals + 1));
            // The version tag comes first (RFC 7489 section 6.4).
            if (first && (name != "v" || value != "DMARC1"))
                break;
            first = false;
            dmarc = true;
            if (name == "p")
                p = value;
            else if (name == "sp")
                sp = value;
            else if (name == "pct")
                pct = value;
        }
        if (!dmarc)
            continue;
        PrMailDmarcPolicy policy = policyOf(subdomain && !sp.isNull() ? sp : p);
        if (!pct.isNull() && pct != "100")
            policy = PrMailDmarcPolicy_None;
        *out = policy;
        return true;
    }
    return false;
}

void prMailBimiName(PrStringView domain, PrTextBuffer* out) {
    prTextBufferAppend(out, "default._bimi.");
    prTextBufferAppend(out, domain);
}

PrStringView prMailBimiFallback(PrStringView domain) {
    PrStringView organizational = prUrlHostRegistrableDomain(domain);
    if (organizational.isNull() || organizational.size == domain.size)
        return PrStringView{};
    return organizational;
}

bool prMailBimiLogo(const PrStringView* records, uint32_t count, PrStringView* logo) {
    *logo = PrStringView{};
    for (uint32_t r = 0; r < count; ++r) {
        PrStringView rest = prStringTrim(records[r]);
        bool first = true;
        bool bimi = false;
        PrStringView found{};
        while (!rest.isEmpty()) {
            size_t end = prStringFindByte(rest, ';');
            PrStringView tag = prStringTrim(prStringHead(rest, end));
            rest = end < rest.size ? prStringFrom(rest, end + 1) : PrStringView{};
            size_t equals = prStringFindByte(tag, '=');
            if (equals == tag.size)
                continue;
            PrStringView name = prStringTrim(prStringHead(tag, equals));
            PrStringView value = prStringTrim(prStringFrom(tag, equals + 1));
            // The version tag comes first.
            if (first && (name != "v" || value != "BIMI1"))
                break;
            first = false;
            bimi = true;
            // When the tag lists several locations, the receiver uses the first.
            if (name == "l") {
                PrStringView location = prStringTrim(prStringHead(value, prStringFindByte(value, ',')));
                found = prAsciiStartsWithFold(location, "https://") && isPublic(location) ? location : PrStringView{};
            }
        }
        if (bimi) {
            *logo = found;
            return true;
        }
    }
    return false;
}

void prMailGravatarUrl(PrStringView address, uint32_t pixels, PrTextBuffer* out) {
    RawArray<char> normal{};
    for (char c : prStringTrim(address))
        normal.push(prAsciiLower(c));
    uint8_t hash[kPrDigestSha256Bytes];
    prDigestSha256(PrByteView{reinterpret_cast<const uint8_t*>(normal.data), normal.count}, hash);
    normal.reset();
    prTextBufferAppend(out, "https://gravatar.com/avatar/");
    constexpr char kHex[] = "0123456789abcdef";
    for (uint8_t byte : hash) {
        prTextBufferAppendChar(out, kHex[byte >> 4]);
        prTextBufferAppendChar(out, kHex[byte & 15]);
    }
    prTextBufferAppend(out, "?d=404&s=");
    prTextBufferAppendU64(out, pixels, 10);
}
