// SASL clients: PLAIN (RFC 4616) and SCRAM-SHA-256 (RFC 5802 and RFC 7677).

#include "pr/sasl.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/base64.h"
#include "pr/digest_hmac.h"
#include "pr/digest_pbkdf2.h"
#include "pr/digest_sha256.h"
#include "pr/mem.h"
#include "pr/random.h"
#include "pr/string_ops.h"

namespace pr_impl {

// An exchange's progress.
enum {
    SaslStage_Initial,      // the first message has not been written
    SaslStage_Started,      // the first message is written; SCRAM waits for the server-first message
    SaslStage_Proved,       // SCRAM sent its proof and waits for the server-final message
    SaslStage_Complete,     // nothing more is needed from the server: PLAIN, or SCRAM after verifying it
    SaslStage_Failed,
};
typedef uint8_t SaslStage;

struct SaslClient {
    PrSaslMechanism mechanism;
    SaslStage stage;
    PrTextBuffer username;
    PrTextBuffer password;
    PrTextBuffer authorization;
    PrTextBuffer nonce;

    // SCRAM's GS2 header and client-first-message-bare, which the AuthMessage includes (RFC 5802 section 3).
    PrTextBuffer header;
    PrTextBuffer firstBare;
    uint8_t serverSignature[kPrDigestSha256Bytes];
};

namespace {

constexpr PrStringView kMechanismNames[PrSaslMechanism_Count] = {"SCRAM-SHA-256", "PLAIN", "XOAUTH2"};

// The most SCRAM iterations that a server may request: as many as OWASP recommends for PBKDF2-HMAC-SHA256, far above
// the 4096 that RFC 7677 asks for. The client derives the key during the exchange, on the network's loop, so the server
// would otherwise choose how long the loop stalls.
constexpr uint32_t kMaxIterations = 600000;

// The number of random bytes in a client nonce.
constexpr size_t kNonceBytes = 24;

void appendBase64(PrStringView bytes, PrTextBuffer* out) {
    size_t size = prBase64EncodedSize(bytes.size);
    prTextBufferReserve(out, uint32_t(size));
    prBase64Encode(bytes, out->data + out->size, size);
    out->size += uint32_t(size);
}

// Appends `name` as a SCRAM saslname, which escapes `,` and `=` (RFC 5802 section 5.1).
void appendSaslName(PrStringView name, PrTextBuffer* out) {
    for (char c : name) {
        if (c == ',')
            prTextBufferAppend(out, "=2C");
        else if (c == '=')
            prTextBufferAppend(out, "=3D");
        else
            prTextBufferAppendChar(out, c);
    }
}

// Returns the value of attribute `name` in a SCRAM message, such as "abc" for "r" in "r=abc,s=...", or the null view if
// the attribute is absent.
PrStringView attribute(PrStringView message, char name) {
    for (size_t at = 0; at < message.size;) {
        size_t end = at + prStringFindByte(prStringFrom(message, at), ',');
        if (end - at >= 2 && message.data[at] == name && message.data[at + 1] == '=')
            return prStringSlice(message, at + 2, end - at - 2);
        at = end + 1;
    }
    return {};
}

// Decodes the base64 `text` into `out`, which has room for `capacity` bytes, and returns the decoded size, or SIZE_MAX
// if `text` is invalid or does not fit.
size_t decodeBase64(PrStringView text, uint8_t* out, size_t capacity) {
    size_t size = 0;
    if (prBase64DecodedCapacity(text.size) > capacity || !prBase64Decode(text, reinterpret_cast<char*>(out), capacity, &size))
        return SIZE_MAX;
    return size;
}

void startScram(SaslClient* client, PrTextBuffer* out) {
    if (client->nonce.size == 0) {
        uint8_t random[kNonceBytes];
        prRandomBytes(random, sizeof(random));
        appendBase64(PrStringView(reinterpret_cast<const char*>(random), sizeof(random)), &client->nonce);
    }
    // "n": the client does not support channel binding (RFC 5802 section 7).
    prTextBufferAppend(&client->header, "n,");
    if (client->authorization.size != 0) {
        prTextBufferAppend(&client->header, "a=");
        appendSaslName(prTextBufferView(&client->authorization), &client->header);
    }
    prTextBufferAppendChar(&client->header, ',');
    prTextBufferAppend(&client->firstBare, "n=");
    appendSaslName(prTextBufferView(&client->username), &client->firstBare);
    prTextBufferAppend(&client->firstBare, ",r=");
    prTextBufferAppend(&client->firstBare, prTextBufferView(&client->nonce));
    prTextBufferAppend(out, prTextBufferView(&client->header));
    prTextBufferAppend(out, prTextBufferView(&client->firstBare));
}

// Answers the server-first message with the client-final message (RFC 5802 sections 3 and 5.1).
PrStatus proveScram(SaslClient* client, PrStringView serverFirst, PrTextBuffer* out) {
    if (!attribute(serverFirst, 'm').isNull())
        return PrStatus_InvalidData;
    PrStringView nonce = attribute(serverFirst, 'r');
    PrStringView saltText = attribute(serverFirst, 's');
    PrStringView iterationText = attribute(serverFirst, 'i');
    PrStringView clientNonce = prTextBufferView(&client->nonce);
    if (nonce.size <= clientNonce.size || !prStringStartsWith(nonce, clientNonce) || iterationText.size == 0 ||
            iterationText.size > 9)
        return PrStatus_InvalidData;
    uint32_t iterations = 0;
    for (char c : iterationText) {
        if (!prAsciiIsDigit(c))
            return PrStatus_InvalidData;
        iterations = iterations * 10 + uint32_t(c - '0');
    }
    uint8_t salt[256];
    size_t saltSize = decodeBase64(saltText, salt, sizeof(salt));
    if (iterations == 0 || iterations > kMaxIterations || saltSize == SIZE_MAX || saltSize == 0)
        return PrStatus_InvalidData;

    // SaltedPassword, and the keys derived from it.
    PrStringView password = prTextBufferView(&client->password);
    uint8_t salted[kPrDigestSha256Bytes];
    prDigestPbkdf2HmacSha256(prStringBytes(password), PrByteView(salt, saltSize), iterations, salted, sizeof(salted));
    uint8_t clientKey[kPrDigestSha256Bytes];
    prDigestHmacSha256(PrByteView(salted, sizeof(salted)), prStringBytes("Client Key"), clientKey);
    uint8_t storedKey[kPrDigestSha256Bytes];
    prDigestSha256(PrByteView(clientKey, sizeof(clientKey)), storedKey);
    uint8_t serverKey[kPrDigestSha256Bytes];
    prDigestHmacSha256(PrByteView(salted, sizeof(salted)), prStringBytes("Server Key"), serverKey);

    // client-final-message-without-proof, and the AuthMessage that both signatures cover.
    PrTextBuffer final = {};
    prTextBufferAppend(&final, "c=");
    appendBase64(prTextBufferView(&client->header), &final);
    prTextBufferAppend(&final, ",r=");
    prTextBufferAppend(&final, nonce);
    PrDigestHmacSha256 hmac;
    uint8_t clientSignature[kPrDigestSha256Bytes];
    prDigestHmacSha256Begin(&hmac, PrByteView(storedKey, sizeof(storedKey)));
    PrDigestHmacSha256 serverHmac;
    prDigestHmacSha256Begin(&serverHmac, PrByteView(serverKey, sizeof(serverKey)));
    PrStringView parts[] = {prTextBufferView(&client->firstBare), ",", serverFirst, ",", prTextBufferView(&final)};
    for (PrStringView part : parts) {
        prDigestHmacSha256Update(&hmac, prStringBytes(part));
        prDigestHmacSha256Update(&serverHmac, prStringBytes(part));
    }
    prDigestHmacSha256End(&hmac, clientSignature);
    prDigestHmacSha256End(&serverHmac, client->serverSignature);

    uint8_t proof[kPrDigestSha256Bytes];
    for (size_t i = 0; i < sizeof(proof); ++i)
        proof[i] = clientKey[i] ^ clientSignature[i];
    prTextBufferAppend(out, prTextBufferView(&final));
    prTextBufferAppend(out, ",p=");
    appendBase64(PrStringView(reinterpret_cast<const char*>(proof), sizeof(proof)), out);
    prTextBufferReset(&final);
    client->stage = SaslStage_Proved;
    return PrStatus_Ok;
}

// Verifies the server's signature in the server-final message (RFC 5802 section 3).
PrStatus verifyScram(SaslClient* client, PrStringView serverFinal) {
    if (!attribute(serverFinal, 'e').isNull())
        return PrStatus_NotAllowed;
    PrStringView verifier = attribute(serverFinal, 'v');
    uint8_t signature[64];
    size_t size = verifier.isNull() ? SIZE_MAX : decodeBase64(verifier, signature, sizeof(signature));
    if (size == SIZE_MAX)
        return PrStatus_InvalidData;
    if (size != kPrDigestSha256Bytes || !prMemEqualsSecret(signature, client->serverSignature, size))
        return PrStatus_NotAllowed;
    client->stage = SaslStage_Complete;
    return PrStatus_Ok;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrSaslClient : SaslClient {};

PrSaslMechanism prSaslMechanismFromName(PrStringView name) {
    for (PrSaslMechanism mechanism = 0; mechanism < PrSaslMechanism_Count; ++mechanism) {
        if (prAsciiEqualsFold(kMechanismNames[mechanism], name))
            return mechanism;
    }
    return PrSaslMechanism_Count;
}

PrStringView prSaslMechanismName(PrSaslMechanism mechanism) {
    return mechanism < PrSaslMechanism_Count ? kMechanismNames[mechanism] : PrStringView{};
}

PrSaslMechanism prSaslMechanismChoose(const PrStringView* PR_NULLABLE offered, uint32_t count) {
    PrSaslMechanism best = PrSaslMechanism_Count;
    for (uint32_t i = 0; i < count; ++i) {
        PrSaslMechanism mechanism = prSaslMechanismFromName(offered[i]);
        if (mechanism < best && mechanism != PrSaslMechanism_XOauth2)
            best = mechanism;
    }
    return best;
}

PrSaslClient* prSaslClientCreate(const PrSaslClientDesc* desc) {
    PR_ASSERT(desc->mechanism < PrSaslMechanism_Count);
    PrSaslClient* client = allocZeroed<PrSaslClient>();
    client->mechanism = desc->mechanism;
    prTextBufferAppend(&client->username, desc->username);
    prTextBufferAppend(&client->password, desc->password);
    prTextBufferAppend(&client->authorization, desc->authorization);
    prTextBufferAppend(&client->nonce, desc->nonce);
    return client;
}

void prSaslClientDestroy(PrSaslClient* PR_NULLABLE client) {
    if (client == nullptr)
        return;
    prTextBufferReset(&client->username);
    prTextBufferReset(&client->password);
    prTextBufferReset(&client->authorization);
    prTextBufferReset(&client->nonce);
    prTextBufferReset(&client->header);
    prTextBufferReset(&client->firstBare);
    prMemoryFree(client);
}

void prSaslClientStart(PrSaslClient* client, PrTextBuffer* out) {
    PR_ASSERT(client->stage == SaslStage_Initial);
    if (client->mechanism == PrSaslMechanism_Plain) {
        // authzid NUL authcid NUL passwd (RFC 4616 section 2).
        prTextBufferAppend(out, prTextBufferView(&client->authorization));
        prTextBufferAppendChar(out, '\0');
        prTextBufferAppend(out, prTextBufferView(&client->username));
        prTextBufferAppendChar(out, '\0');
        prTextBufferAppend(out, prTextBufferView(&client->password));
        client->stage = SaslStage_Complete;
        return;
    }
    if (client->mechanism == PrSaslMechanism_XOauth2) {
        // "user=" user ^A "auth=Bearer " token ^A ^A.
        prTextBufferAppend(out, "user=");
        prTextBufferAppend(out, prTextBufferView(&client->username));
        prTextBufferAppend(out, "\x01" "auth=Bearer ");
        prTextBufferAppend(out, prTextBufferView(&client->password));
        prTextBufferAppend(out, "\x01\x01");
        client->stage = SaslStage_Complete;
        return;
    }
    startScram(client, out);
    client->stage = SaslStage_Started;
}

PrStatus prSaslClientStep(PrSaslClient* client, PrStringView challenge, PrTextBuffer* out) {
    PrStatus status = PrStatus_InvalidData;
    // An XOAUTH2 server that refuses the token sends its reason as a challenge, which the client answers with an empty
    // response, so that the server completes the command with its refusal.
    if (client->mechanism == PrSaslMechanism_XOauth2 && client->stage == SaslStage_Complete) {
        client->stage = SaslStage_Failed;
        return PrStatus_Ok;
    }
    if (client->stage == SaslStage_Started)
        status = proveScram(client, challenge, out);
    else if (client->stage == SaslStage_Proved)
        status = verifyScram(client, challenge);
    if (status != PrStatus_Ok)
        client->stage = SaslStage_Failed;
    return status;
}

PrStatus prSaslClientFinish(PrSaslClient* client, PrStringView additional) {
    if (client->stage == SaslStage_Proved && additional.size != 0 && verifyScram(client, additional) != PrStatus_Ok)
        client->stage = SaslStage_Failed;
    return client->stage == SaslStage_Complete ? PrStatus_Ok : PrStatus_NotAllowed;
}
