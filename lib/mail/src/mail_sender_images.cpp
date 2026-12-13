// Sender images (pr/mail_sender_images.h).

#include "pr/mail_sender_images.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/mail_identity.h"
#include "pr/memory.h"
#include "pr/mime_format.h"
#include "pr/mime_header.h"
#include "pr/net.h"
#include "pr/random.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/time.h"

namespace pr_impl {

struct MailSenderImages;

// A sender's image of one kind, queued for a batch or being looked up: its kind, its subject, a photo's address or a
// logo's domain, and its cache key.
struct SenderWanted {
    PrMailSenderImageKind kind;
    PrRawString subject;
    PrRawString key;
};

// A running lookup: a logo's TXT queries, of its domain's DMARC policy and then of its BIMI record, or a fetch of an
// image, whose body it collects up to `limit` bytes.
struct SenderLookup {
    MailSenderImages* images;
    SenderWanted wanted;
    bool enforced;                  // a logo lookup found its domain's DMARC policy enforced, and reads its BIMI record
    bool organizational;            // a logo lookup's query is of the organizational domain
    PrDnsQuery* PR_NULLABLE query;
    PrFetch* PR_NULLABLE fetch;
    size_t limit;
    uint16_t status;
    RawArray<uint8_t> bytes;
};

struct MailSenderImages {
    PrMailSenderImagesDesc desc;
    PrNetTimer* timer;              // runs the next batch
    RawArray<SenderWanted> queue;
    RawArray<SenderLookup*> lookups;
    uint32_t reportedWaiting;       // the counts that the last progress report gave
    uint32_t reportedRunning;
    PrMailSenderImageKindFlags allowed;
};

namespace {

// The largest photo and logo that a lookup accepts. BIMI logos are at most 32 KiB.
constexpr size_t kPhotoLimit = 1024 * 1024;
constexpr size_t kLogoLimit = 32 * 1024;

// The photo size requested from Gravatar, in pixels per side.
constexpr uint32_t kPhotoPixels = 128;

double randomOf(MailSenderImages& images) {
    if (images.desc.random != nullptr)
        return images.desc.random(images.desc.randomContext);
    uint64_t bits = 0;
    prRandomBytes(&bits, sizeof bits);
    return double(bits >> 11) / double(uint64_t(1) << 53);
}

// Reports how many senders are waiting for the next batch, and how many lookups are running, if either changed since
// the last report, so that a request for what is already queued does not wake the owner.
void reportProgress(MailSenderImages& images) {
    uint32_t waiting = images.queue.count;
    uint32_t running = images.lookups.count;
    if (waiting == images.reportedWaiting && running == images.reportedRunning)
        return;
    images.reportedWaiting = waiting;
    images.reportedRunning = running;
    if (images.desc.progress != nullptr)
        images.desc.progress(images.desc.progressContext, waiting, running);
}

// Appends `text` lowercased and trimmed of surrounding whitespace to `out`.
void appendLowered(PrStringView text, PrTextBuffer* out) {
    for (char c : prStringTrim(text))
        prTextBufferAppendChar(out, prAsciiLower(c));
}

void resetWanted(SenderWanted& wanted) {
    prRawStringReset(&wanted.subject);
    prRawStringReset(&wanted.key);
}

// Returns true if `key` is queued or being looked up.
bool isWaiting(const MailSenderImages& images, PrStringView key) {
    for (const SenderWanted& queued : images.queue) {
        if (prRawStringView(&queued.key) == key)
            return true;
    }
    for (const SenderLookup* lookup : images.lookups) {
        if (prRawStringView(&lookup->wanted.key) == key)
            return true;
    }
    return false;
}

// Ends a lookup and frees it. If the lookup `found` an answer, either an image or that there is none, it caches
// `bytes`. A failed lookup caches nothing, so its sender is queued again.
void finish(SenderLookup* lookup, bool found, PrByteView bytes) {
    MailSenderImages& images = *lookup->images;
    if (found)
        prMailSenderImageWrite(images.desc.cache, prRawStringView(&lookup->wanted.key), bytes);
    for (uint32_t i = 0; i < images.lookups.count; ++i) {
        if (images.lookups.data[i] == lookup) {
            images.lookups.erase(i);
            break;
        }
    }
    prDnsQueryDestroy(lookup->query);
    prFetchDestroy(lookup->fetch);
    resetWanted(lookup->wanted);
    lookup->bytes.reset();
    prMemoryFree(lookup);
    if (found && images.desc.changed != nullptr)
        images.desc.changed(images.desc.changedContext);
    reportProgress(images);
}

// Returns true if `bytes` are an image in a format of a sender image of `kind`: a PNG, JPEG, GIF or WebP photo, or an
// SVG logo (BIMI section 5.2).
bool isImageOf(PrMailSenderImageKind kind, PrByteView bytes) {
    PrMimeFormat format = prMimeFormatFromBytes(bytes, PrStringView{});
    if (kind == PrMailSenderImageKind_Logo)
        return format == PrMimeFormat_Svg;
    return format == PrMimeFormat_Png || format == PrMimeFormat_Apng || format == PrMimeFormat_Jpeg ||
        format == PrMimeFormat_Gif || format == PrMimeFormat_Webp;
}

void fetched(void* PR_NULLABLE context, PrFetch* fetch, PrFetchEvent event) {
    SenderLookup* lookup = static_cast<SenderLookup*>(context);
    switch (event) {
        case PrFetchEvent_Response: {
            // Only a 200 holds an image, so any other status decides the answer without its body. A server that is
            // busy, limiting its requests, or failing (408, 429, 5xx) may answer later, so that caches nothing; any
            // other status, as a refusal or a redirect that the lookup does not follow, means that there is none, which
            // is cached, so that it is not asked again in every batch.
            lookup->status = prFetchStatus(fetch);
            bool later = lookup->status == 0 || lookup->status == 408 || lookup->status == 429 || lookup->status >= 500;
            if (lookup->status != 200)
                finish(lookup, !later, PrByteView{});
            return;
        }
        case PrFetchEvent_Readable:
        case PrFetchEvent_End: {
            uint8_t chunk[16384];
            for (size_t read; (read = prFetchRead(fetch, chunk, sizeof chunk)) != 0;) {
                // An image larger than its kind allows is no image to show: there is none.
                if (lookup->bytes.count + read > lookup->limit) {
                    finish(lookup, true, PrByteView{});
                    return;
                }
                lookup->bytes.append(chunk, uint32_t(read));
            }
            if (event != PrFetchEvent_End)
                return;
            // An image of the kind's formats is cached; a body that is no such image, or nothing at all, means that
            // there is none, which is cached too.
            PrByteView bytes{lookup->bytes.data, lookup->bytes.count};
            finish(lookup, true, isImageOf(lookup->wanted.kind, bytes) ? bytes : PrByteView{});
            return;
        }
        case PrFetchEvent_Fail:
            finish(lookup, false, PrByteView{});
            return;
        default:
            return;
    }
}

// Fetches the image at `url`, of at most `limit` bytes, and finishes the lookup with it.
void fetchImage(SenderLookup* lookup, PrStringView url, size_t limit) {
    lookup->limit = limit;
    // A logo is at the location that its domain's record names (BIMI section 5.1), which a redirect would leave, as for
    // an address on the user's network that a sender wants the user's client to request: the redirect is the answer.
    PrFetchRedirect redirect = PrFetchRedirect_Follow;
    if (lookup->wanted.kind == PrMailSenderImageKind_Logo)
        redirect = PrFetchRedirect_Manual;
    PrFetchRequestDesc desc{
        .url = url,
        .destination = PrFetchDestination_Image,
        .mode = PrFetchMode_NoCors,
        .credentials = PrFetchCredentials_Omit,
        .redirect = redirect,
        .referrerPolicy = PrFetchReferrerPolicy_NoReferrer,
    };
    if (prFetchCreate(lookup->images->desc.fetcher, &desc, fetched, lookup, &lookup->fetch) != PrStatus_Ok)
        finish(lookup, false, PrByteView{});
}

void lookUp(SenderLookup* lookup, PrStringView domain);

// The TXT records of a query's answer.
struct TxtRecords {
    PrTextBuffer texts;
    RawArray<PrStringView> records;
};

// Reads the TXT records of `answer` into `out`. Returns false if the query failed: a name with no records is answered
// too, and so is a name that is no domain, which has no record.
bool readTxt(const PrDnsAnswer* answer, TxtRecords& out) {
    bool answeredNone = answer->error == PrDnsError_NoName || answer->error == PrDnsError_InvalidName;
    if (answer->error != PrDnsError_None && !answeredNone)
        return false;
    RawArray<uint32_t> ends{};
    for (uint32_t i = 0; i < answer->recordCount; ++i) {
        if (answer->records[i].type == PrDnsType_Txt && prDnsTxtAppend(answer->records[i].data, &out.texts))
            ends.push(out.texts.size);
    }
    for (uint32_t i = 0, start = 0; i < ends.count; start = ends.data[i++])
        out.records.push(prStringSlice(prTextBufferView(&out.texts), start, ends.data[i] - start));
    ends.reset();
    return true;
}

void resetTxt(TxtRecords& txt) {
    txt.records.reset();
    prTextBufferReset(&txt.texts);
}

// Handles the answer to a logo's query of its domain's DMARC record. A logo shows that its domain sent the message only
// if the domain refuses mail that it did not send: a policy of quarantine or reject (BIMI section 4.1), which a
// lookalike domain that passes DMARC with no policy has not. A domain without a record has its organizational domain's,
// whose sp tag covers it (RFC 7489 section 6.6.3).
void answeredPolicy(SenderLookup* lookup, const PrDnsAnswer* answer) {
    TxtRecords txt{};
    if (!readTxt(answer, txt)) {
        resetTxt(txt);
        finish(lookup, false, PrByteView{});
        return;
    }
    PrMailDmarcPolicy policy = PrMailDmarcPolicy_None;
    bool declared = prMailDmarcPolicyFromRecords(txt.records.data, txt.records.count, lookup->organizational, &policy);
    resetTxt(txt);
    prDnsQueryDestroy(lookup->query);
    lookup->query = nullptr;
    PrStringView subject = prRawStringView(&lookup->wanted.subject);
    if (!declared) {
        PrStringView organization = lookup->organizational ? PrStringView{} : prMailBimiFallback(subject);
        if (!organization.isEmpty()) {
            lookup->organizational = true;
            lookUp(lookup, organization);
        } else {
            finish(lookup, true, PrByteView{});
        }
    } else if (policy == PrMailDmarcPolicy_None) {
        finish(lookup, true, PrByteView{});
    } else {
        lookup->enforced = true;
        lookup->organizational = false;
        lookUp(lookup, subject);
    }
}

void answered(void* PR_NULLABLE context, PrDnsQuery*, const PrDnsAnswer* answer) {
    SenderLookup* lookup = static_cast<SenderLookup*>(context);
    if (!lookup->enforced) {
        answeredPolicy(lookup, answer);
        return;
    }
    TxtRecords txt{};
    if (!readTxt(answer, txt)) {
        resetTxt(txt);
        finish(lookup, false, PrByteView{});
        return;
    }
    PrStringView logo{};
    bool declared = prMailBimiLogo(txt.records.data, txt.records.count, &logo);
    PrRawString url = prRawStringCopy(logo);
    resetTxt(txt);
    prDnsQueryDestroy(lookup->query);
    lookup->query = nullptr;
    if (!declared) {
        // A domain without a record uses its organizational domain's record.
        PrStringView organization =
            lookup->organizational ? PrStringView{} : prMailBimiFallback(prRawStringView(&lookup->wanted.subject));
        if (!organization.isEmpty()) {
            lookup->organizational = true;
            lookUp(lookup, organization);
        } else {
            finish(lookup, true, PrByteView{});
        }
    } else if (prRawStringView(&url).isEmpty()) {
        finish(lookup, true, PrByteView{});
    } else {
        fetchImage(lookup, prRawStringView(&url), kLogoLimit);
    }
    prRawStringReset(&url);
}

// Queries `domain`'s DMARC record, or its BIMI record once its policy is known to be enforced.
void lookUp(SenderLookup* lookup, PrStringView domain) {
    PrTextBuffer name = {};
    if (lookup->enforced)
        prMailBimiName(domain, &name);
    else
        prMailDmarcRecordName(domain, &name);
    PrDnsQueryDesc desc{.name = prTextBufferView(&name), .type = PrDnsType_Txt, .answer = answered, .context = lookup};
    prDnsQueryCreate(lookup->images->desc.resolver, &desc, &lookup->query);
    prTextBufferReset(&name);
}

void start(MailSenderImages& images, SenderWanted wanted) {
    SenderLookup* lookup = allocZeroed<SenderLookup>();
    lookup->images = &images;
    lookup->wanted = wanted;
    images.lookups.push(lookup);
    PrStringView subject = prRawStringView(&wanted.subject);
    if (wanted.kind == PrMailSenderImageKind_Photo) {
        PrTextBuffer url = {};
        prMailGravatarUrl(subject, kPhotoPixels, &url);
        fetchImage(lookup, prTextBufferView(&url), kPhotoLimit);
        prTextBufferReset(&url);
    } else {
        lookUp(lookup, subject);
    }
}

void runBatch(void* PR_NULLABLE context) {
    prMailSenderImagesRunBatch(static_cast<PrMailSenderImages*>(context));
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrMailSenderImages : MailSenderImages {};

PrMailSenderImages* prMailSenderImagesCreate(const PrMailSenderImagesDesc* desc) {
    PrMailSenderImages* images = allocZeroed<PrMailSenderImages>();
    images->desc = *desc;
    images->allowed = PrMailSenderImageKindFlag_Photo | PrMailSenderImageKindFlag_Logo;
    images->timer = prNetTimerCreate(prFetchNetworkNet(desc->fetcher), runBatch, images);
    return images;
}

void prMailSenderImagesDestroy(PrMailSenderImages* PR_NULLABLE images) {
    if (images == nullptr)
        return;
    prNetTimerDestroy(images->timer);
    for (SenderLookup* lookup : images->lookups) {
        prDnsQueryDestroy(lookup->query);
        prFetchDestroy(lookup->fetch);
        resetWanted(lookup->wanted);
        lookup->bytes.reset();
        prMemoryFree(lookup);
    }
    images->lookups.reset();
    for (SenderWanted& queued : images->queue)
        resetWanted(queued);
    images->queue.reset();
    prMemoryFree(images);
}

void prMailSenderImagesWant(PrMailSenderImages* images, PrStringView address, PrMailSenderImageKindFlags kinds) {
    kinds &= images->allowed;
    PrTextBuffer subject{};
    PrTextBuffer key{};
    auto want = [&](PrMailSenderImageKind kind, PrStringView of) {
        prTextBufferResize(&subject, 0);
        appendLowered(of, &subject);
        prTextBufferResize(&key, 0);
        prMailSenderImageKey(kind, address, &key);
        if (subject.size == 0 || isWaiting(*images, prTextBufferView(&key)))
            return;
        PrStorageRecord record{};
        if (prStorageRead(images->desc.cache, prTextBufferView(&key), &record) == PrStatus_Ok) {
            prStorageRecordRelease(images->desc.cache, &record);
            return;
        }
        images->queue.push(SenderWanted{
            .kind = kind,
            .subject = prRawStringCopy(prTextBufferView(&subject)),
            .key = prRawStringCopy(prTextBufferView(&key)),
        });
    };
    if ((kinds & PrMailSenderImageKindFlag_Photo) != 0 && prStringFindByte(address, '@') != address.size)
        want(PrMailSenderImageKind_Photo, address);
    if ((kinds & PrMailSenderImageKindFlag_Logo) != 0)
        want(PrMailSenderImageKind_Logo, prMimeAddressDomain(address));
    prTextBufferReset(&subject);
    prTextBufferReset(&key);
    if (images->queue.count != 0 && !prNetTimerIsSet(images->timer)) {
        double window = double(kPrMailSenderBatchLatest - kPrMailSenderBatchEarliest);
        prNetTimerSet(images->timer, double(kPrMailSenderBatchEarliest) + randomOf(*images) * window);
    }
    reportProgress(*images);
}

void prMailSenderImagesAllow(PrMailSenderImages* images, PrMailSenderImageKindFlags kinds) {
    images->allowed = kinds;
    for (uint32_t i = 0; i < images->queue.count;) {
        SenderWanted& queued = images->queue.data[i];
        if ((kinds & (1u << queued.kind)) != 0) {
            ++i;
            continue;
        }
        resetWanted(queued);
        images->queue.erase(i);
    }
    if (images->queue.count == 0)
        prNetTimerCancel(images->timer);
    reportProgress(*images);
}

void prMailSenderImagesRunBatch(PrMailSenderImages* images) {
    prNetTimerCancel(images->timer);
    RawArray<SenderWanted> queue = images->queue;
    images->queue = RawArray<SenderWanted>{};
    // Look up the batch in an order that reveals neither which sender was queued first nor which was shown first.
    for (uint32_t i = queue.count; i > 1; --i) {
        uint32_t j = uint32_t(randomOf(*images) * i);
        if (j >= i)
            j = i - 1;
        SenderWanted swapped = queue.data[i - 1];
        queue.data[i - 1] = queue.data[j];
        queue.data[j] = swapped;
    }
    for (const SenderWanted& wanted : queue)
        start(*images, wanted);
    queue.reset();
    reportProgress(*images);
}

void prMailSenderImageKey(PrMailSenderImageKind kind, PrStringView address, PrTextBuffer* out) {
    if (kind == PrMailSenderImageKind_Logo) {
        prTextBufferAppend(out, "logo:");
        appendLowered(prMimeAddressDomain(address), out);
    } else {
        prTextBufferAppend(out, "photo:");
        appendLowered(address, out);
    }
}

PrMailSenderImageState prMailSenderImageRead(PrStorage* cache, PrStringView key,
        const PrBlobSource* PR_NULLABLE* PR_NONNULL bytes) {
    *bytes = nullptr;
    PrStorageRecord record{};
    if (prStorageRead(cache, key, &record) != PrStatus_Ok)
        return PrMailSenderImageState_Unknown;
    PrMailSenderImageState state = PrMailSenderImageState_Absent;
    if (record.bytes.size != 0) {
        const PrBlob* blob = prBlobCopy(record.bytes);
        *bytes = prBlobSourceCreateBlob(blob);
        prBlobRelease(blob);
        state = PrMailSenderImageState_Present;
    }
    prStorageRecordRelease(cache, &record);
    return state;
}

void prMailSenderImageWrite(PrStorage* cache, PrStringView key, PrByteView bytes) {
    uint64_t life = uint64_t(kPrMailSenderImageLife) * kPrTimeSystemTicksPerSecond;
    prStorageWrite(cache, key, bytes, PrTimeSystem{prTimeSystemNow().ticks + life});
}
