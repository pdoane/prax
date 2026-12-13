// What the backends of resources on the POSIX systems share: a file of the system mapped whole.

#pragma once

#include "pr/base.h"
#include "pr/blob.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Opens the regular file at the system's `path`, mapped with mmap, or as a blob of no bytes if it is empty. Returns
// null if it does not open or is not a regular file.
const PrBlob* PR_NULLABLE resourcePosixOpen(PrStringView path);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
