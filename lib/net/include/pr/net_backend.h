// The interface that network backends implement. Callers use the functions of pr/net.h, which call these. Only backends
// include this header.

#pragma once

#include "pr/base.h"
#include "pr/clock.h"
#include "pr/net.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The functions of a network's backend, at the start of its state. Each implements the function of pr/net.h that it is
// named for. A null `postBlockingFn` means that the loop is a thread of its own, which prNetPostBlocking waits for.
// `clock` is the clock that the network was created with, whose monotonic time its timers count by.
//
// The core keeps the loop's timers in `timers`, which a backend leaves null. Its loop runs the timers that are due with
// prNetBackendRunTimers, and waits for no longer than prNetBackendTimerWait says. Its destroyFn frees them with
// prNetBackendFreeTimers once the loop has stopped.
struct PrNet {
    void (*destroyFn)(PrNet* net);
    void (*postFn)(PrNet* net, PrNetTaskFn fn, void* PR_NULLABLE context);
    void (*PR_NULLABLE postBlockingFn)(PrNet* net, PrNetTaskFn fn, void* PR_NULLABLE context);
    PrStatus (*connectFn)(PrNet* net, const PrNetConnectDesc* desc, PrNetStream* PR_NULLABLE* PR_NONNULL out);
    PrStatus (*resolveFn)(PrNet* net, PrStringView host, PrNetResolvedFn fn, void* PR_NULLABLE context,
        PrNetResolution* PR_NULLABLE* PR_NONNULL out);
    const PrClock* clock;
    struct PrNetTimers* PR_NULLABLE timers;

    // Null for a network that has no listeners, which prNetListen reports as NotSupported.
    PrStatus (*PR_NULLABLE listenFn)(PrNet* net, const PrNetListenDesc* desc, PrNetListener* PR_NULLABLE* PR_NONNULL out);
};

// The functions of a listener's backend, at the start of its state. Each implements the function of pr/net.h that it is
// named for.
struct PrNetListener {
    void (*destroyFn)(PrNetListener* listener);
    uint16_t (*portFn)(const PrNetListener* listener);
};

// Runs the timers of `net` that are due, each in the order it is due. Call it on the loop.
void prNetBackendRunTimers(PrNet* net);

// Returns the milliseconds on the network's clock until the next timer of `net` is due, zero if one is due, or -1 if
// none is set. Call it on the loop.
double prNetBackendTimerWait(const PrNet* net);

// Frees the timer list of `net`. Its timers must be destroyed already.
void prNetBackendFreeTimers(PrNet* net);

// The functions of a stream's backend, at the start of its state. Each implements the function of pr/net.h that it is
// named for. A null `finishFn` means that the stream cannot end its sending side alone.
struct PrNetStream {
    void (*destroyFn)(PrNetStream* stream);
    void (*setEventFn)(PrNetStream* stream, PrNetStreamFn PR_NULLABLE event, void* PR_NULLABLE context);
    size_t (*readFn)(PrNetStream* stream, uint8_t* output, size_t capacity);
    void (*writeFn)(PrNetStream* stream, PrByteView bytes);
    PrStatus (*PR_NULLABLE finishFn)(PrNetStream* stream);
    size_t (*queuedFn)(const PrNetStream* stream);
    PrNetError (*errorFn)(const PrNetStream* stream);
};

// The functions of a resolution's backend, at the start of its state.
struct PrNetResolution {
    void (*destroyFn)(PrNetResolution* resolution);
};

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
