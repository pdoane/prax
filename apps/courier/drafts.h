// Courier's drafts: writing, saving and sending a draft, and the files that the user attaches to it.

#pragma once

#include "apps/courier/courier.h"

PR_ASSUME_NONNULL_BEGIN

namespace courier {

// Declares the draft: its fields, buttons and status, above the text editor.
void buildDraft(Courier& c, PrLayoutNode pane);

// Starts a draft of `kind` in place of the reader, based on the reader's message for a reply or a forward. Does nothing
// while a draft is open, or for a reply or forward when no message is shown.
void startDraft(Courier& c, PrMailCompose kind);

// Opens a draft of `kind` from `account` in place of the reader, based on `original`, whose plain text is `text`,
// unless it is a new message, and returns true, or false if the editor cannot open it, which the caller tells.
bool openDraft(Courier& c, PrMailCompose kind, const PrMimeMessage* PR_NULLABLE original, PrStringView text,
    PrMailAccountId account);

// Writes the draft's message to the store as its account's Submit handoff, in place of the draft's handoff, removes the
// draft's copies from the server's Drafts, and closes the draft. If building or storing it fails, the draft stays open,
// and why goes in its status.
void sendDraft(Courier& c);

// Saves the draft, unless it is unchanged since its last save, as its account's Draft handoff, which the account's
// session saves to the server's Drafts. Returns true if the store holds the draft as it is, or there is none; otherwise
// returns false, and writes why it cannot be saved to `*why`. A failure of the store is a problem of `source`.
bool saveDraft(Courier& c, ProblemSource source, String* PR_NULLABLE why = nullptr);

// Saves the draft if it changed and its last save is kAutosaveSeconds old, and asks for a frame at the next such time,
// so that a draft that nothing else redraws is still saved. `time` is the round's, in seconds (PrUiRound::time). Called
// each round.
void autosaveDraft(Courier& c, double time);

// Closes the draft without touching what was saved of it, as when it is sent or Courier closes.
void closeDraft(Courier& c);

// Sends the draft from `account`, and saves it there. Once the store holds it there, its saves in the account that it
// was from go, so that until then they keep it.
void setDraftAccount(Courier& c, PrMailAccountId account);

// Closes the draft and removes what was saved of it, as when the user gives it up: its handoff, and its copies on the
// server, through its account's session. One that no session runs for, as offline, stays a draft there, which the user
// may delete.
void discardDraft(Courier& c);

// Attaches a file named `name` with `bytes` to the draft, with a media type detected from its bytes and name, unless
// the draft is being sent, which takes no edits.
void attachFile(Courier& c, PrStringView name, PrStringView bytes);

// Removes the draft's attachment at `index`.
void removeAttachment(Courier& c, uint32_t index);

// Asks the user for files with an Open dialog, and attaches them to the draft once they are read.
void chooseAttachments(Courier& c);

} // namespace courier

PR_ASSUME_NONNULL_END
