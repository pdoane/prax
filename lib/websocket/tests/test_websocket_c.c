#include "pr/websocket.h"
#include "pr/websocket_builtin.h"
#include "pr/websocket_select.h"

int prTestWebSocketCApi(void);

// The public headers compiled as C. Destroying nothing does nothing, and the backends name themselves.
int prTestWebSocketCApi(void) {
    prWebSocketNetworkDestroy(NULL);
    prWebSocketDestroy(NULL);
    const PrBackendInterface* networks = prWebSocketNetworkSelectInterface();
    int result = prBackendFromName(networks, PR_SV("builtin")) != PrWebSocketNetworkBackend_Builtin;
    result |= !prBackendIsBuilt(networks, PrWebSocketNetworkBackend_Default);
    return result;
}
