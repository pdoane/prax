// Networks: connections to hosts, and the loop that runs their callbacks.
//
// A network owns a loop, which is one thread or one serial queue. The loop runs every callback of the network's
// streams, and of every layer built over the network, one at a time. A callback never runs during the call that caused
// it. A network and its streams are used on the loop, except for prNetPost, prNetPostBlocking and prNetDestroy.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/clock.h"
#include "pr/net_address.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A source of connections, with its loop. Each backend provides its own constructor.
typedef struct PrNet PrNet;

// A connection that carries bytes both ways, in order, such as a TCP connection or a TLS session over one.
typedef struct PrNetStream PrNetStream;

// What happened to a stream. Each event is delivered once, except Readable and Writable.
enum {
    PrNetStreamEvent_Open,      // the connection is established, and the bytes written so far are being sent
    PrNetStreamEvent_Readable,  // bytes arrived while none were waiting to be read
    PrNetStreamEvent_Writable,  // every byte written so far was handed to the transport
    PrNetStreamEvent_End,       // the peer sends nothing more; the bytes that arrived before can still be read
    PrNetStreamEvent_Fail,      // the stream failed, for the reason that prNetStreamError gives, and ends
};
typedef uint8_t PrNetStreamEvent;

// Why a stream failed.
enum {
    PrNetError_None,
    PrNetError_NameNotResolved, // the host's name has no address
    PrNetError_Refused,         // the host refused the connection
    PrNetError_Unreachable,     // no route reaches the host
    PrNetError_TimedOut,
    PrNetError_Reset,           // the peer or a middlebox aborted the connection
    PrNetError_Protocol,        // the protocol that the stream runs failed, and the layer that runs it says why
    PrNetError_Blocked,         // a layer's policy refused the request or its response, as a failed CORS check does
    PrNetError_Io,              // the system failed in another way
};
typedef uint8_t PrNetError;

// Called on the network's loop with each event of `stream`.
typedef void (*PrNetStreamFn)(void* PR_NULLABLE context, PrNetStream* stream, PrNetStreamEvent event);

// Called on the network's loop with the context that prNetPost was given.
typedef void (*PrNetTaskFn)(void* PR_NULLABLE context);

// What a connection is made to.
typedef struct PrNetConnectDesc {
    PrStringView host;              // a domain name, or an IPv4 or IPv6 address
    uint16_t port;

    // Called with the stream's events, with its context.
    PrNetStreamFn PR_NULLABLE event;
    void* PR_NULLABLE context;
} PrNetConnectDesc;

// Stops the loop and frees the network. Its streams, and every layer built over it, must be destroyed first. Called
// from a thread other than the loop's. The tasks that were posted before run first.
void prNetDestroy(PrNet* PR_NULLABLE net);

// Runs `fn` with `context` on the loop, after the tasks posted before it. Any thread may call it.
void prNetPost(PrNet* net, PrNetTaskFn fn, void* PR_NULLABLE context);

// Runs `fn` with `context` on the loop, after the tasks posted before it, and returns once `fn` has returned, as an
// owner does to destroy what lives on the loop. Any thread but the loop's may call it. A network whose loop runs on its
// owner's thread (prNetNullCreate) runs the loop during the call.
void prNetPostBlocking(PrNet* net, PrNetTaskFn fn, void* PR_NULLABLE context);

// Starts a connection to `desc`'s host, and writes its stream to `*out`. The stream delivers Open once it connects, or
// Fail if it cannot. A name that resolves to several addresses is tried at each in turn. Returns InvalidData for a host
// that is neither a domain name nor an address. On failure, `*out` is null.
PrStatus prNetConnect(PrNet* net, const PrNetConnectDesc* desc, PrNetStream* PR_NULLABLE* PR_NONNULL out);

// A name being resolved.
typedef struct PrNetResolution PrNetResolution;

// Called on the network's loop with the addresses that a name resolved to, in the order that the system prefers, or
// with none and why. The addresses are valid only during the call.
typedef void (*PrNetResolvedFn)(void* PR_NULLABLE context, PrNetError error, const PrNetAddress* PR_NULLABLE addresses,
    uint32_t count);

// Starts resolving `host`, a domain name or an address, and writes the resolution to `*out`. `fn` is called once with
// the result, after the call returns. Returns InvalidData for a host that is neither. On failure, `*out` is null.
PrStatus prNetResolve(PrNet* net, PrStringView host, PrNetResolvedFn fn, void* PR_NULLABLE context,
    PrNetResolution* PR_NULLABLE* PR_NONNULL out);

// Abandons the resolution if its result has not arrived, and frees it. `fn` is not called after. A resolution may be
// destroyed during its own `fn`.
void prNetResolutionDestroy(PrNetResolution* PR_NULLABLE resolution);

// A source of the connections that peers make to a local address.
typedef struct PrNetListener PrNetListener;

// Called on the network's loop with each connection that arrives at `listener`, as a stream that is open, which the
// function owns and gives a callback (prNetStreamSetEvent). The stream delivers no Open, and its first Readable comes
// after the function returns.
typedef void (*PrNetAcceptFn)(void* PR_NULLABLE context, PrNetListener* listener, PrNetStream* stream);

// Where a listener listens, and what it hands its connections to. `host` is a numeric address, such as 127.0.0.1 for
// the loopback, ::1 for IPv6's, or 0.0.0.0 for every interface. A `port` of zero takes one that the system chooses.
typedef struct PrNetListenDesc {
    PrStringView host;
    uint16_t port;
    PrNetAcceptFn accept;
    void* PR_NULLABLE context;
} PrNetListenDesc;

// Starts listening at `desc`'s address, and writes the listener to `*out`. Returns InvalidData for a host that is no
// numeric address, NotAllowed for an address that is in use or that the process may not take, and NotSupported if the
// network has no listeners. On failure, `*out` is null.
PrStatus prNetListen(PrNet* net, const PrNetListenDesc* desc, PrNetListener* PR_NULLABLE* PR_NONNULL out);

// Stops listening and frees the listener. The connections that it accepted stay open. A listener may be destroyed
// during its own accept function.
void prNetListenerDestroy(PrNetListener* PR_NULLABLE listener);

// Returns the port that the listener listens on, the system's choice if the listener asked for none.
uint16_t prNetListenerPort(const PrNetListener* listener);

// Closes the stream at once, without waiting for queued bytes, and frees it. Its callback is not called again. A stream
// may be destroyed during its own callback.
void prNetStreamDestroy(PrNetStream* PR_NULLABLE stream);

// Replaces the callback that the stream's events are delivered to, as a layer does that takes over a stream.
void prNetStreamSetEvent(PrNetStream* stream, PrNetStreamFn PR_NULLABLE event, void* PR_NULLABLE context);

// Copies up to `capacity` bytes that arrived into `output`, and returns how many it copied. Returns zero once every
// byte that arrived has been read. Readable is delivered again only when more bytes arrive after that.
size_t prNetStreamRead(PrNetStream* stream, uint8_t* PR_NULLABLE output, size_t capacity);

// Queues a copy of `bytes` to be sent after the bytes written before. A write before Open is sent once the stream
// opens. A write after Fail, or after prNetStreamFinish, is dropped.
void prNetStreamWrite(PrNetStream* stream, PrByteView bytes);

// Ends what the stream sends, once the queued bytes are sent: a TCP FIN, or a TLS close_notify. The stream can still
// read until the peer ends. Returns NotSupported, and changes nothing, if the stream cannot end its sending side while
// it reads. Such a stream ends both sides when it is destroyed.
PrStatus prNetStreamFinish(PrNetStream* stream);

// Returns the number of bytes written that the stream has not yet handed to its transport.
size_t prNetStreamQueued(const PrNetStream* stream);

// Returns why the stream failed, or None if it has not.
PrNetError prNetStreamError(const PrNetStream* stream);

// Which way bytes went over a stream.
enum {
    PrNetDirection_Received,
    PrNetDirection_Sent,
};
typedef uint8_t PrNetDirection;

// Reports the bytes that a traced stream read or wrote, as `direction` says. They are valid only during the call.
typedef void (*PrNetTraceBytesFn)(void* PR_NULLABLE context, PrNetDirection direction, PrByteView bytes);

// Reports that a traced stream was destroyed. It is the last call.
typedef void (*PrNetTraceDestroyedFn)(void* PR_NULLABLE context);

// The callbacks of a traced stream.
typedef struct PrNetTrace {
    PrNetTraceBytesFn bytes;
    PrNetTraceDestroyedFn PR_NULLABLE destroyed;
    void* PR_NULLABLE context;
} PrNetTrace;

// Creates a stream that wraps `inner`, taking ownership of it. The stream reads, writes and reports events as `inner`
// does, and also reports each write and read to `trace`, which it copies, in order, for tools that inspect a protocol.
// Destroying the stream destroys `inner` and calls `trace->destroyed`, which frees whatever the trace holds.
PrNetStream* prNetStreamTrace(PrNetStream* inner, const PrNetTrace* trace);

// ---------------------------------------------------------------------------------------------------------------------
// Timers
//
// A timer runs a task on a network's loop once its time comes, as a connection's retry or a token's renewal waits. It
// counts by the monotonic time of the clock that the network was created with (pr/clock.h). Use a timer on its
// network's loop only.

// A timer of a network's loop.
typedef struct PrNetTimer PrNetTimer;

// Creates a timer of `net` that calls `fn` with `context` on the loop each time it fires. It starts unset.
PrNetTimer* prNetTimerCreate(PrNet* net, PrNetTaskFn fn, void* PR_NULLABLE context);

// Destroys the timer, which then does not fire. Destroy a network's timers before the network.
void prNetTimerDestroy(PrNetTimer* PR_NULLABLE timer);

// Sets the timer to fire once, `milliseconds` from now, in place of any time that it was set to before.
void prNetTimerSet(PrNetTimer* timer, double milliseconds);

// Unsets the timer, if it is set.
void prNetTimerCancel(PrNetTimer* timer);

// Returns true if the timer is set to fire.
bool prNetTimerIsSet(const PrNetTimer* timer);

// Returns the clock that `net` was created with, whose monotonic time its timers count by.
const PrClock* prNetClock(const PrNet* net);

// Tells `net` that its clock moved by more than the time that passed, as a manual or virtual clock that its owner moves
// does, so that its loop runs the timers that are due now rather than when it would have looked next. Any thread may
// call it.
void prNetClockMoved(PrNet* net);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
