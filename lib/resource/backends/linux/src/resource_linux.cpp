// The resources of a program on Linux and Android.

#include "pr/resource_linux.h"

#include "pr/raw_string.h"

#include "resource/backends/shared/src/resource_shared_directory.h"
#include "resource/backends/shared/src/resource_shared_posix.h"

#include <limits.h>
#include <unistd.h>

using namespace pr_impl;

PrResources* PR_NULLABLE prResourceLinuxCreate(void) {
    char path[PATH_MAX];
    ssize_t size = readlink("/proc/self/exe", path, sizeof(path));
    if (size <= 0 || size_t(size) >= sizeof(path))
        return nullptr;
    return resourceDirectoryCreate(resourceDirectoryBeside(PrStringView{path, size_t(size)}), resourcePosixOpen);
}
