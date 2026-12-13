// Who sent a message, as a mail client checks and shows it: the DMARC results that the user's own servers recorded in
// its Authentication-Results fields (RFC 8601, RFC 7489), the brand logo that a domain publishes in its BIMI record
// (draft-brand-indicators-for-message-identification), and a person's Gravatar photo.
//
// Any sender can write Authentication-Results fields too. Only those whose authserv-id is the trusted one, the user's
// provider's (PrMailProvider::authServer), count: a server removes fields that claim its own name from incoming mail
// (RFC 8601 section 5), but not those that claim another name, even one in its domain.

#pragma once

#include "pr/base.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// DMARC

// The result of a DMARC check (RFC 8601 section 2.7.1).
enum {
    PrMailDmarc_None,               // no policy, or no trusted result
    PrMailDmarc_Pass,
    PrMailDmarc_Fail,
    PrMailDmarc_TempError,
    PrMailDmarc_PermError,
};
typedef uint8_t PrMailDmarc;

// Returns the name of `result` as Authentication-Results writes it, such as "pass".
PrStringView prMailDmarcName(PrMailDmarc result);

// A DMARC result: the domain of the From field that the server checked, in lowercase, and the result.
typedef struct PrMailDmarcEntry {
    PrStringView domain;
    PrMailDmarc result;
} PrMailDmarcEntry;

// The DMARC results that the trusted servers recorded for a message.
typedef struct PrMailDmarcResults PrMailDmarcResults;

// Reads the DMARC results of the `count` Authentication-Results field values `fields`, in the header's order, whose
// authserv-id is `trusted`, without regard to case, and written first in the field, with no comment before it: the
// server that records the checks for the user's mail, whose fields the receiving server keeps from being forged. Only
// the topmost run of such fields counts, which that server added; one below another server's field came with the
// message. An empty `trusted` trusts no field. The results copy what they keep.
PrMailDmarcResults* prMailDmarcResultsCreate(const PrStringView* fields, uint32_t count, PrStringView trusted);

// Destroys the results.
void prMailDmarcResultsDestroy(PrMailDmarcResults* PR_NULLABLE results);

// Returns the number of results, and the results, in the order of their fields. The views remain valid as long as the
// results.
uint32_t prMailDmarcResultsCount(const PrMailDmarcResults* results);
const PrMailDmarcEntry* prMailDmarcResultsItems(const PrMailDmarcResults* results);

// Returns the result that applies to mail from `domain`, or null if none does: one for `domain` itself, or else one for
// a parent domain, whose DMARC policy covers its subdomains (RFC 7489 section 3.2).
const PrMailDmarcEntry* PR_NULLABLE prMailDmarcResultsFor(const PrMailDmarcResults* results, PrStringView domain);

// Returns true if the results show that the message is from whom its From field, whose value is `from`, says: the field
// names one address, and the result that applies to its domain (prMailDmarcResultsFor) is a pass. A field that names
// several addresses names no one sender (RFC 7489 section 6.6.1), so it is not verified.
bool prMailDmarcVerifiesSender(const PrMailDmarcResults* results, PrStringView from);

// Returns true if `domain` is `parent` or one of its subdomains, without regard to case.
bool prMailDomainIsWithin(PrStringView domain, PrStringView parent);

// The policy that a domain's DMARC record asks receivers to apply to mail that fails its checks (RFC 7489 section 6.3).
enum {
    PrMailDmarcPolicy_None,
    PrMailDmarcPolicy_Quarantine,
    PrMailDmarcPolicy_Reject,
};
typedef uint8_t PrMailDmarcPolicy;

// Appends the DNS name whose TXT records hold `domain`'s DMARC record to `out`: _dmarc.<domain> (RFC 7489 section 6.1).
void prMailDmarcRecordName(PrStringView domain, PrTextBuffer* out);

// Finds the DMARC record among the `count` TXT records `records`, one that starts with v=DMARC1, and writes the policy
// that it asks for mail from its domain to `*out`, or from a subdomain if `subdomain` is set: its sp tag, or else its p
// tag. A policy that applies to only some of the mail, by a pct tag below 100, is written as None, since it holds for
// none of it surely. Returns false, writing None, if no record is a DMARC record.
bool prMailDmarcPolicyFromRecords(const PrStringView* records, uint32_t count, bool subdomain, PrMailDmarcPolicy* out);

// ---------------------------------------------------------------------------------------------------------------------
// BIMI

// Appends the DNS name whose TXT records hold `domain`'s BIMI record to `out`: default._bimi.<domain> (BIMI section
// 4.3).
void prMailBimiName(PrStringView domain, PrTextBuffer* out);

// Returns the domain whose BIMI record applies when `domain` has none: its organizational domain (BIMI section 4.4),
// the registrable domain that the Public Suffix List gives it (prUrlHostRegistrableDomain). Returns the empty view if
// `domain` is already that, or is a public suffix itself. The view is part of `domain`.
PrStringView prMailBimiFallback(PrStringView domain);

// Finds the BIMI record among the `count` TXT records `records`, one that starts with v=BIMI1 (BIMI section 4.2), and
// writes the https: URL of its logo to `*logo`: the first location in its `l` tag. Writes the empty view if the record
// declares no logo, one of another scheme, or one whose host is no public domain, as an IP address or a name without a
// registrable domain such as localhost, which would have the user's client ask the user's own network. Returns false,
// writing the empty view, if no record is a BIMI record. The view is part of `records`.
bool prMailBimiLogo(const PrStringView* records, uint32_t count, PrStringView* logo);

// ---------------------------------------------------------------------------------------------------------------------
// Gravatar

// Appends the URL of the Gravatar photo of `address`, `pixels` square, to `out`. It names the SHA-256 hash of the
// trimmed, lowercase address, and asks for 404 where there is no photo.
void prMailGravatarUrl(PrStringView address, uint32_t pixels, PrTextBuffer* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
