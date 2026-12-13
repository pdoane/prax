# Mail

`lib/mail` turns IMAP (`lib/imap`), SMTP (`lib/smtp`) and MIME (`lib/mime`) into a mail client's model of an account.
The IMAP server is the authority on the account's mail. A local store, a database (`docs/storage.md`), caches what the
server reported so that the client is fast and works offline. The store also holds the user's work until a server
acknowledges it.

The library has two public objects:

| object | header | responsibility |
| --- | --- | --- |
| store | `pr/mail_store.h` | each account's cache and handoffs, shared by any number of processes |
| session | `pr/mail_session.h` | one account online: its IMAP and SMTP connections, the user's actions, and draining its handoffs |

A client reads mail from the store, writes handoffs to the store, and asks the session for everything else.

## Model

Most of the library is a pipe: the user's actions go to the server, and the store changes when the server responds.
Extra work is limited to four areas:

1. **Reconnecting.** A lost connection is made again, after a delay that backs off.
2. **Handoffs.** Work that the user would lose if a server never received it is written to the store first. It leaves
   the store only when a server acknowledges it.
3. **Reporting.** Every failure reaches the client with a reason.
4. **Duplicates over loss.** If the library cannot tell whether a server received something, it sends it again. A
   duplicate message is an acceptable outcome of a failure. A lost message is not.

Anything outside these areas needs a reason in this document before it goes in the code.

## The store

**The cache** holds folders, message summaries, flags and message bytes, as the server reported them. Only the session
writes the cache, and only from server responses. A cache write is an ordered commit, since the session can read it
from the server again.

**Handoffs** hold the user's work that no server has acknowledged. A handoff has an account, a destination, the
message's bytes and its Message-ID. It is written with a durable commit before the call that writes it returns. There
are two destinations:

- **Submit:** SMTP submission. The client writes one when the user sends a message.
- **Append to a folder role (Drafts or Sent):** IMAP `APPEND` to the account's folder with that role, after which the
  folder's other copies with the same Message-ID are deleted. The client writes one for Drafts when it autosaves a
  draft. The session writes one for Sent when a submission is accepted, unless the provider files sent mail itself
  (`pr/mail_provider.h`).

Writing a handoff with a Message-ID that the account already has replaces it. Sending a draft therefore replaces its
Drafts handoff with a Submit handoff in one commit, and an accepted submission replaces it with a Sent handoff.

A handoff leaves the store in the commit that records the server's acknowledgement: `250` after SMTP `DATA`, or for an
append, a tagged `OK` to `APPEND` once the deletion of the folder's other copies has succeeded or failed. An append cut
before then runs again whole, and deletes the copy that it left. The acknowledgement removes the handoff only if it
still holds the bytes that were sent, so an autosave written during an `APPEND` survives it. Otherwise only the
user's discard removes a handoff.

## The session

The session holds one account online. It owns an IMAP connection and opens SMTP connections as it needs them. It:

- Reads the account into the cache: the folder list, folders' messages and flags, and message bytes on request.
- Watches one folder for new mail, with IDLE (RFC 2177) when the server supports it.
- Runs the user's actions: setting flags, moving, deleting, and deleting a discarded draft's copies from Drafts.
- Drains the account's handoffs: submissions in the order they were written, one at a time; appends once the folder
  list names their folder.
- Finds handoffs that another process wrote, or a crash left, when it starts and at each periodic check.
- Reports each change to the store, and each failure, to the client.

Actions live in the session's memory until the server answers. They are not handoffs: one that has not finished when
the session ends is not made, and the user sees that it did not happen. Each action has an operation number, and the
session reports when each finishes, so the client can show an action's effect from the time it asks until then.

At most one session runs an account at a time, across all processes. The store holds an operating system lock for it.
A second session waits for the lock and reports that it waits.

## Failures

Each failure is **transient** or **permanent**.

| | transient | permanent |
| --- | --- | --- |
| examples | lost connection, timeout, DNS failure, IMAP `NO [UNAVAILABLE]`, `[INUSE]`, `[OVERQUOTA]`, SMTP `4xx` | IMAP `NO` for any other reason, `BAD`, SMTP `5xx` |
| what happens | reported, then retried after a delay | reported, and not retried |
| a handoff | stays | stays, held with the server's reason, until the user retries or discards it |
| an action | stays pending, and runs again on the next connection | fails |

A refused sign-in, an account with no folder for an append's role, and damage to the store stop the session's work
that depends on them until the client asks it to try again. Each is reported.

A connection that ends before the server acknowledges a submission or an `APPEND` is a transient failure, even if the
server may have received it. The handoff is sent again, which may make a duplicate. An `APPEND` cleans up its own
duplicates, since it deletes the folder's other copies with its Message-ID.

### Backoff

The session counts consecutive failures of each connection. The delay before the next try starts short and doubles
with each failure, up to a cap. The count resets when the connection does useful work: when the IMAP connection
finishes all its pending work, or when the SMTP server accepts or permanently refuses a message. A successful sign-in
alone does not reset it. The client can ask the session to try at once, as when the computer wakes or the user asks,
which also resets the count. Retries never stop on their own.

Each failure is reported with the count, so the client can escalate from a status note to asking the user.

## Fault model

The invariants hold through any of these, alone or together, at any moment:

- A lost connection, or an unreachable server, at any command or any byte of a reply.
- A transient or permanent refusal of any command.
- Another client changing the account: messages arriving, expunged or reflagged, folders created or removed, and a new
  UIDVALIDITY.
- A failed disk write, a power loss at any write, and a killed process.
- Damage to the store (`docs/storage.md`).
- Any number of processes using the same store.

Out of scope: a server without MOVE (RFC 6851) or UIDPLUS (RFC 4315), on which moves and deletes fail and an append
leaves earlier copies; a server that acknowledges a command it did not perform; two clients changing the same message
at once, in which case the server's order decides.

## Invariants

A change that breaks one is wrong whatever else it gains.

- **M1 Handoffs are not lost.** A handoff is durable when the call that writes it returns. It leaves the store only in
  the commit that records the server's acknowledgement of its bytes, in a commit that replaces it, or by the user's
  discard.
- **M2 The cache follows the server.** The cache shows the server's state as last read. An action changes the cache
  only when the server reports its effect.
- **M3 Duplicates, never loss.** A handoff whose acknowledgement was not received is sent again. An action whose
  response was lost runs again on the next connection. Running a flag change, move or delete twice has the same effect
  as running it once.
- **M4 Actions run in order.** The session sends actions one at a time, in the order the client asked for them, so that
  each one sees the effect of the one before. Reads of the server run alongside.
- **M5 UIDVALIDITY.** An action names messages by UID under the folder's UIDVALIDITY as the client read it. It fails if
  the folder's UIDVALIDITY has changed, and is never applied to the messages that now have those UIDs. When a folder's
  UIDVALIDITY changes, the session discards the folder's cache and reads it again.
- **M6 Retries back off.** No transient failure is retried sooner than its delay, and none is given up.
- **M7 Failures are reported.** Every failure reaches the client with a reason and, for transient failures, the count
  of consecutive failures.
- **M8 One session per account.** At most one session runs an account, across all processes. Readers and writers of
  the store run alongside it.
- **M9 Damage stops work on what it hides.** The session does not act on records it could not read. The client is told,
  and offers the user a repair. A repair keeps every handoff it can read and drops the whole cache, which each session
  reads again. A store that a build of another format wrote starts empty, handoffs and all.

## Security

Messages, and the servers that send them, are adversaries (`docs/security.md`). A message's remote content loads only
if the user allows it, and reaches only public addresses. A message's HTML runs no script.

Trusting a sender trusts an address. Mail authenticates only the domain that sent it: DMARC, which the account's
provider checks, verifies that the From address's domain sent the message, not which of the domain's users did. So
trust in an address extends to anyone the domain lets use that address. Trust only lets a sender's remote content load.

## Testing

Sessions run over the null network (`docs/net.md`) against scripted servers and against a fake IMAP server that keeps
an account's folders. The store runs on a simulated disk (`tools/harness/simulated_disk.h`). Sweeps run each scenario
to every fault point of the fault model: each command is cut, answered then cut, refused transiently and permanently,
and interleaved with another client's change; each disk write fails or loses power. After every step, the test checks
the invariants against the store. Each invariant above is covered by named tests.
