// Mail providers that the library knows: the servers of their accounts, how those accounts sign in, and the servers
// that check their incoming mail. An account at a known provider needs no more than its address, and the defaults of an
// account at another are guessed from its IMAP server.

#pragma once

#include "pr/base.h"
#include "pr/mail_session.h"
#include "pr/mail_store.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The providers that the library knows.
enum {
    PrMailProviderId_Gmail,
    PrMailProviderId_ICloud,
    PrMailProviderId_Fastmail,
    PrMailProviderId_Microsoft,     // Microsoft 365, and Outlook.com
    PrMailProviderId_Count,
};
typedef uint8_t PrMailProviderId;

// A provider. Its views are static.
typedef struct PrMailProvider {
    PrStringView name;              // as shown to the user, such as "Gmail"
    PrMailServer imap;
    PrMailServer smtp;

    // How its accounts sign in: Password, which may need to be an app password that the provider issues, or Token, with
    // OAuth 2.0.
    PrMailSignIn signIn;

    // The authserv-id with which the provider records its DMARC checks of incoming mail in Authentication-Results
    // fields (RFC 8601), which a client trusts; or empty if it uses no one name, so that none is trusted.
    PrStringView authServer;

    // Its SMTP server saves a copy of each message that it sends in the account's sent folder, so a client adds none.
    bool keepsSent;
} PrMailProvider;

// Returns provider `id`.
const PrMailProvider* prMailProvider(PrMailProviderId id);

// Returns the provider of the account with `address`, by its domain, or with the IMAP server `imapHost`, by the
// provider's domain, or null if the library knows neither. It suggests an account's servers.
const PrMailProvider* PR_NULLABLE prMailProviderFind(PrStringView address, PrStringView imapHost);

// Returns the provider whose servers include the IMAP server `imapHost`, or null if the library knows none. That
// provider received the account's mail, and wrote the Authentication-Results fields that its authServer names; an
// account's address says nothing of that, since a server elsewhere may hold the mail of an address at a provider.
const PrMailProvider* PR_NULLABLE prMailProviderReceiving(PrStringView imapHost);

// Returns the authserv-id of the Authentication-Results fields that an account trusts: `setting`, the account's own, or
// if it is empty, that of the provider whose servers include the account's IMAP server `imapHost`
// (prMailProviderReceiving). A sender can write such fields too, so only those that the account's own server wrote
// count. Empty means that the account trusts none. The view points into `setting` or the library's own data.
PrStringView prMailTrustedAuthServer(PrStringView setting, PrStringView imapHost);

// The servers of an account, and the authserv-id of the Authentication-Results fields that it trusts.
typedef struct PrMailAccountServers {
    PrMailServer imap;              // its host is empty if the library knows none, and the user must name it
    PrMailServer smtp;
    PrStringView authServer;        // empty if the account trusts none (PrMailProvider::authServer)
} PrMailAccountServers;

// Writes to `*out` the servers of an account with `address` that signs in by `signIn`, whose IMAP server is `imapHost`,
// or is not named yet if `imapHost` is empty: what a client uses where the account's settings name none.
//
// An account that signs in with a token uses the servers of the provider that issues its tokens, as its token goes to
// no other. An account at a known provider, found by `address` or `imapHost` (prMailProviderFind), uses the provider's
// servers, unless it names an IMAP server of its own: its password belongs to that server, so it keeps it, with the
// SMTP server that the IMAP server suggests. An account at another provider uses its IMAP server, ports 993 and 465,
// and the SMTP server that the IMAP server suggests: the IMAP server's host with its leading "imap." replaced by
// "smtp.", or else the IMAP server's host itself. The account trusts the checks of the provider that receives its mail
// (prMailProviderReceiving).
//
// The views point into `imapHost`, the library's own data, or `text`, to which the call appends what it makes up, and
// remain valid while those do and `text` does not change.
void prMailAccountServers(PrStringView address, PrStringView imapHost, PrMailSignIn signIn, PrTextBuffer* text,
    PrMailAccountServers* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
