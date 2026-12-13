// Mail providers (pr/mail_provider.h).

#include "pr/mail_provider.h"

#include "pr/ascii.h"
#include "pr/count_of.h"
#include "pr/mail_identity.h"
#include "pr/string_ops.h"

namespace pr_impl {

namespace {

// A provider, with the domains of its accounts' addresses and of its servers, by which it is found.
struct KnownProvider {
    PrMailProvider provider;
    PrStringView addresses[4];      // the domains of its addresses, ending at an empty one
    PrStringView servers;           // the domain that its IMAP server is in
};

// The providers, in the order of PrMailProviderId. Each SMTP server on port 465 takes TLS at once, and each on port 587
// starts it with STARTTLS (RFC 8314).
constexpr KnownProvider kProviders[] = {
    {
        .provider = {
            .name = "Gmail",
            .imap = {"imap.gmail.com", 993},
            .smtp = {"smtp.gmail.com", 465},
            .signIn = PrMailSignIn_Password,
            .authServer = "mx.google.com",
            .keepsSent = true,
        },
        .addresses = {"gmail.com", "googlemail.com", "", ""},
        .servers = "gmail.com",
    },
    {
        .provider = {
            .name = "iCloud",
            .imap = {"imap.mail.me.com", 993},
            .smtp = {"smtp.mail.me.com", 587},
            .signIn = PrMailSignIn_Password,
            .authServer = "dmarc.icloud.com",
        },
        .addresses = {"icloud.com", "me.com", "mac.com", ""},
        .servers = "me.com",
    },
    {
        .provider = {
            .name = "Fastmail",
            .imap = {"imap.fastmail.com", 993},
            .smtp = {"smtp.fastmail.com", 465},
            .signIn = PrMailSignIn_Password,
            // Each of Fastmail's receiving servers writes its own name, as mx3.messagingengine.com.
            .authServer = "",
        },
        .addresses = {"fastmail.com", "fastmail.fm", "", ""},
        .servers = "fastmail.com",
    },
    {
        .provider = {
            .name = "Microsoft 365",
            .imap = {"outlook.office365.com", 993},
            .smtp = {"smtp.office365.com", 587},
            .signIn = PrMailSignIn_Token,
            .authServer = "",
            .keepsSent = true,
        },
        .addresses = {"outlook.com", "hotmail.com", "live.com", "msn.com"},
        .servers = "office365.com",
    },
};
static_assert(countOf(kProviders) == PrMailProviderId_Count, "a provider for each id");

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrMailProvider* prMailProvider(PrMailProviderId id) {
    return &kProviders[id < PrMailProviderId_Count ? id : 0].provider;
}

const PrMailProvider* PR_NULLABLE prMailProviderFind(PrStringView address, PrStringView imapHost) {
    size_t at = prStringFindByte(address, '@');
    PrStringView domain = at < address.size ? prStringFrom(address, at + 1) : PrStringView{};
    for (const KnownProvider& known : kProviders) {
        bool found = prMailDomainIsWithin(imapHost, known.servers);
        for (PrStringView mail : known.addresses)
            found = found || (mail.size != 0 && prAsciiEqualsFold(domain, mail));
        if (found)
            return &known.provider;
    }
    return nullptr;
}

const PrMailProvider* PR_NULLABLE prMailProviderReceiving(PrStringView imapHost) {
    for (const KnownProvider& known : kProviders) {
        if (prMailDomainIsWithin(imapHost, known.servers))
            return &known.provider;
    }
    return nullptr;
}

PrStringView prMailTrustedAuthServer(PrStringView setting, PrStringView imapHost) {
    setting = prStringTrim(setting);
    if (!setting.isEmpty())
        return setting;
    // The server that received the mail checked it, whatever the address's domain.
    const PrMailProvider* provider = prMailProviderReceiving(prStringTrim(imapHost));
    return provider != nullptr ? provider->authServer : PrStringView{};
}

void prMailAccountServers(PrStringView address, PrStringView imapHost, PrMailSignIn signIn, PrTextBuffer* text,
        PrMailAccountServers* out) {
    address = prStringTrim(address);
    imapHost = prStringTrim(imapHost);
    const PrMailProvider* provider = prMailProviderFind(address, imapHost);
    if (signIn == PrMailSignIn_Token && (provider == nullptr || provider->signIn != PrMailSignIn_Token)) {
        provider = nullptr;
        for (const KnownProvider& known : kProviders) {
            if (known.provider.signIn == PrMailSignIn_Token)
                provider = &known.provider;
        }
    }
    *out = PrMailAccountServers{.imap = {imapHost, 993}, .smtp = {{}, 465}};
    bool own = !imapHost.isEmpty() && signIn != PrMailSignIn_Token &&
        (provider == nullptr || !prAsciiEqualsFold(imapHost, provider->imap.host));
    if (provider != nullptr && !own) {
        out->imap = provider->imap;
        out->smtp = provider->smtp;
    } else if (provider != nullptr) {
        out->imap.port = provider->imap.port;
        out->smtp.port = provider->smtp.port;
    }
    // The SMTP server that an IMAP server of the account's own suggests.
    if (own || provider == nullptr) {
        size_t start = text->size;
        if (imapHost.size > 5 && prAsciiStartsWithFold(imapHost, "imap.")) {
            prTextBufferAppend(text, "smtp.");
            prTextBufferAppend(text, prStringFrom(imapHost, 5));
        } else {
            prTextBufferAppend(text, imapHost);
        }
        out->smtp.host = prStringFrom(prTextBufferView(text), start);
    }
    out->authServer = prMailTrustedAuthServer({}, out->imap.host);
}
