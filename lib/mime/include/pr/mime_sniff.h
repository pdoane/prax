// MIME type sniffing (mimesniff): the computed MIME type of a resource, determined from its supplied type and its first
// bytes.
//
// mimesniff - https://mimesniff.spec.whatwg.org/

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The most bytes that the resource header holds (mimesniff/#reading-the-resource-header).
enum { kPrMimeSniffMaxHeaderBytes = 1445 };

// The flags of a resource's metadata (mimesniff/#handling-a-resource).
enum {
    PrMimeSniffFlag_NoSniff = 1u << 0,              // the no-sniff flag (fetch/#determine-nosniff)
    PrMimeSniffFlag_CheckForApacheBug = 1u << 1,    // mimesniff/#check-for-apache-bug-flag (prMimeSniffIsApacheBugType)
};
typedef uint8_t PrMimeSniffFlags;

// The metadata of a resource that sniffing reads (mimesniff/#handling-a-resource).
typedef struct PrMimeSniffResource {
    PrStringView supplied;          // the supplied MIME type (mimesniff/#supplied-mime-type), or the null view for none
    PrMimeSniffFlags flags;
} PrMimeSniffResource;

// Returns true if `contentType`, the value of the last Content-Type header of an HTTP response, is one that old Apache
// servers sent regardless of the content (mimesniff/#check-for-apache-bug-flag). The bytes of such a response decide
// whether it is text or binary.
bool prMimeSniffIsApacheBugType(PrStringView contentType);

// Returns true if the computed MIME type of the resource depends on its resource header. A caller that has to wait for
// the bytes reads the header (mimesniff/#reading-the-resource-header) only if this returns true.
bool prMimeSniffNeedsHeader(const PrMimeSniffResource* resource);

// Returns the computed MIME type of the resource (mimesniff/#determining-the-computed-mime-type-of-a-resource).
// `header` is the resource header: the first kPrMimeSniffMaxHeaderBytes bytes of the resource, or fewer if the resource
// ends or the caller stops waiting first. Bytes past the limit are ignored. The result is `resource->supplied` or a
// static string.
PrStringView prMimeSniffComputedType(const PrMimeSniffResource* resource, PrByteView header);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
