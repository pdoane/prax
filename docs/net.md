# Networking

`lib/net` gives connections to hosts and the loop that runs their callbacks (`pr/net.h`). The protocol libraries are
layers over it: `lib/tls` secures a stream, `lib/http`, `lib/imap` and `lib/smtp` speak their protocols over one, and
`lib/dns`, `lib/oauth` and the mail sessions (`lib/mail`) are built from those. A layer may own objects of the layers
below it and report to its owner through callbacks.

## The loop

A network owns one loop, which runs every callback of every object built over the network, one at a time. A callback
never runs during the call that caused it. Objects on the loop are used on the loop. The only calls from other threads
are those that a header names, such as posting a task (`prNetPost`).

## Object lifetime

Every object on the loop follows the same rules, whichever library defines it.

- The owner may destroy an object at any time on the loop: between callbacks, during one of the object's own callbacks,
  or during a callback of an object that the object owns.
- Once destroy returns, no callback of the object runs, and none of the objects that it owned reports to it.
- A callback may destroy objects other than the one that called it, including that object's owner.
- Destroying objects in any order is safe. An owner destroys what it owns. An object never outlives the network.

The layers share one mechanism for these rules, which `lib/net` provides. A layer does not invent its own.

## Peers

The other end of a connection is not trusted (`docs/security.md`).

- Every wait on a peer ends: a connection, a handshake, a reply and a transfer each time out when the peer stops making
  progress. A peer that sends slowly but steadily is not cut off.
- Memory for a peer's input is bounded. A peer that sends more than a protocol allows fails the connection; it never
  makes the client buffer without limit.
- A parser reads any byte sequence. Malformed input fails the operation or the connection with an error. It never
  crashes, hangs or reads out of bounds.

## Testing

The null network (`pr/net_null.h`) runs the loop on the caller's thread, with simulated time, so that a test controls
every event and every timer. Each layer is tested over it against scripted peers, including peers that stall,
disconnect at each step, or send malformed and oversized input.
