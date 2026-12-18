#include "pr/net_sockets.h"

int prTestNetCApi(void);

// The public headers compiled as C. A network starts its loop and stops it.
int prTestNetCApi(void) {
    PrClock* clock = prClockManualCreate(0, (PrTimeSystem){0});
    PrNet* net = prNetSocketsCreate(clock);
    prNetDestroy(net);
    prClockDestroy(clock);
    prNetDestroy(NULL);
    prNetStreamDestroy(NULL);
    prNetListenerDestroy(NULL);
    return 0;
}
