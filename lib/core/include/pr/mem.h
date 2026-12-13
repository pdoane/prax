// Memory: operations on raw bytes, and reads and writes of integers in them.

#pragma once

#include "pr/base.h"
#include "pr/integer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The C library's functions, through Clang's and GCC's builtins, or under MSVC, which has none of them, through the
// library's own functions, which it inlines as intrinsics.
#if defined(_MSC_VER) && !defined(__clang__)
void* __cdecl memcpy(void* destination, const void* source, size_t size);
void* __cdecl memmove(void* destination, const void* source, size_t size);
void* __cdecl memset(void* destination, int value, size_t size);
int __cdecl memcmp(const void* left, const void* right, size_t size);
#if defined(__cplusplus)
const void* __cdecl memchr(const void* bytes, int value, size_t size);
#else
void* __cdecl memchr(const void* bytes, int value, size_t size);
#endif
#define PR_MEM_BUILTIN(name) name
#else
#define PR_MEM_BUILTIN(name) __builtin_##name
#endif

// Copies `size` bytes from `source` to `destination`. The ranges must not overlap.
static inline void prMemCopy(void* destination, const void* source, size_t size) {
    PR_MEM_BUILTIN(memcpy)(destination, source, size);
}

// Copies `size` bytes from `source` to `destination`. The ranges may overlap.
static inline void prMemMove(void* destination, const void* source, size_t size) {
    PR_MEM_BUILTIN(memmove)(destination, source, size);
}

// Zeroes the `size` bytes at `destination`.
static inline void prMemZero(void* destination, size_t size) {
    PR_MEM_BUILTIN(memset)(destination, 0, size);
}

// AddressSanitizer's marks of memory that no code may touch, which an allocator of its own sets on what it frees and
// clears on what it hands out, so that a use of freed memory is reported as the system allocator's is.
#if PR_ADDRESS_SANITIZER
void __asan_poison_memory_region(void const volatile* address, size_t size);
void __asan_unpoison_memory_region(void const volatile* address, size_t size);
#endif

// Marks the `size` bytes at `memory` as memory that no code may touch, or as memory that code may touch again. Does
// nothing in a build without AddressSanitizer.
static inline void prMemPoison(const void* memory, size_t size) {
#if PR_ADDRESS_SANITIZER
    __asan_poison_memory_region(memory, size);
#else
    (void)memory;
    (void)size;
#endif
}
static inline void prMemUnpoison(const void* memory, size_t size) {
#if PR_ADDRESS_SANITIZER
    __asan_unpoison_memory_region(memory, size);
#else
    (void)memory;
    (void)size;
#endif
}

// Returns true if the `size` bytes at `a` and `b` are equal, in time that depends only on `size`, as for comparing a
// secret or a code from a peer: the time reveals nothing about where they differ.
static inline bool prMemEqualsSecret(const void* a, const void* b, size_t size) {
    // Read through volatile pointers, so that the compiler cannot turn this into an early-exit comparison.
    const volatile uint8_t* left = PR_VALUE_CAST(const volatile uint8_t*, a);
    const volatile uint8_t* right = PR_VALUE_CAST(const volatile uint8_t*, b);
    uint8_t difference = 0;
    for (size_t i = 0; i < size; ++i)
        difference = PR_VALUE_CAST(uint8_t, difference | (left[i] ^ right[i]));
    return difference == 0;
}

// Sets the `size` bytes at `destination` to `value`.
static inline void prMemFill(void* destination, uint8_t value, size_t size) {
    PR_MEM_BUILTIN(memset)(destination, value, size);
}

// Returns the first of the `size` bytes at `bytes` that equals `value`, or null if none does.
static inline const char* PR_NULLABLE prMemFind(const char* bytes, char value, size_t size) {
    return PR_VALUE_CAST(const char*, PR_MEM_BUILTIN(memchr)(bytes, PR_VALUE_CAST(uint8_t, value), size));
}

// Compares the `size` bytes at `left` and `right`. Returns a negative value, zero or a positive value if `left` sorts
// before, with or after `right`.
static inline int prMemCompare(const void* left, const void* right, size_t size) {
    return PR_MEM_BUILTIN(memcmp)(left, right, size);
}

// Returns true if the `size` bytes at `left` and `right` are equal.
static inline bool prMemEquals(const void* left, const void* right, size_t size) {
    return PR_MEM_BUILTIN(memcmp)(left, right, size) == 0;
}

// Reads an unsigned integer at `bytes` in the byte order of the machine. `bytes` need not be aligned.
static inline uint32_t prMemReadU32(const void* bytes) {
    uint32_t value;
    prMemCopy(&value, bytes, sizeof(value));
    return value;
}
static inline uint64_t prMemReadU64(const void* bytes) {
    uint64_t value;
    prMemCopy(&value, bytes, sizeof(value));
    return value;
}

// Reads or writes an unsigned integer at `bytes` in big-endian (Be) or little-endian (Le) byte order, regardless of the
// byte order of the machine.
PR_CONSTEXPR uint16_t prMemReadBeU16(const uint8_t* bytes) {
    return PR_VALUE_CAST(uint16_t, (bytes[0] << 8) | bytes[1]);
}
PR_CONSTEXPR uint32_t prMemReadBeU32(const uint8_t* bytes) {
    return (PR_VALUE_CAST(uint32_t, bytes[0]) << 24) | (PR_VALUE_CAST(uint32_t, bytes[1]) << 16) |
        (PR_VALUE_CAST(uint32_t, bytes[2]) << 8) | bytes[3];
}
PR_CONSTEXPR uint64_t prMemReadBeU64(const uint8_t* bytes) {
    return (PR_VALUE_CAST(uint64_t, prMemReadBeU32(bytes)) << 32) | PR_VALUE_CAST(uint64_t, prMemReadBeU32(bytes + 4));
}
PR_CONSTEXPR uint16_t prMemReadLeU16(const uint8_t* bytes) {
    return PR_VALUE_CAST(uint16_t, bytes[0] | (bytes[1] << 8));
}
PR_CONSTEXPR uint32_t prMemReadLeU32(const uint8_t* bytes) {
    return bytes[0] | (PR_VALUE_CAST(uint32_t, bytes[1]) << 8) | (PR_VALUE_CAST(uint32_t, bytes[2]) << 16) |
        (PR_VALUE_CAST(uint32_t, bytes[3]) << 24);
}
PR_CONSTEXPR uint64_t prMemReadLeU64(const uint8_t* bytes) {
    return PR_VALUE_CAST(uint64_t, prMemReadLeU32(bytes)) | (PR_VALUE_CAST(uint64_t, prMemReadLeU32(bytes + 4)) << 32);
}

// Returns the number of bytes that `left` and `right`, each of `size` bytes, start with alike: the index of the first
// byte that differs, or `size`. Eight bytes compare at a time: the lowest set bit of their difference, read in
// little-endian order, is in the first byte that differs.
static inline size_t prMemMismatch(const void* left, const void* right, size_t size) {
    const uint8_t* a = PR_POINTER_CAST(const uint8_t*, left);
    const uint8_t* b = PR_POINTER_CAST(const uint8_t*, right);
    size_t at = 0;
    for (; at + 8 <= size; at += 8) {
        uint64_t difference = prMemReadLeU64(a + at) ^ prMemReadLeU64(b + at);
        if (difference != 0)
            return at + prU64LowestBit(difference) / 8;
    }
    while (at < size && a[at] == b[at])
        ++at;
    return at;
}
PR_CONSTEXPR void prMemWriteBeU32(uint8_t* bytes, uint32_t value) {
    bytes[0] = PR_VALUE_CAST(uint8_t, value >> 24);
    bytes[1] = PR_VALUE_CAST(uint8_t, value >> 16);
    bytes[2] = PR_VALUE_CAST(uint8_t, value >> 8);
    bytes[3] = PR_VALUE_CAST(uint8_t, value);
}
PR_CONSTEXPR void prMemWriteBeU64(uint8_t* bytes, uint64_t value) {
    prMemWriteBeU32(bytes, PR_VALUE_CAST(uint32_t, value >> 32));
    prMemWriteBeU32(bytes + 4, PR_VALUE_CAST(uint32_t, value));
}
PR_CONSTEXPR void prMemWriteLeU16(uint8_t* bytes, uint16_t value) {
    bytes[0] = PR_VALUE_CAST(uint8_t, value);
    bytes[1] = PR_VALUE_CAST(uint8_t, value >> 8);
}
PR_CONSTEXPR void prMemWriteLeU32(uint8_t* bytes, uint32_t value) {
    prMemWriteLeU16(bytes, PR_VALUE_CAST(uint16_t, value));
    prMemWriteLeU16(bytes + 2, PR_VALUE_CAST(uint16_t, value >> 16));
}
PR_CONSTEXPR void prMemWriteLeU64(uint8_t* bytes, uint64_t value) {
    prMemWriteLeU32(bytes, PR_VALUE_CAST(uint32_t, value));
    prMemWriteLeU32(bytes + 4, PR_VALUE_CAST(uint32_t, value >> 32));
}

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
