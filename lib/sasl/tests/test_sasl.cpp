#include "pr/sasl.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "tools/harness/test.h"

extern "C" int prTestSaslCApi(void);

namespace pr_impl {

namespace {

using namespace pr;

constexpr PrStringView kServerFirst =
    "r=rOprNGfwEbeRWgbNEkqO%hvYDpWUa2RaTCAfuxFIlj)hNlF$k0,s=W22ZaJ0SNY7soEsUEjb6gQ==,i=4096";
constexpr PrStringView kServerFinal = "v=6rriTRBi23WpRR/wtup+mMhUZUn/dB5nLTJRsjl95G4=";

// A client for the example exchange in RFC 7677 section 3.
PrSaslClient* exampleClient() {
    PrSaslClientDesc desc = {
        .mechanism = PrSaslMechanism_ScramSha256,
        .username = "user",
        .password = "pencil",
        .authorization = "",
        .nonce = "rOprNGfwEbeRWgbNEkqO",
    };
    return prSaslClientCreate(&desc);
}

String start(PrSaslClient* client) {
    PrTextBuffer out = {};
    prSaslClientStart(client, &out);
    String text = prTextBufferView(&out);
    prTextBufferReset(&out);
    return text;
}

// Returns the response to `challenge`, or "<status>" if the step fails.
String step(PrSaslClient* client, PrStringView challenge) {
    PrTextBuffer out = {};
    PrStatus status = prSaslClientStep(client, challenge, &out);
    String text = status == PrStatus_Ok ? String(prTextBufferView(&out)) : String(prStatusName(status));
    prTextBufferReset(&out);
    return text;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("mechanisms are named as servers advertise them, and the strongest offered is chosen") {
    CHECK(prSaslMechanismFromName("scram-sha-256") == PrSaslMechanism_ScramSha256);
    CHECK(prSaslMechanismFromName("SCRAM-SHA-256-PLUS") == PrSaslMechanism_Count);
    CHECK(prSaslMechanismName(PrSaslMechanism_Plain) == "PLAIN");
    PrStringView offered[] = {"CRAM-MD5", "PLAIN", "SCRAM-SHA-256-PLUS", "SCRAM-SHA-256"};
    CHECK(prSaslMechanismChoose(offered, 4) == PrSaslMechanism_ScramSha256);
    CHECK(prSaslMechanismChoose(offered, 2) == PrSaslMechanism_Plain);
    CHECK(prSaslMechanismChoose(offered, 1) == PrSaslMechanism_Count);
    CHECK(prSaslMechanismChoose(nullptr, 0) == PrSaslMechanism_Count);
}

TEST_CASE("SCRAM-SHA-256 replays the exchange of rfc 7677, and verifies the server") {
    PrSaslClient* client = exampleClient();
    CHECK(start(client) == "n,,n=user,r=rOprNGfwEbeRWgbNEkqO");
    CHECK(step(client, kServerFirst) ==
        "c=biws,r=rOprNGfwEbeRWgbNEkqO%hvYDpWUa2RaTCAfuxFIlj)hNlF$k0,p=dHzbZapWIk4jUhN+Ute9ytag9zjfMHgsqmmiz7AndVQ=");
    CHECK(prSaslClientFinish(client, {}) == PrStatus_NotAllowed);
    CHECK(step(client, kServerFinal) == "");
    CHECK(prSaslClientFinish(client, {}) == PrStatus_Ok);
    prSaslClientDestroy(client);
}

TEST_CASE("SCRAM-SHA-256 takes the server-final message as the additional data of success") {
    PrSaslClient* client = exampleClient();
    start(client);
    step(client, kServerFirst);
    CHECK(prSaslClientFinish(client, kServerFinal) == PrStatus_Ok);
    prSaslClientDestroy(client);
}

TEST_CASE("SCRAM-SHA-256 refuses a server that does not prove the password, or that sends what does not parse") {
    PrSaslClient* client = exampleClient();
    start(client);
    step(client, kServerFirst);
    CHECK(step(client, "v=AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=") == "NotAllowed");
    CHECK(prSaslClientFinish(client, {}) == PrStatus_NotAllowed);
    prSaslClientDestroy(client);

    client = exampleClient();
    start(client);
    step(client, kServerFirst);
    CHECK(step(client, "e=invalid-proof") == "NotAllowed");
    prSaslClientDestroy(client);

    // A server nonce that does not extend the client's, a missing salt, an iteration count of zero or of more than the
    // client derives, and a mandatory extension that the client does not understand.
    PrStringView bad[] = {
        "r=other%nonce,s=W22ZaJ0SNY7soEsUEjb6gQ==,i=4096",
        "r=rOprNGfwEbeRWgbNEkqO%x,i=4096",
        "r=rOprNGfwEbeRWgbNEkqO%x,s=W22ZaJ0SNY7soEsUEjb6gQ==,i=0",
        "r=rOprNGfwEbeRWgbNEkqO%x,s=W22ZaJ0SNY7soEsUEjb6gQ==,i=600001",
        "m=ext,r=rOprNGfwEbeRWgbNEkqO%x,s=W22ZaJ0SNY7soEsUEjb6gQ==,i=4096",
    };
    for (PrStringView challenge : bad) {
        client = exampleClient();
        start(client);
        CHECK(step(client, challenge) == "InvalidData");
        prSaslClientDestroy(client);
    }
}

TEST_CASE("SCRAM-SHA-256 escapes its names, and makes a random nonce of its own") {
    PrSaslClientDesc desc = {
        .mechanism = PrSaslMechanism_ScramSha256,
        .username = "a,b=c",
        .password = "p",
        .authorization = "admin",
        .nonce = "",
    };
    PrSaslClient* client = prSaslClientCreate(&desc);
    String first = start(client);
    CHECK(prStringStartsWith(first.view(), "n,a=admin,n=a=2Cb=3Dc,r="));
    CHECK(first.view().size == 24 + 32);
    prSaslClientDestroy(client);
}

TEST_CASE("PLAIN sends its identities and the password at once, and is complete") {
    PrSaslClientDesc desc = {
        .mechanism = PrSaslMechanism_Plain,
        .username = "user",
        .password = "pencil",
        .authorization = "",
        .nonce = "",
    };
    PrSaslClient* client = prSaslClientCreate(&desc);
    CHECK(start(client) == PrStringView("\0user\0pencil", 12));
    CHECK(step(client, "anything") == "InvalidData");
    prSaslClientDestroy(client);
}

TEST_CASE("sasl's public header compiles as C") {
    CHECK(prTestSaslCApi() == 0);
}

TEST_CASE("sasl: XOAUTH2 sends the user and the bearer token, is never chosen, and fails at the server's report") {
    CHECK(prSaslMechanismFromName("xoauth2") == PrSaslMechanism_XOauth2);
    CHECK(prSaslMechanismName(PrSaslMechanism_XOauth2) == "XOAUTH2");
    const PrStringView offered[] = {"XOAUTH2", "PLAIN"};
    CHECK(prSaslMechanismChoose(offered, 2) == PrSaslMechanism_Plain);
    CHECK(prSaslMechanismChoose(offered, 1) == PrSaslMechanism_Count);
    PrSaslClientDesc desc = {
        .mechanism = PrSaslMechanism_XOauth2,
        .username = "someone@example.com",
        .password = "ya29.token",
        .authorization = "",
        .nonce = "",
    };
    PrSaslClient* client = prSaslClientCreate(&desc);
    PrTextBuffer out = {};
    prSaslClientStart(client, &out);
    CHECK(prTextBufferView(&out) == PrStringView("user=someone@example.com\x01" "auth=Bearer ya29.token\x01\x01"));
    CHECK(prSaslClientFinish(client, PrStringView{}) == PrStatus_Ok);
    prTextBufferReset(&out);
    prSaslClientDestroy(client);
    // The server reports a rejected token in a challenge, which the client answers with an empty response, so that the
    // server completes the command with its refusal, and which fails the exchange.
    client = prSaslClientCreate(&desc);
    prSaslClientStart(client, &out);
    prTextBufferReset(&out);
    CHECK(prSaslClientStep(client, "{\"status\":\"401\"}", &out) == PrStatus_Ok);
    CHECK(prTextBufferView(&out).size == 0);
    CHECK(prSaslClientFinish(client, PrStringView{}) == PrStatus_NotAllowed);
    prSaslClientDestroy(client);
}
