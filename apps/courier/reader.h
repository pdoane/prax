// Courier's reader: the message shown, its header, sender and attachments, and its remote content.

#pragma once

#include "apps/courier/courier.h"

PR_ASSUME_NONNULL_BEGIN

namespace courier {

// Shows the message's HTML in the page, or clears the page if the reader shows plain text.
void showBody(Courier& c);

// Reads the store again after a change of the privacy settings or of a sender's trust, and shows the message in the
// reader again, so that whether its remote content loads follows the change.
void showPolicy(Courier& c);

// Shows the reader's message body if the store has it, and returns true if it does.
bool loadShown(Courier& c);

// Shows no message in the reader, and lets go of what it read of the message that it showed.
void clearReading(Courier& c);

// Asks the session for the body of the message being read, in place of any body that it was fetching.
void fetchShown(Courier& c);

// Shows message `uid` in the reader, from the stored body if there is one, and otherwise once the session fetches it. A
// message already shown whose fetch ended without its body is fetched again.
void read(Courier& c, uint32_t uid);

// Reads the cached image for `key` into `*image`, releasing its previous contents.
void readCached(Courier& c, String key, CachedSenderImage* image);

// Returns the texture source of a cached image for this frame, or null if the image has no bytes or its source has not
// opened yet.
const PrTextureSource* PR_NULLABLE cachedSource(Courier& c, const CachedSenderImage& image);

// Builds the reader in `pane`: the shown message's header, its body or attachment, and its remote content bar.
void buildReader(Courier& c, PrLayoutNode pane);

// Returns true if the profile trusts sender `address`.
bool trusts(const Profile& profile, PrStringView address);

// Returns whether the message in the reader loads remote content: if the user asked for it, all mail loads it, or the
// sender is trusted and the account's trusted server verified, by DMARC, that the sender's domain sent it.
PrHtmlMailRemote remoteContentOf(Courier& c);

// Loads remote content for the message in the reader, and for the rest of the mail that `scope` names.
void loadRemoteContent(Courier& c, RemoteScope scope);

// Returns the cache key for sender `address`'s image of `kind` (prMailSenderImageKey), which also names the image's
// texture source (pr/texture_catalog.h).
String senderImageKey(PrMailSenderImageKind kind, PrStringView address);

// Discards what the interface read from the sender image cache, so that it rereads the cache. Called when the cache
// gains new entries, and when Courier closes.
void applySenderImages(Courier& c);

// Returns the image for the sender of the shown header, or null to show their initials: their photo or their domain's
// logo, of the kinds that the user allows. Either shows only once the loaded message shows that the account's trusted
// server verified the sender's domain by DMARC, since an image claims who sent the message. A sender with no cached
// image is queued for lookup.
const PrTextureSource* PR_NULLABLE senderAvatar(Courier& c, const ShownHeader& shown);

// Returns the name from which the avatar initials of the first sender in the From field `fromField` are taken: their
// display name (prMimeAddressShownName), or their address if they have none.
String senderName(PrStringView fromField);

// Returns the avatar color seed for the first sender in `fromField`: one per address, ignoring case.
uint64_t senderSeed(PrStringView fromField);

// Returns the reader's header built from the message summary in the store, for use until the body arrives. The sender
// and recipients are formatted as they will be once the body arrives, and the date as the locale writes it.
ShownHeader summaryHeader(Courier& c);

// Shows attachment `index` of the reader's message in the reader, or the message itself for kPrMimePartNone.
void viewAttachment(Courier& c, uint32_t index);

// Writes the decoded bytes of attachment `index` of the reader's message to `*out`.
void attachmentBytes(const Courier& c, uint32_t index, PrTextBuffer* out);

// Returns the URL of the reader's message, a mid URL of its Message-ID (RFC 2392), or an empty string if it has none:
// where an attachment that the user saves came from.
String messageUrl(const Courier& c);

// Asks the user where to save attachment `index` of the reader's message, with a Save dialog, and writes it there.
void saveAttachment(Courier& c, uint32_t index);

} // namespace courier

PR_ASSUME_NONNULL_END
