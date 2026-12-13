// The file system of the tests and the tools.

#include "tools/harness/harness_files.h"

#include "pr/assert.h"
#include "pr/file_select.h"

namespace harness {

PrFileSystem* systemFiles() {
    static PrFileSystem* const fs = prFileSystemCreate(PrFileBackend_Default);
    if (fs == nullptr)
        PR_FATAL("the build has no file system");
    return fs;
}

} // namespace harness
