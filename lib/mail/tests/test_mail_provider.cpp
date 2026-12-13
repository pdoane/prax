#include "pr/mail_provider.h"
#include "pr/string.h"
#include "pr/text_buffer.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// The servers of an account, with views that outlive the call.
struct Servers {
    String imapHost;
    uint16_t imapPort;
    String smtpHost;
    uint16_t smtpPort;
    String authServer;
};

Servers serversOf(PrStringView address, PrStringView imapHost, PrMailSignIn signIn = PrMailSignIn_Password) {
    PrTextBuffer text = {};
    PrMailAccountServers servers;
    prMailAccountServers(address, imapHost, signIn, &text, &servers);
    Servers out{
        .imapHost = servers.imap.host,
        .imapPort = servers.imap.port,
        .smtpHost = servers.smtp.host,
        .smtpPort = servers.smtp.port,
        .authServer = servers.authServer,
    };
    prTextBufferReset(&text);
    return out;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("mail provider");

TEST_CASE("the provider that receives an account's mail is found by its IMAP server alone") {
    CHECK(prMailProviderReceiving("imap.gmail.com") == prMailProvider(PrMailProviderId_Gmail));
    CHECK(prMailProviderReceiving("outlook.office365.com") == prMailProvider(PrMailProviderId_Microsoft));
    // An address at a provider whose mail another server holds is not that provider's mail.
    CHECK(prMailProviderReceiving("imap.example.org") == nullptr);
    CHECK(prMailProviderReceiving("") == nullptr);
}

TEST_CASE("Gmail and Microsoft 365 keep what their SMTP servers send, and the other providers not") {
    CHECK(prMailProvider(PrMailProviderId_Gmail)->keepsSent);
    CHECK(prMailProvider(PrMailProviderId_Microsoft)->keepsSent);
    CHECK(!prMailProvider(PrMailProviderId_ICloud)->keepsSent);
    CHECK(!prMailProvider(PrMailProviderId_Fastmail)->keepsSent);
}

TEST_CASE("a provider is found by the domain of an address, or of its IMAP server, and none for another domain") {
    const PrMailProvider* gmail = prMailProviderFind("ann@Gmail.com", "");
    REQUIRE(gmail != nullptr);
    CHECK(gmail == prMailProvider(PrMailProviderId_Gmail));
    CHECK(gmail->imap.host == "imap.gmail.com");
    CHECK(gmail->smtp.port == 465);
    CHECK(gmail->authServer == "mx.google.com");
    // A company's own domain is found by the server that holds its mail.
    CHECK(prMailProviderFind("ann@example.com", "imap.gmail.com") == gmail);
    CHECK(prMailProviderFind("ann@me.com", "") == prMailProvider(PrMailProviderId_ICloud));
    CHECK(prMailProviderFind("ann@example.com", "imap.mail.me.com") == prMailProvider(PrMailProviderId_ICloud));
    CHECK(prMailProviderFind("ann@fastmail.com", "") == prMailProvider(PrMailProviderId_Fastmail));
    const PrMailProvider* microsoft = prMailProviderFind("ann@example.com", "outlook.office365.com");
    REQUIRE(microsoft == prMailProvider(PrMailProviderId_Microsoft));
    CHECK(microsoft->signIn == PrMailSignIn_Token);
    CHECK(microsoft->authServer.isEmpty());
    CHECK(prMailProviderFind("ann@hotmail.com", "") == microsoft);
    CHECK(prMailProviderFind("ann@example.com", "imap.example.com") == nullptr);
    CHECK(prMailProviderFind("ann@example.com", "notgmail.com") == nullptr);
    CHECK(prMailProviderFind("not an address", "") == nullptr);
}

TEST_CASE("an account trusts the checks that it names, or else those of the provider that receives its mail") {
    CHECK(prMailTrustedAuthServer("", "imap.gmail.com") == "mx.google.com");
    // An address at Gmail whose mail another server holds trusts no Gmail server, whose checks that server does not
    // vouch for.
    CHECK(prMailTrustedAuthServer("", "imap.example.org").isEmpty());
    CHECK(prMailTrustedAuthServer(" example.org ", "imap.gmail.com") == "example.org");
    CHECK(prMailTrustedAuthServer("", "").isEmpty());
}

TEST_CASE("an account at a known provider uses the provider's servers, and trusts the checks of its own") {
    Servers gmail = serversOf(" bea@gmail.com ", "");
    CHECK(gmail.imapHost == "imap.gmail.com");
    CHECK(gmail.imapPort == 993);
    CHECK(gmail.smtpHost == "smtp.gmail.com");
    CHECK(gmail.smtpPort == 465);
    CHECK(gmail.authServer == "mx.google.com");
    // Naming the provider's own IMAP server changes nothing.
    CHECK(serversOf("bea@gmail.com", "IMAP.gmail.com").smtpHost == "smtp.gmail.com");
}

TEST_CASE("an account at a known provider that names its own IMAP server keeps it, and trusts no provider's checks") {
    Servers own = serversOf("bea@gmail.com", "imap.example.org");
    CHECK(own.imapHost == "imap.example.org");
    CHECK(own.smtpHost == "smtp.example.org");
    CHECK(own.authServer.isEmpty());
}

TEST_CASE("an account that signs in with a token uses the servers of the provider that issues tokens") {
    Servers token = serversOf("ann@example.com", "imap.example.org", PrMailSignIn_Token);
    CHECK(token.imapHost == "outlook.office365.com");
    CHECK(token.smtpHost == "smtp.office365.com");
    CHECK(token.smtpPort == 587);
    CHECK(serversOf("bea@gmail.com", "", PrMailSignIn_Token).imapHost == "outlook.office365.com");
}

TEST_CASE("an account at an unknown provider uses its IMAP server, the usual ports, and the SMTP server it suggests") {
    Servers other = serversOf("ann@example.org", "IMAP.example.org");
    CHECK(other.imapHost == "IMAP.example.org");
    CHECK(other.imapPort == 993);
    CHECK(other.smtpHost == "smtp.example.org");
    CHECK(other.smtpPort == 465);
    CHECK(other.authServer.isEmpty());
    CHECK(serversOf("ann@example.org", "mail.example.org").smtpHost == "mail.example.org");
    CHECK(serversOf("ann@example.org", "imap.").smtpHost == "imap.");
    // With no IMAP server named, there is none to use.
    Servers unnamed = serversOf("ann@example.org", "");
    CHECK(unnamed.imapHost.isEmpty());
    CHECK(unnamed.smtpHost.isEmpty());
}

TEST_SUITE_END();
