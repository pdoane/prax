// RC4, the stream cipher, which encrypts and decrypts alike by XORing a keystream into the bytes. RC4 is broken, so use
// it only where a format requires it, such as reading PDF files that older security handlers encrypted. Its state is
// indexed by bytes of the key, so the time that it takes, through the cache, depends on them.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The longest key, in bytes.
enum { kPrCipherRc4MaxKeyBytes = 256 };

// A keystream: the permutation and its two indices. A copy continues independently of the original.
typedef struct PrCipherRc4 {
    uint8_t state[256];
    uint8_t i;
    uint8_t j;
} PrCipherRc4;

// Initializes the keystream of `key`, which holds 1 to kPrCipherRc4MaxKeyBytes bytes.
void prCipherRc4Init(PrCipherRc4* rc4, PrByteView key);

// XORs the next `size` bytes of the keystream into `in`, writing to `out`, which may be `in`.
void prCipherRc4Apply(PrCipherRc4* rc4, const uint8_t* PR_NULLABLE in, uint8_t* PR_NULLABLE out, size_t size);

// Encrypts or decrypts `size` bytes of `in` with `key` from the start of its keystream, writing to `out`, which may be
// `in`.
void prCipherRc4(PrByteView key, const uint8_t* PR_NULLABLE in, uint8_t* PR_NULLABLE out, size_t size);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
