// Courier's message list: the open folder's messages in the list's order and filter, the edits that the interface shows
// before the server reports them, the selection, and the commands on messages.

#pragma once

#include "apps/courier/courier.h"

PR_ASSUME_NONNULL_BEGIN

namespace courier {

// Counts the edits not yet finished into the counts of the shown account's folders, as the list shows them.
void countEdits(Courier& c);

// Returns true if the list comes from `order`: the messages that pass the filter, or all messages in an order other
// than the store's.
bool listed(const Courier& c);

// If the list does not use the store's order, lists the open folder's messages that pass the filter, in the list's
// sort. Relists only when the store, the sort or the filter has changed: immediately without a pool, and otherwise on
// the pool. While a listing for a different folder runs, the list is empty.
void orderMessages(Courier& c);

// Asks the session of `edit`'s account for `edit`, of messages that `uidValidity` numbers, which moves them to `to` if
// it moves them, and shows it until the session finishes it. Returns false, and tells the user of `what`, if the
// account has no session, as one that is not signed in.
bool requestEdit(Courier& c, Courier::Edit&& edit, uint32_t uidValidity, PrStringView what, ProblemSource source,
    PrStringView to = {});

// Moves the message selection by `step` rows and shows the message there.
void stepMessage(Courier& c, int32_t step);

// Builds the confirmation of a permanent deletion (Courier::deleting), which opens from an empty box in `bar`.
void buildDeleteConfirmation(Courier& c, PrLayoutNode bar);

// Returns true if a message command has something to act on: selected messages, or the message in the reader.
bool hasTargets(const Courier& c);

// Returns folder `name` if the open folder's messages can be moved to it, or null.
const Folder* moveTarget(const Courier& c, PrStringView name);

// Builds the move folder picker, which `trigger` opens: a palette of the folders that the target messages can move to,
// recent move targets first, filtered by what the user types.
void buildMovePicker(Courier& c, PrLayoutNode trigger);

// Builds the message list of the open folder in `pane`: its columns, its rows in the list's order, and their menus.
void buildMessages(Courier& c, PrLayoutNode pane);

// Reads the message at row `index` of the list into `*out`, and returns true if there is one. Its views remain valid
// until the interface rereads the store.
bool messageAt(Courier& c, uint32_t index, PrMailSummary* out);

// Returns `flags`, of message `uid` of the shown folder, as the list shows them: with the edits not yet finished
// applied, in the order asked.
PrMailFlags shownFlags(const Courier& c, uint32_t uid, PrMailFlags flags);

// Return the UID of the message at list row `index`, or zero; and the list row of message `uid`, or kPrMailNone.
uint32_t messageUidAt(Courier& c, uint32_t index);
uint32_t messageRowOf(Courier& c, uint32_t uid);

// Selects only the message at list row `index` and shows it: from the stored body if there is one, and otherwise once
// the session fetches it.
void showMessage(Courier& c, uint32_t index);

// Applies a gesture's edit of the message list's row selection to the message selection. A single selected message
// shows in the reader; several show as a count.
void editSelection(Courier& c, const PrKitSelectionEdit& edit);

// Returns the messages that message commands act on: the selected messages, in the message list's order, or else the
// message in the reader.
Array<uint32_t> targetMessages(Courier& c);

// Marks the target messages as `mark` says, through the session, which asks the server.
void markTargets(Courier& c, ReadMark mark);

// Downloads the bodies of the target messages that the store does not have.
void downloadTargets(Courier& c);

// Removes the stored bodies of the target messages locally; the server keeps them.
void purgeTargets(Courier& c);

// Shows the most recently finished listing from the pool, if it matches the list's current request and is newer than
// the listing shown. The owner calls this after listingDone notifies it.
void takeListing(Courier& c);

// Filters the message list by `filter`: lists the messages that contain each of its words, ignoring case, in their
// senders, recipients or subject, or every message if it has no words. The selection keeps only messages that remain in
// the list.
void setFilter(Courier& c, PrStringView filter);

// Moves the target messages to folder `to` and shows the message that takes the first one's place. Does nothing if `to`
// is empty: deleting goes through deleteTargets, which asks first where a deletion is permanent.
void moveTargets(Courier& c, PrStringView to);

// Moves the target messages to the user-chosen folder `to`, which becomes the most recent move target.
void chooseMove(Courier& c, PrStringView to);

// Deletes the target messages: moves them to the trash, or, if they are already in the trash or the account has none,
// asks the user to confirm deleting them permanently (deleteConfirmed).
void deleteTargets(Courier& c);

// Permanently deletes the messages that deleteTargets asked to confirm.
void deleteConfirmed(Courier& c);

// Stops the listing that runs on the owner's pool, waiting for it, and frees it, as when the store closes.
void stopListing(Courier& c);

} // namespace courier

PR_ASSUME_NONNULL_END
