// How Courier's accounts sign in (account.h).

#include "apps/courier/account.h"

#include "pr/ascii.h"
#include "pr/file.h"
#include "pr/mail_microsoft.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

namespace courier {

String storedSecret(PrMailSignIn by, PrStringView secret) {
    String stored = by == PrMailSignIn_Token ? "token:" : "password:";
    stored.append(secret);
    return stored;
}

bool secretFor(PrStringView stored, PrMailSignIn by, PrStringView* secret) {
    PrStringView prefix = by == PrMailSignIn_Token ? "token:" : "password:";
    *secret = PrStringView{};
    if (!prStringStartsWith(stored, prefix))
        return false;
    *secret = prStringFrom(stored, prefix.size);
    return true;
}

PrOauthProvider MicrosoftProvider::provider() const {
    return PrOauthProvider{
        .deviceEndpoint = deviceEndpoint,
        .tokenEndpoint = tokenEndpoint,
        .clientId = clientId,
        .scope = scope,
    };
}

MicrosoftProvider microsoftProvider(const SignIn& signIn) {
    PrTextBuffer device = {};
    PrTextBuffer token = {};
    prMailMicrosoftEndpoints(signIn.tenant, &device, &token);
    MicrosoftProvider provider;
    provider.deviceEndpoint = prTextBufferView(&device);
    provider.tokenEndpoint = prTextBufferView(&token);
    provider.clientId = signIn.clientId;
    provider.scope = kPrMailMicrosoftScope;
    prTextBufferReset(&device);
    prTextBufferReset(&token);
    return provider;
}

} // namespace courier
