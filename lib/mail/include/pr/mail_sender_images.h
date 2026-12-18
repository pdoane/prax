// Sender images: pictures that a mail client shows in place of a sender's initials. A photo is the person's Gravatar
// image, found by a hash of their address. A logo is the brand's image from its domain's BIMI record
// (draft-brand-indicators-for-message-identification). An image claims that its person or domain sent the message, so a
// client asks for one only for a message whose sender its server verified (prMailDmarcResultsCreate), and shows it only
// then. A logo also needs its domain to enforce DMARC on all of its mail, by a policy of quarantine or reject
// (prMailDmarcPolicyFromRecords), since a lookalike domain can pass DMARC with no policy and name another brand's logo;
// and its location must be a public domain that answers without a redirect, so that no sender has the user's client ask
// the user's own network.
//
// Each lookup reveals to others whom the user receives mail from: Gravatar learns addresses, and DNS servers and logo
// hosts learn domains. So no lookup happens at the moment a message is read. Wanting a sender queues it, and the queue
// is looked up in one batch at a random time within a window, in a random order, so the timing of a lookup reveals
// nothing about when the user read the mail. The cache keeps each result for kPrMailSenderImageLife milliseconds: the
// image bytes, or no bytes if the sender has no image. A failed lookup caches nothing, so the sender is queued again.
//
// The lookups run on the loop of the fetcher's network (pr/net.h), where their functions are called and their callbacks
// run.

#pragma once

#include "pr/base.h"
#include "pr/blob.h"
#include "pr/byte_view.h"
#include "pr/dns.h"
#include "pr/fetch.h"
#include "pr/storage.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The kinds of sender image.
enum {
    PrMailSenderImageKind_Photo,    // the person's photo, keyed by their address
    PrMailSenderImageKind_Logo,     // the brand's logo, keyed by the domain of their address
};
typedef uint8_t PrMailSenderImageKind;

// A set of kinds of sender image, as flags of 1 << PrMailSenderImageKind.
enum {
    PrMailSenderImageKindFlag_Photo = 1u << PrMailSenderImageKind_Photo,
    PrMailSenderImageKindFlag_Logo = 1u << PrMailSenderImageKind_Logo,
};
typedef uint8_t PrMailSenderImageKindFlags;

// The window after the first sender is queued within which the batch runs, in milliseconds.
enum {
    kPrMailSenderBatchEarliest = 60000,
    kPrMailSenderBatchLatest = 600000,
};

// How long the cache keeps a lookup's result, in milliseconds of the system's time.
enum { kPrMailSenderImageLife = 7 * 24 * 60 * 60 * 1000 };

// The cache state of a sender image.
enum {
    PrMailSenderImageState_Unknown,     // not cached; looked up when its sender is wanted
    PrMailSenderImageState_Absent,      // a lookup found no image
    PrMailSenderImageState_Present,     // a lookup found an image: a PNG, JPEG, GIF or WebP photo, or an SVG logo
};
typedef uint8_t PrMailSenderImageState;

// The services that lookups use, and the callbacks that they report to.
typedef struct PrMailSenderImagesDesc {
    PrStorage* cache;
    PrDnsResolver* resolver;        // looks up domains' BIMI records
    PrFetchNetwork* fetcher;        // fetches photos and logos, without credentials or a referrer

    // Returns a random number in [0, 1), which places the batches and orders their lookups; null for the system's.
    double (*PR_NULLABLE random)(void* PR_NULLABLE context);
    void* PR_NULLABLE randomContext;

    // Called when the cache gains entries.
    void (*PR_NULLABLE changed)(void* PR_NULLABLE context);
    void* PR_NULLABLE changedContext;

    // Called when the number of senders waiting for the next batch, or of running lookups, changes.
    void (*PR_NULLABLE progress)(void* PR_NULLABLE context, uint32_t waiting, uint32_t running);
    void* PR_NULLABLE progressContext;
} PrMailSenderImagesDesc;

// The sender image lookups and their queue.
typedef struct PrMailSenderImages PrMailSenderImages;

// Creates the sender image lookups. Nothing is looked up until a sender is wanted. The owner does not destroy the
// lookups from their own callbacks (changed, progress).
PrMailSenderImages* prMailSenderImagesCreate(const PrMailSenderImagesDesc* desc);

// Abandons the running lookups, which cache nothing, and frees the lookups.
void prMailSenderImagesDestroy(PrMailSenderImages* PR_NULLABLE images);

// Queues sender `address` for the next batch, for each kind in `kinds` that the lookups allow and the cache lacks,
// unless it is already queued or being looked up.
void prMailSenderImagesWant(PrMailSenderImages* images, PrStringView address, PrMailSenderImageKindFlags kinds);

// Allows lookups of the kinds in `kinds` only, as the user's privacy settings change: queued lookups of other kinds are
// dropped before they run, and later requests for them are ignored. Running lookups finish. Every kind is allowed at
// first.
void prMailSenderImagesAllow(PrMailSenderImages* images, PrMailSenderImageKindFlags kinds);

// Looks up the queued senders now, as when the user asks for it, rather than at the batch's time.
void prMailSenderImagesRunBatch(PrMailSenderImages* images);

// Appends the cache key for sender `address`'s image of `kind` to `out`: `photo:` followed by the address, or `logo:`
// followed by its domain, in lowercase.
void prMailSenderImageKey(PrMailSenderImageKind kind, PrStringView address, PrTextBuffer* out);

// Returns the state of `key`, a prMailSenderImageKey, in `cache`. For a Present image, writes its bytes to `*bytes`
// with a reference that the caller releases; otherwise writes null.
PrMailSenderImageState prMailSenderImageRead(PrStorage* cache, PrStringView key,
    const PrBlobSource* PR_NULLABLE* PR_NONNULL bytes);

// Stores `bytes` in `cache` at `key` for kPrMailSenderImageLife milliseconds of the cache's clock (prStorageClock),
// which it must have: an image, or empty bytes for a sender without one.
void prMailSenderImageWrite(PrStorage* cache, PrStringView key, PrByteView bytes);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
