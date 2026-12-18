// AES (FIPS 197), the block cipher of 128-bit blocks under 128-, 192- and 256-bit keys, by the block and in the cipher
// block chaining mode (NIST SP 800-38A section 6.2).
//
// The implementation looks up tables by bytes of the key and the data, so the time that it takes, through the cache,
// depends on them. It serves formats that encrypt what a program reads, such as PDF files, and not secrets that an
// adversary who can measure its timing must not learn.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The size of a block, and of an initialization vector, in bytes.
enum { kPrCipherAesBlockBytes = 16 };

// The round keys of one key, for encryption and for decryption. A key is expanded once for any number of blocks.
typedef struct PrCipherAes {
    uint32_t encrypt[60];
    uint32_t decrypt[60];
    uint32_t rounds;            // 10, 12 or 14
} PrCipherAes;

// Expands `key`, which holds 16, 24 or 32 bytes. Returns false for any other size, and leaves `aes` unusable.
bool prCipherAesInit(PrCipherAes* aes, PrByteView key);

// Encrypt or decrypt one block of `in` to `out`, which may be `in`.
void prCipherAesEncryptBlock(const PrCipherAes* aes, const uint8_t in[PR_NONNULL kPrCipherAesBlockBytes],
    uint8_t out[PR_NONNULL kPrCipherAesBlockBytes]);
void prCipherAesDecryptBlock(const PrCipherAes* aes, const uint8_t in[PR_NONNULL kPrCipherAesBlockBytes],
    uint8_t out[PR_NONNULL kPrCipherAesBlockBytes]);

// Encrypt or decrypt `size` bytes of `in` in CBC mode to `out`, which may be `in`. `size` is a multiple of the block
// size: padding is the caller's. `iv` holds the initialization vector, and on return the last block of ciphertext, so
// that a message can be processed in pieces.
void prCipherAesCbcEncrypt(const PrCipherAes* aes, uint8_t iv[PR_NONNULL kPrCipherAesBlockBytes],
    const uint8_t* PR_NULLABLE in, uint8_t* PR_NULLABLE out, size_t size);
void prCipherAesCbcDecrypt(const PrCipherAes* aes, uint8_t iv[PR_NONNULL kPrCipherAesBlockBytes],
    const uint8_t* PR_NULLABLE in, uint8_t* PR_NULLABLE out, size_t size);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
