// WebSockets: messages exchanged both ways with a server over one connection.

#include "pr/websocket.h"

#include "pr/assert.h"
#include "pr/string_ops.h"
#include "pr/utf8.h"
#include "pr/websocket_backend.h"

namespace pr_impl {

namespace {

bool isToken(PrStringView text) {
    if (text.size == 0)
        return false;
    for (size_t i = 0; i < text.size; ++i) {
        if (!prAsciiIsHttpToken(text.data[i]))
            return false;
    }
    return true;
}

// Returns true if each subprotocol is a token and none repeats (websockets/#dom-websocket-websocket).
bool areProtocols(const PrStringView* PR_NULLABLE protocols, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        if (!isToken(protocols[i]))
            return false;
        for (uint32_t k = 0; k < i; ++k) {
            if (protocols[k] == protocols[i])
                return false;
        }
    }
    return true;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prWebSocketNetworkDestroy(PrWebSocketNetwork* PR_NULLABLE network) {
    if (network != nullptr)
        network->destroyFn(network);
}

PrStatus prWebSocketCreate(PrWebSocketNetwork* network, const PrWebSocketDesc* desc,
        PrWebSocket* PR_NULLABLE* PR_NONNULL out) {
    PR_ASSERT(desc->protocols != nullptr || desc->protocolCount == 0);
    *out = nullptr;
    if (!areProtocols(desc->protocols, desc->protocolCount))
        return PrStatus_InvalidData;
    PrStatus status = network->socketCreateFn(network, desc, out);
    PR_ASSERT(status != PrStatus_Ok || *out != nullptr);
    return status;
}

void prWebSocketDestroy(PrWebSocket* PR_NULLABLE socket) {
    if (socket != nullptr)
        socket->destroyFn(socket);
}

PrWebSocketState prWebSocketState(const PrWebSocket* socket) {
    return socket->stateFn(socket);
}

PrStringView prWebSocketProtocol(const PrWebSocket* socket) {
    return socket->protocolFn(socket);
}

size_t prWebSocketBufferedAmount(const PrWebSocket* socket) {
    return socket->bufferedAmountFn(socket);
}

PrStatus prWebSocketSend(PrWebSocket* socket, PrWebSocketMessageKind kind, PrByteView data) {
    PR_ASSERT(data.data != nullptr || data.size == 0);
    PR_ASSERT(kind != PrWebSocketMessageKind_Text || prUtf8Validate(prStringFromBytes(data)) == data.size);
    return socket->sendFn(socket, kind, data);
}

void prWebSocketClose(PrWebSocket* socket, uint16_t code, PrStringView reason) {
    PR_ASSERT(code == 1000 || (code >= 3000 && code <= 4999));
    PR_ASSERT(reason.size <= 123 && prUtf8Validate(reason) == reason.size);
    socket->closeFn(socket, code, reason);
}

PrWebSocketMessage prWebSocketMessage(const PrWebSocket* socket) {
    return socket->messageFn(socket);
}

PrWebSocketCloseInfo prWebSocketCloseInfo(const PrWebSocket* socket) {
    return socket->closeInfoFn(socket);
}
