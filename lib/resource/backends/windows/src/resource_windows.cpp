// The resources of a program on Windows.

#include "pr/resource_windows.h"

#include "pr/memory.h"
#include "pr/raw_string.h"
#include "pr/windows_string.h"

#include "resource/backends/shared/src/resource_shared_directory.h"

#include <windows.h>

namespace pr_impl {

namespace {

// Unmaps the bytes of a blob of a mapped file.
void unmap(void* PR_NULLABLE, PrByteView bytes) {
    UnmapViewOfFile(bytes.data);
}

// Opens the regular file at the system's `path`, mapped whole, or as a blob of no bytes if it is empty.
const PrBlob* PR_NULLABLE openFile(PrStringView path) {
    wchar_t* wide = prWindowsWidenCopy(path, nullptr);
    if (wide == nullptr)
        return nullptr;
    // A directory does not open without FILE_FLAG_BACKUP_SEMANTICS, so only files reach the checks below.
    HANDLE file = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    prMemoryFree(wide);
    if (file == INVALID_HANDLE_VALUE)
        return nullptr;
    LARGE_INTEGER size;
    const PrBlob* blob = nullptr;
    bool sized = GetFileType(file) == FILE_TYPE_DISK && GetFileSizeEx(file, &size);
    // An empty file has nothing to map.
    if (sized && size.QuadPart == 0)
        blob = prBlobCopy(PrByteView{});
    if (sized && size.QuadPart > 0 && uint64_t(size.QuadPart) <= SIZE_MAX) {
        HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (mapping != nullptr) {
            // The view keeps the mapping object alive, so neither handle outlives this call.
            void* data = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
            if (data != nullptr)
                blob = prBlobCreate(PrByteView{static_cast<const uint8_t*>(data), size_t(size.QuadPart)}, unmap, nullptr);
            CloseHandle(mapping);
        }
    }
    CloseHandle(file);
    return blob;
}

// Returns the path of the process's executable, or the null string if the system does not name it. A path longer than
// MAX_PATH takes a larger buffer, up to the longest path that Windows has.
PrRawString executablePath() {
    wchar_t buffer[MAX_PATH];
    DWORD size = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (size != 0 && size < MAX_PATH)
        return prWindowsNarrowToRawString(buffer, size);
    constexpr DWORD kLongest = 32768;
    wchar_t* large = static_cast<wchar_t*>(prMemoryAlloc(kLongest * sizeof(wchar_t)));
    size = GetModuleFileNameW(nullptr, large, kLongest);
    PrRawString path = size != 0 && size < kLongest ? prWindowsNarrowToRawString(large, size) : prRawStringNull();
    prMemoryFree(large);
    return path;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrResources* PR_NULLABLE prResourceWindowsCreate(void) {
    PrRawString executable = executablePath();
    PrRawString directory = resourceDirectoryBeside(prRawStringView(&executable));
    prRawStringReset(&executable);
    if (prRawStringIsNull(&directory))
        return nullptr;
    return resourceDirectoryCreate(directory, openFile);
}
