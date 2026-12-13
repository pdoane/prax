// What the backends of resources share where a platform keeps a program's resources as the files of a directory.

#pragma once

#include "pr/base.h"
#include "pr/blob.h"
#include "pr/raw_string.h"
#include "pr/resource.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The directory of the resources of a program that is not in an application bundle: <executable>.resources beside the
// executable at `executable`, without the executable's extension, so that a.exe's are in a.resources. Returns the null
// string if `executable` is empty. The caller releases the string with prRawStringReset.
PrRawString resourceDirectoryBeside(PrStringView executable);

// Opens the regular file at the system's `path`, as prResourcesOpen opens a resource.
typedef const PrBlob* PR_NULLABLE (*ResourceFileOpenFn)(PrStringView path);

// Creates resources that are the files under `directory`, which it takes, each opened with `open` at its name under the
// directory.
PrResources* resourceDirectoryCreate(PrRawString directory, ResourceFileOpenFn open);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
