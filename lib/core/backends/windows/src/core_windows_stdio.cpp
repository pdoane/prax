// The Windows backend of the standard streams.

#include "pr/core_windows_stdio.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace pr_impl {

namespace {

// The most bytes that one ReadFile or WriteFile call transfers.
constexpr size_t kChunk = 0x40000000;

} // namespace

} // namespace pr_impl

using namespace pr_impl;

bool prCoreWindowsStdioStreamWrite(PrStdioStream stream, PrByteView bytes) {
    HANDLE handle = GetStdHandle(stream == PrStdioStream_Error ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
    if (handle == nullptr || handle == INVALID_HANDLE_VALUE)
        return false;
    size_t written = 0;
    while (written < bytes.size) {
        DWORD chunk = bytes.size - written > kChunk ? DWORD(kChunk) : DWORD(bytes.size - written);
        DWORD wrote = 0;
        if (!WriteFile(handle, bytes.data + written, chunk, &wrote, nullptr) || wrote == 0)
            return false;
        written += wrote;
    }
    return true;
}

size_t prCoreWindowsStdioStreamRead(PrStdioStream, void* out, size_t capacity) {
    HANDLE handle = GetStdHandle(STD_INPUT_HANDLE);
    if (handle == nullptr || handle == INVALID_HANDLE_VALUE)
        return 0;
    DWORD chunk = capacity > kChunk ? DWORD(kChunk) : DWORD(capacity);
    DWORD got = 0;
    if (!ReadFile(handle, out, chunk, &got, nullptr))
        return 0;
    return got;
}
