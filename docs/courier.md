# Courier

Courier (`apps/courier`) is a mail client over `lib/mail` (`docs/mail.md`). It shows each account's mail from the
store, asks the account's session for what the user does to the mail, and writes drafts and messages to send to the
store as handoffs. The library gets handoffs to the servers. Courier is responsible for getting the user's work into
the store, and for telling the user of every failure.

## Fault model

The invariants hold through any of these, alone or together:

- Anything in the fault model of `docs/mail.md`. The library reports each failure in any order, at any time.
- A store that does not open, or opens damaged.
- A request to close, from the user or the system, at any moment.
- The process killed at any moment.

Out of scope: text typed into an open draft in the last `kAutosaveMilliseconds` before the process is killed or the power
fails; and how anything looks.

## Invariants

A change that breaks one is wrong whatever else it gains. The tests are in `apps/courier/tests`.

- **C1 A draft reaches the store.** An open draft that changed is written to the store as a Drafts handoff within
  `kAutosaveMilliseconds`, and when it closes. A draft whose From changes to another account is written as that account's
  handoff, and Courier asks the old account's session to delete its copies.
- **C2 Closing loses nothing silently.** Courier closes at once if the store holds the open draft's latest text and all
  of its attached files. Otherwise it says what closing would lose, and closes only if the user agrees.
- **C3 Sending is one write.** Sending writes the message to the store as a Submit handoff in one call. The draft
  closes only once that write succeeds. Otherwise it stays open and says why.
- **C4 Every failure reaches the user.** Each failure that the library reports is a problem, which the status line
  counts, once for a repeat. A failure of an action that the user just took opens the problems dialog. A failure of
  background work does not. A store that cannot save the user's changes opens a dialog once, which says what that
  means for them, and stays on the status line while it lasts.
- **C5 Held handoffs are shown until dealt with.** Every held handoff, of every account, is listed in the problems
  dialog with the server's reason and a way to retry, edit or discard it.
- **C6 Lasting failures are asked about.** An account that keeps failing to connect, or a handoff that keeps failing
  to go, is asked about after a few consecutive failures, with a way to try now.
- **C7 The view is the store.** Courier shows mail as the store holds it, read again on each change, with the effect
  of the actions that it asked of the session on top, until the session reports each finished. Mail from earlier
  sessions shows while no server can be reached. A selection names messages under the UIDVALIDITY it was made in, and
  is cleared when that changes.
- **C8 Damage is offered a repair.** A store that does not open says why, and is tried again when the user asks. A
  store that is damaged, when it opens or later, is offered a repair, run with the store closed, and Courier says what
  the repair lost.
- **C9 One Courier per profile.** A profile that one Courier holds does not open in another until it is closed.
- **C10 Removing an account says what it loses.** Removing an account removes its handoffs with it. Courier asks the
  user to confirm, and says how many of the account's messages have not reached a server and are lost.
- **C11 Every build opens every profile.** The accounts and settings that the user entered are read by every build of
  Courier, earlier or later, and a build keeps what it does not read of them when it saves. A profile changes only by
  gaining fields. The store and the cache of senders' images are only as lasting as the build that wrote them: a build
  that cannot read them starts them empty, and the accounts download their mail again.
