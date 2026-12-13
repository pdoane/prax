// What the backends of resources on the POSIX systems share.

#include "resource/backends/shared/src/resource_shared_posix.h"

#include "pr/memory.h"
#include "pr/posix_string.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace pr_impl {

namespace {

// Unmaps the bytes of a blob of a mapped file.
void unmap(void* PR_NULLABLE, PrByteView bytes) {
    munmap(const_cast<uint8_t*>(bytes.data), bytes.size);
}

} // namespace

const PrBlob* PR_NULLABLE resourcePosixOpen(PrStringView path) {
    char* terminated = prPosixStringCopy(path);
    if (terminated == nullptr)
        return nullptr;
    int fd = open(terminated, O_RDONLY | O_CLOEXEC);
    prMemoryFree(terminated);
    if (fd < 0)
        return nullptr;
    struct stat info;
    const PrBlob* blob = nullptr;
    if (fstat(fd, &info) == 0 && S_ISREG(info.st_mode)) {
        // An empty file has nothing to map.
        if (info.st_size == 0) {
            blob = prBlobCopy(PrByteView{});
        } else {
            void* data = mmap(nullptr, size_t(info.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
            if (data != MAP_FAILED)
                blob = prBlobCreate(PrByteView{static_cast<const uint8_t*>(data), size_t(info.st_size)}, unmap, nullptr);
        }
    }
    close(fd);
    return blob;
}

} // namespace pr_impl
