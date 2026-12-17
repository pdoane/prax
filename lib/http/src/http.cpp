// HTTP exchanges: a request sent and its response received, over the connections of a network.

#include "pr/http.h"

#include "pr/assert.h"
#include "pr/http_backend.h"

PrNet* prHttpNet(const PrHttp* http) {
    return http->net;
}

uint32_t prHttpWaitingCount(const PrHttp* http) {
    return http->waitingCountFn(http);
}

void prHttpDestroy(PrHttp* PR_NULLABLE http) {
    if (http != nullptr)
        http->destroyFn(http);
}

PrStatus prHttpExchangeCreate(PrHttp* http, const PrHttpRequestDesc* desc, PrHttpExchange* PR_NULLABLE* PR_NONNULL out) {
    PR_ASSERT(desc->headers != nullptr || desc->headerCount == 0);
    PR_ASSERT(desc->body.data != nullptr || desc->body.size == 0);
    *out = nullptr;
    PrStatus status = http->exchangeCreateFn(http, desc, out);
    PR_ASSERT(status != PrStatus_Ok || *out != nullptr);
    return status;
}

void prHttpExchangeDestroy(PrHttpExchange* PR_NULLABLE exchange) {
    if (exchange != nullptr)
        exchange->destroyFn(exchange);
}

uint16_t prHttpExchangeStatus(const PrHttpExchange* exchange) {
    return exchange->statusFn(exchange);
}

uint32_t prHttpExchangeHeaderCount(const PrHttpExchange* exchange) {
    return exchange->headerCountFn(exchange);
}

PrHttpHeader prHttpExchangeHeader(const PrHttpExchange* exchange, uint32_t index) {
    PR_ASSERT(index < prHttpExchangeHeaderCount(exchange));
    return exchange->headerFn(exchange, index);
}

size_t prHttpExchangeRead(PrHttpExchange* exchange, uint8_t* PR_NULLABLE output, size_t capacity) {
    PR_ASSERT(output != nullptr || capacity == 0);
    if (capacity == 0)
        return 0;
    return exchange->readFn(exchange, output, capacity);
}

PrNetError prHttpExchangeError(const PrHttpExchange* exchange) {
    return exchange->errorFn(exchange);
}

PrStringView prHttpExchangeProtocol(const PrHttpExchange* exchange) {
    return exchange->protocolFn(exchange);
}
