// OAuth 2.0 for applications on the user's own device (pr/oauth.h).

#include "pr/oauth.h"

#include "pr/alloc.h"
#include "pr/json.h"
#include "pr/memory.h"
#include "pr/net.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/time.h"
#include "pr/url.h"
#include "pr/url_percent.h"

namespace pr_impl {

namespace {

// The polling interval if the provider specifies none, and the increase for each slow_down response (RFC 8628 section
// 3.5), in seconds.
constexpr uint32_t kDefaultInterval = 5;
constexpr uint32_t kSlowDown = 5;

// The longest interval to which polling slows after failures, in seconds.
constexpr uint32_t kMaxInterval = 60;

// An exchange's state.
enum {
    Stage_AskingCode,               // requesting a device code
    Stage_Waiting,                  // waiting for the poll timer
    Stage_Polling,                  // requesting the tokens
    Stage_Refreshing,               // exchanging the refresh token for new tokens
    Stage_Done,
};
typedef uint8_t Stage;

// An exchange: its copy of the provider, the request awaiting a response, and the values read from responses.
struct OauthExchange {
    PrHttp* http;
    PrOauthFn event;
    void* PR_NULLABLE context;
    PrRawString deviceEndpoint;
    PrRawString tokenEndpoint;
    PrRawString clientId;
    PrRawString scope;
    PrRawString deviceCode;
    PrTextBuffer body;              // of the pending request
    PrClockTime expiresAt;          // when the device code expires, by the network's clock, or absent
    PrHttpExchange* PR_NULLABLE request;
    PrNetTimer* poll;               // asks for the tokens while the sign-in waits for the user
    RawArray<uint8_t> response;
    uint16_t status;
    uint32_t interval;
    Stage stage;
    bool inCallback;
    bool destroyPending;
};

void freeExchange(OauthExchange* exchange) {
    prNetTimerDestroy(exchange->poll);
    prHttpExchangeDestroy(exchange->request);
    prRawStringReset(&exchange->deviceEndpoint);
    prRawStringReset(&exchange->tokenEndpoint);
    prRawStringReset(&exchange->clientId);
    prRawStringReset(&exchange->scope);
    prRawStringReset(&exchange->deviceCode);
    prTextBufferReset(&exchange->body);
    exchange->response.reset();
    prMemoryFree(exchange);
}

// Delivers `event`. Returns false if the callback destroyed the exchange, which is then freed.
bool deliver(OauthExchange* exchange, const PrOauthEvent& event) {
    exchange->inCallback = true;
    exchange->event(exchange->context, &event);
    exchange->inCallback = false;
    if (!exchange->destroyPending)
        return true;
    freeExchange(exchange);
    return false;
}

void fail(OauthExchange* exchange, PrStringView error, PrStringView description) {
    exchange->stage = Stage_Done;
    deliver(exchange, PrOauthEvent{.kind = PrOauthEventKind_Failed, .error = error, .description = description});
}

void exchangeEvent(void* PR_NULLABLE context, PrHttpExchange* request, PrHttpEvent event);

// POSTs a form to `url` with `count` fields, given as alternating names and values in `fields`.
PrStatus post(OauthExchange* exchange, PrStringView url, const PrStringView* fields, uint32_t count) {
    prTextBufferClear(&exchange->body);
    for (uint32_t i = 0; i < count; ++i) {
        if (i != 0)
            prTextBufferAppendChar(&exchange->body, i % 2 == 0 ? '&' : '=');
        size_t encoded = prUrlPercentEncode(fields[i], PrUrlPercentEncodeSet_Form, nullptr, 0);
        uint32_t at = exchange->body.size;
        prTextBufferResize(&exchange->body, at + uint32_t(encoded));
        prUrlPercentEncode(fields[i], PrUrlPercentEncodeSet_Form, exchange->body.data + at, encoded);
    }
    const PrHttpHeader headers[] = {
        {"Content-Type", "application/x-www-form-urlencoded"},
        {"Accept", "application/json"},
    };
    PrHttpRequestDesc desc{
        .method = "POST",
        .url = url,
        .headers = headers,
        .headerCount = 2,
        .body = prStringBytes(prTextBufferView(&exchange->body)),
        .event = exchangeEvent,
        .context = exchange,
    };
    exchange->response.clear();
    exchange->status = 0;
    return prHttpExchangeCreate(exchange->http, &desc, &exchange->request);
}

// Waits the provider's interval before asking for the tokens again.
void wait(OauthExchange* exchange) {
    exchange->stage = Stage_Waiting;
    prNetTimerSet(exchange->poll, double(exchange->interval) * 1000);
}

// Returns the time on the clock of the exchange's network.
PrClockTime nowOf(const OauthExchange* exchange) {
    return prClockNow(prNetClock(prHttpNet(exchange->http)));
}

// Polls again, more slowly, after a poll that could not reach the provider or that the provider failed to answer, as a
// device sign-in does while its code lasts (RFC 8628 section 3.5). Returns false if the exchange is not polling, or its
// code has expired.
bool pollAgain(OauthExchange* exchange) {
    if (exchange->stage != Stage_Polling)
        return false;
    if (!prClockTimeIsNone(exchange->expiresAt) && nowOf(exchange) >= exchange->expiresAt)
        return false;
    // The interval doubles up to a minute, and never shortens: a provider that asked for a longer one keeps it.
    uint32_t doubled = exchange->interval * 2 < kMaxInterval ? exchange->interval * 2 : kMaxInterval;
    if (doubled > exchange->interval)
        exchange->interval = doubled;
    wait(exchange);
    return true;
}

// Asks the provider whether the user has entered the code. A request that cannot be made fails the exchange: its
// endpoint is one that no request can be made to, which waiting does not change.
void poll(void* PR_NULLABLE context) {
    OauthExchange* exchange = static_cast<OauthExchange*>(context);
    if (exchange->stage != Stage_Waiting)
        return;
    exchange->stage = Stage_Polling;
    const PrStringView fields[] = {
        "grant_type", "urn:ietf:params:oauth:grant-type:device_code", "client_id", prRawStringView(&exchange->clientId),
        "device_code", prRawStringView(&exchange->deviceCode),
    };
    if (post(exchange, prRawStringView(&exchange->tokenEndpoint), fields, 6) != PrStatus_Ok)
        fail(exchange, {}, "the provider's token endpoint cannot be reached");
}

// Returns Ok if the exchange may send its secrets to `url`, an https URL, since the endpoints of OAuth take them only
// over TLS (RFC 6749 sections 3.1 and 3.2); NotAllowed for an http URL; InvalidData for one that does not parse; and
// NotSupported for one of another scheme.
PrStatus requestable(PrStringView url) {
    PrUrl* parsed = nullptr;
    if (prUrlCreate(url, nullptr, PrCharset_Utf8, &parsed) != PrStatus_Ok)
        return PrStatus_InvalidData;
    PrStringView scheme = prUrlScheme(parsed);
    PrStatus status = PrStatus_NotSupported;
    if (scheme == "https")
        status = PrStatus_Ok;
    else if (scheme == "http")
        status = PrStatus_NotAllowed;
    prUrlDestroy(parsed);
    return status;
}

// Reads a whole number of seconds from `object`'s `member`, or returns `fallback`.
uint32_t secondsOf(const PrJson* json, PrJsonValueIndex object, PrStringView member, uint32_t fallback) {
    double value = prJsonNumber(json, prJsonMember(json, object, member), double(fallback));
    return value >= 0 && value < 4294967295.0 ? uint32_t(value) : fallback;
}

// Handles the provider's response to a device code request.
void answerCode(OauthExchange* exchange, const PrJson* json, PrJsonValueIndex root) {
    PrStringView code = prJsonString(json, prJsonMember(json, root, "device_code"));
    PrStringView user = prJsonString(json, prJsonMember(json, root, "user_code"));
    // Some providers, such as Google, use verification_url instead.
    PrStringView uri = prJsonString(json, prJsonMember(json, root, "verification_uri"));
    if (uri.isEmpty())
        uri = prJsonString(json, prJsonMember(json, root, "verification_url"));
    if (exchange->status != 200 || code.isEmpty() || user.isEmpty() || uri.isEmpty()) {
        PrStringView error = prJsonString(json, prJsonMember(json, root, "error"));
        PrStringView description = prJsonString(json, prJsonMember(json, root, "error_description"));
        fail(exchange, error, !description.isEmpty() ? description : PrStringView("the provider gave no code"));
        return;
    }
    // The verification page is the authorization server's, where the user signs in (RFC 8628 section 3.2), so it is
    // served over TLS like the endpoints. The caller opens it, and must not open what another scheme would run.
    if (requestable(uri) != PrStatus_Ok) {
        fail(exchange, {}, "the provider's verification page is not an https address");
        return;
    }
    prRawStringReplace(&exchange->deviceCode, code);
    // A provider's interval of zero would have the client ask again at once, as fast as answers come.
    exchange->interval = secondsOf(json, root, "interval", kDefaultInterval);
    if (exchange->interval == 0)
        exchange->interval = 1;
    uint32_t expiresIn = secondsOf(json, root, "expires_in", 0);
    exchange->expiresAt = expiresIn != 0 ? nowOf(exchange) + double(expiresIn) * 1000 : prClockTimeNone();
    wait(exchange);
    deliver(exchange, PrOauthEvent{
        .kind = PrOauthEventKind_Code,
        .userCode = user,
        .verificationUri = uri,
        .message = prJsonString(json, prJsonMember(json, root, "message")),
        .expiresIn = secondsOf(json, root, "expires_in", 0),
    });
}

// Handles the provider's response to a token request.
void answerTokens(OauthExchange* exchange, const PrJson* json, PrJsonValueIndex root) {
    PrStringView access = prJsonString(json, prJsonMember(json, root, "access_token"));
    if (exchange->status == 200 && !access.isEmpty()) {
        exchange->stage = Stage_Done;
        PrJsonValueIndex refresh = prJsonMember(json, root, "refresh_token");
        PrStringView refreshToken{};
        if (prJsonKind(json, refresh) == PrJsonKind_String)
            refreshToken = prJsonString(json, refresh);
        deliver(exchange, PrOauthEvent{
            .kind = PrOauthEventKind_Tokens,
            .accessToken = access,
            .refreshToken = refreshToken,
            .expiresIn = secondsOf(json, root, "expires_in", 0),
        });
        return;
    }
    // The user hasn't entered the code yet. Poll again, more slowly if the provider asks.
    PrStringView error = prJsonString(json, prJsonMember(json, root, "error"));
    bool polling = exchange->stage == Stage_Polling;
    if (polling && (error == "authorization_pending" || error == "slow_down")) {
        if (error == "slow_down")
            exchange->interval += kSlowDown;
        wait(exchange);
        return;
    }
    // A provider that fails, rather than answers, may answer the next poll.
    if (error.isEmpty() && exchange->status >= 500 && pollAgain(exchange))
        return;
    PrStringView description = prJsonString(json, prJsonMember(json, root, "error_description"));
    fail(exchange, error, !description.isEmpty() ? description : PrStringView("the provider gave no token"));
}

// The largest answer that a provider gives, in bytes. A larger one fails the exchange, so that a provider cannot make
// the client hold unbounded input.
constexpr uint32_t kMaxResponse = 1u << 20;

// Reads what has arrived of the answer to `request`. Returns false, having failed the exchange, if it is too large.
bool readResponse(OauthExchange* exchange, PrHttpExchange* request) {
    uint8_t chunk[4096];
    for (size_t read; (read = prHttpExchangeRead(request, chunk, sizeof(chunk))) != 0;) {
        if (exchange->response.count + read > kMaxResponse) {
            prHttpExchangeDestroy(exchange->request);
            exchange->request = nullptr;
            fail(exchange, "", "the provider's answer is too large");
            return false;
        }
        exchange->response.append(chunk, uint32_t(read));
    }
    return true;
}

void exchangeEvent(void* PR_NULLABLE context, PrHttpExchange* request, PrHttpEvent event) {
    OauthExchange* exchange = static_cast<OauthExchange*>(context);
    switch (event) {
        case PrHttpEvent_Response:
            exchange->status = prHttpExchangeStatus(request);
            return;
        case PrHttpEvent_Readable:
            readResponse(exchange, request);
            return;
        case PrHttpEvent_Fail:
            prHttpExchangeDestroy(exchange->request);
            exchange->request = nullptr;
            if (!pollAgain(exchange))
                fail(exchange, "", "the provider could not be reached");
            return;
        default:
            break;
    }
    if (!readResponse(exchange, request))
        return;
    prHttpExchangeDestroy(exchange->request);
    exchange->request = nullptr;
    PrJson* json = prJsonCreate();
    PrStringView text = prStringFromBytes(PrByteView{exchange->response.data, exchange->response.count});
    if (!prJsonParse(json, text, nullptr) || prJsonKind(json, 0) != PrJsonKind_Object) {
        prJsonDestroy(json);
        // A server's error page is no answer of the provider's.
        if (exchange->status >= 500 && pollAgain(exchange))
            return;
        fail(exchange, "", "the provider's answer does not parse");
        return;
    }
    if (exchange->stage == Stage_AskingCode)
        answerCode(exchange, json, 0);
    else
        answerTokens(exchange, json, 0);
    prJsonDestroy(json);
}

OauthExchange* create(PrHttp* http, const PrOauthProvider* provider, PrOauthFn event, void* PR_NULLABLE context) {
    OauthExchange* exchange = allocZeroed<OauthExchange>();
    exchange->http = http;
    exchange->event = event;
    exchange->context = context;
    exchange->deviceEndpoint = prRawStringCopy(provider->deviceEndpoint);
    exchange->tokenEndpoint = prRawStringCopy(provider->tokenEndpoint);
    exchange->clientId = prRawStringCopy(provider->clientId);
    exchange->scope = prRawStringCopy(provider->scope);
    exchange->poll = prNetTimerCreate(prHttpNet(http), poll, exchange);
    exchange->interval = kDefaultInterval;
    exchange->stage = Stage_AskingCode;
    return exchange;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

struct PrOauthExchange : OauthExchange {};

PrStatus prOauthExchangeBeginSignIn(PrHttp* http, const PrOauthProvider* provider, PrOauthFn event, void* PR_NULLABLE context,
        PrOauthExchange* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    // The token endpoint is polled only later, so it is checked now, where its failure can be returned.
    PrStatus status = requestable(provider->deviceEndpoint);
    if (status == PrStatus_Ok)
        status = requestable(provider->tokenEndpoint);
    if (status != PrStatus_Ok)
        return status;
    OauthExchange* exchange = create(http, provider, event, context);
    const PrStringView fields[] = {
        "client_id", prRawStringView(&exchange->clientId), "scope", prRawStringView(&exchange->scope),
    };
    status = post(exchange, prRawStringView(&exchange->deviceEndpoint), fields, 4);
    if (status != PrStatus_Ok) {
        freeExchange(exchange);
        return status;
    }
    *out = static_cast<PrOauthExchange*>(exchange);
    return PrStatus_Ok;
}

PrStatus prOauthExchangeBeginRefresh(PrHttp* http, const PrOauthProvider* provider, PrStringView refreshToken, PrOauthFn event,
        void* PR_NULLABLE context, PrOauthExchange* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrStatus checked = requestable(provider->tokenEndpoint);
    if (checked != PrStatus_Ok)
        return checked;
    OauthExchange* exchange = create(http, provider, event, context);
    exchange->stage = Stage_Refreshing;
    const PrStringView fields[] = {
        "grant_type", "refresh_token", "client_id", prRawStringView(&exchange->clientId), "refresh_token", refreshToken, "scope",
        prRawStringView(&exchange->scope),
    };
    PrStatus status = post(exchange, prRawStringView(&exchange->tokenEndpoint), fields, 8);
    if (status != PrStatus_Ok) {
        freeExchange(exchange);
        return status;
    }
    *out = static_cast<PrOauthExchange*>(exchange);
    return PrStatus_Ok;
}

void prOauthExchangeDestroy(PrOauthExchange* PR_NULLABLE exchange) {
    if (exchange == nullptr)
        return;
    prHttpExchangeDestroy(exchange->request);
    exchange->request = nullptr;
    prNetTimerCancel(exchange->poll);
    if (exchange->inCallback)
        exchange->destroyPending = true;
    else
        freeExchange(exchange);
}
