// IP addresses: their text forms, and whether they are on the public internet.
//
// A client that connects where a stranger points it, as to the images of a message, resolves the host's name itself
// (prNetResolve) and connects only to the addresses that are public, so that a name cannot point it at the hosts of the
// user's own network.

#pragma once

#include "pr/base.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// An IP address.
typedef struct PrNetAddress {
    uint8_t bytes[16];              // in network order; an IPv4 address in the first four
    bool ipv6;
} PrNetAddress;

// Parses `text`, an IPv4 address in dotted-decimal or an IPv6 address (RFC 4291 section 2.2) without brackets, into
// `*out`. Returns false if `text` is neither.
bool prNetAddressParse(PrStringView text, PrNetAddress* out);

// Appends the text of `address` to `out`, which prNetConnect takes as a host: dotted-decimal, or IPv6 as RFC 5952
// writes it, without brackets.
void prNetAddressFormat(const PrNetAddress* address, PrTextBuffer* out);

// Returns true if `address` is on the public internet: in none of the special-purpose blocks that are loopback,
// private, link-local, shared, reserved, for documentation or not unicast (RFC 6890). An IPv6 address that carries an
// IPv4 one, mapped or translated, is public if that one is.
bool prNetAddressIsPublic(const PrNetAddress* address);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
