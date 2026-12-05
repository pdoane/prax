// Blob and File in lib/js (FileAPI/#blob-section), whose handles are lib/fetch's blobs.
//
// FileAPI - https://w3c.github.io/FileAPI/

#pragma once

#include "pr/fetch_blob_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines Blob and File on the realm's global object.
void fetchJsDefineBlobs(PrJsRealm* realm);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
