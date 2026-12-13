// Courier's problems: the failures that the user is told of, the accounts that Courier keeps failing to reach, the
// messages that a server holds back, and the store's failures.

#pragma once

#include "apps/courier/courier.h"

PR_ASSUME_NONNULL_BEGIN

namespace courier {

// Returns `took`, telling the user of a change of theirs that the store did not save, as a call that changed nothing
// while the store fails: one that they asked for opens the problems dialog, as of their own action.
bool storeTook(Courier& c, PrMailAccountId account, PrStringView what, bool took, ProblemSource source);

// Reports a failed work of the session's that `notice` finishes: an edit that the user asked for, as one that the user
// is told of at once, or work of the session's own.
void noteFailedWork(Courier& c, const MailNotice& notice);

// Notes what `notice` reports of failures as problems: work that failed, a refused sign-in, an account that another
// session holds, and a connection lost for a reason, and follows the account's run of connections that failed.
void noteProblem(Courier& c, const MailNotice& notice);

// Builds the dialog that tells the user of the store's failure (noteStoreStatus), which opens by itself as the failure
// begins, and from a button in `bar` while it lasts, so that a repair that the user put off stays at hand.
void buildStoreStatus(Courier& c, PrLayoutNode bar);

// Builds the status line button that shows the count of problems and held messages, and the dialog that it opens.
void buildProblems(Courier& c, PrLayoutNode bar);

// Builds the dialog that asks the user what to do about an account that Courier keeps failing to reach, or to send
// through (Courier::retrying), which opens by itself once a run of failures is long enough, from an empty box in `bar`.
// Courier keeps trying whatever the user chooses: the dialog offers to try at once, and, for the messages that wait to
// go, to edit or discard them.
void buildRetrying(Courier& c, PrLayoutNode bar);

// Adds a failure of `account`, or of Courier itself if `account` is zero, to the problems. A repeat of the last failure
// increments its count. A failure of a user action opens the problems dialog.
void reportProblem(Courier& c, PrMailAccountId account, PrStringView what, PrStringView text, ProblemSource source);

// Notes `status`, the store's failure (prMailStoreStatus), which the window checks each round. A failure that the user
// has not been told of is a problem, and opens a dialog that says what it means for their changes.
void noteStoreStatus(Courier& c, PrStatus status);

// Returns what the store's failure `status` means for the user's changes, and what they can do about it.
String storeStatusText(PrStatus status);

// Returns the held handoffs of every account, where they stay until the user deals with them in the problems dialog,
// whatever became of the problems that reported them.
Array<HeldMessage> heldMessages(Courier& c);

// Has the session deliver the held handoff `messageId` again (prMailStoreRetry).
void retryHeld(Courier& c, PrStringView messageId);

// Opens `account`'s handoff `messageId`, a message to send or a draft, as a draft to edit, unless a draft is open. The
// draft's first save replaces the handoff. Returns true if the draft opened and saved.
bool editHeld(Courier& c, PrMailAccountId account, PrStringView messageId);

// Gives up the handoff `messageId` (prMailStoreDiscard).
void discardHeld(Courier& c, PrStringView messageId);

// Returns the problems as text, as the problems dialog copies them for a bug report.
String problemsReport(Courier& c);

// Returns the key of the control `name` of `account`'s message or change `number`, which differs between accounts,
// whose numbers may be alike.
uint64_t messageKey(PrStringView name, PrMailAccountId account, uint64_t number);

// Applies what became of one of an account's messages to send (PrMailEventKind_Sent): a message that was not sent, or
// whose record failed, is a problem, and the store, read again, shows where each message is.
void applySent(Courier& c, const MailNotice& notice);

} // namespace courier

PR_ASSUME_NONNULL_END
