// AES (FIPS 197) through tables that combine each round's SubBytes, ShiftRows and MixColumns, and decryption through
// the equivalent inverse cipher (FIPS 197 section 5.3.5), whose round keys are expanded once with the key's.

#include "pr/cipher_aes.h"

#include "pr/assert.h"
#include "pr/mem.h"

namespace pr_impl {

namespace {

// Multiplies by x in GF(2^8) modulo the polynomial of FIPS 197 section 4.2.
constexpr uint8_t timesX(uint8_t value) {
    return uint8_t(value << 1 ^ (value & 0x80 ? 0x1b : 0));
}

constexpr uint8_t multiply(uint8_t a, uint8_t b) {
    uint8_t product = 0;
    for (; b != 0; b >>= 1, a = timesX(a)) {
        if (b & 1)
            product ^= a;
    }
    return product;
}

constexpr uint8_t rotateLeft8(uint8_t value, uint32_t count) {
    return uint8_t(value << count | value >> (8 - count));
}

constexpr uint32_t rotateRight(uint32_t value, uint32_t count) {
    return value >> count | value << (32 - count);
}

// The S-box and its inverse (FIPS 197 section 5.1.1), and for each byte the column that a round makes of it in its
// first row: for encryption the S-box's byte times {02}, {01}, {01}, {03}, and for decryption the inverse S-box's byte
// times {0e}, {09}, {0d}, {0b}. The other rows are those columns rotated.
struct Tables {
    uint8_t sbox[256];
    uint8_t inverse[256];
    uint32_t encrypt[256];
    uint32_t decrypt[256];
};

constexpr Tables makeTables() {
    Tables tables{};
    // Powers of the generator {03} give each nonzero byte's logarithm, from which its multiplicative inverse follows.
    uint8_t power[256] = {};
    uint8_t logarithm[256] = {};
    uint8_t value = 1;
    for (uint32_t i = 0; i < 255; ++i) {
        power[i] = value;
        logarithm[value] = uint8_t(i);
        value = uint8_t(value ^ timesX(value));
    }
    for (uint32_t i = 0; i < 256; ++i) {
        uint8_t inverse = i == 0 ? 0 : power[(255 - logarithm[i]) % 255];
        uint8_t substituted = uint8_t(inverse ^ rotateLeft8(inverse, 1) ^ rotateLeft8(inverse, 2) ^
            rotateLeft8(inverse, 3) ^ rotateLeft8(inverse, 4) ^ 0x63);
        tables.sbox[i] = substituted;
        tables.inverse[substituted] = uint8_t(i);
    }
    for (uint32_t i = 0; i < 256; ++i) {
        uint8_t s = tables.sbox[i];
        tables.encrypt[i] = uint32_t(multiply(s, 2)) << 24 | uint32_t(s) << 16 | uint32_t(s) << 8 | multiply(s, 3);
        uint8_t v = tables.inverse[i];
        tables.decrypt[i] = uint32_t(multiply(v, 14)) << 24 | uint32_t(multiply(v, 9)) << 16 |
            uint32_t(multiply(v, 13)) << 8 | multiply(v, 11);
    }
    return tables;
}

constexpr Tables kTables = makeTables();

constexpr uint32_t byteOf(uint32_t word, uint32_t index) {
    return word >> (24 - 8 * index) & 0xff;
}

// A round's mix of four bytes, one from each of four columns, through `table` and its rotations.
inline uint32_t mix(const uint32_t* table, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return table[a] ^ rotateRight(table[b], 8) ^ rotateRight(table[c], 16) ^ rotateRight(table[d], 24);
}

inline uint32_t substitute(const uint8_t* box, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return uint32_t(box[a]) << 24 | uint32_t(box[b]) << 16 | uint32_t(box[c]) << 8 | box[d];
}

uint32_t substituteWord(uint32_t word) {
    return substitute(kTables.sbox, byteOf(word, 0), byteOf(word, 1), byteOf(word, 2), byteOf(word, 3));
}

// Runs the rounds over a block. Encryption takes each row's byte from the column `shift` places to the right, as
// ShiftRows does, and decryption from the column to the left, as InvShiftRows does.
void crypt(const uint32_t* keys, uint32_t rounds, const uint32_t* table, const uint8_t* box, bool decrypting,
        const uint8_t* in, uint8_t* out) {
    uint32_t s[4];
    for (uint32_t i = 0; i < 4; ++i)
        s[i] = prMemReadBeU32(in + 4 * i) ^ keys[i];
    // The column that row `row` of column `column` takes its byte from.
    auto from = [decrypting](uint32_t column, uint32_t row) {
        return decrypting ? (column + 4 - row) % 4 : (column + row) % 4;
    };
    for (uint32_t round = 1; round < rounds; ++round) {
        uint32_t t[4];
        for (uint32_t c = 0; c < 4; ++c)
            t[c] = mix(table, byteOf(s[from(c, 0)], 0), byteOf(s[from(c, 1)], 1), byteOf(s[from(c, 2)], 2),
                byteOf(s[from(c, 3)], 3)) ^ keys[4 * round + c];
        for (uint32_t c = 0; c < 4; ++c)
            s[c] = t[c];
    }
    for (uint32_t c = 0; c < 4; ++c) {
        uint32_t word = substitute(box, byteOf(s[from(c, 0)], 0), byteOf(s[from(c, 1)], 1), byteOf(s[from(c, 2)], 2),
            byteOf(s[from(c, 3)], 3)) ^ keys[4 * rounds + c];
        prMemWriteBeU32(out + 4 * c, word);
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

bool prCipherAesInit(PrCipherAes* aes, PrByteView key) {
    if (key.size != 16 && key.size != 24 && key.size != 32) {
        aes->rounds = 0;
        return false;
    }
    // The key expansion (FIPS 197 section 5.2).
    uint32_t words = uint32_t(key.size / 4);
    aes->rounds = words + 6;
    uint32_t total = 4 * (aes->rounds + 1);
    for (uint32_t i = 0; i < words; ++i)
        aes->encrypt[i] = prMemReadBeU32(key.data + 4 * i);
    uint32_t constant = 1;
    for (uint32_t i = words; i < total; ++i) {
        uint32_t word = aes->encrypt[i - 1];
        if (i % words == 0) {
            word = substituteWord(word << 8 | word >> 24) ^ constant << 24;
            constant = timesX(uint8_t(constant));
        } else if (words > 6 && i % words == 4) {
            word = substituteWord(word);
        }
        aes->encrypt[i] = aes->encrypt[i - words] ^ word;
    }
    // The equivalent inverse cipher takes the round keys in reverse, with InvMixColumns applied to all but the first
    // and the last. The decryption table of a byte's S-box value is InvMixColumns of that byte alone.
    for (uint32_t round = 0; round <= aes->rounds; ++round) {
        for (uint32_t c = 0; c < 4; ++c) {
            uint32_t word = aes->encrypt[4 * (aes->rounds - round) + c];
            if (round != 0 && round != aes->rounds) {
                const uint8_t* box = kTables.sbox;
                word = mix(kTables.decrypt, box[byteOf(word, 0)], box[byteOf(word, 1)], box[byteOf(word, 2)],
                    box[byteOf(word, 3)]);
            }
            aes->decrypt[4 * round + c] = word;
        }
    }
    return true;
}

void prCipherAesEncryptBlock(const PrCipherAes* aes, const uint8_t in[PR_NONNULL kPrCipherAesBlockBytes],
        uint8_t out[PR_NONNULL kPrCipherAesBlockBytes]) {
    PR_ASSERT(aes->rounds != 0);
    crypt(aes->encrypt, aes->rounds, kTables.encrypt, kTables.sbox, false, in, out);
}

void prCipherAesDecryptBlock(const PrCipherAes* aes, const uint8_t in[PR_NONNULL kPrCipherAesBlockBytes],
        uint8_t out[PR_NONNULL kPrCipherAesBlockBytes]) {
    PR_ASSERT(aes->rounds != 0);
    crypt(aes->decrypt, aes->rounds, kTables.decrypt, kTables.inverse, true, in, out);
}

void prCipherAesCbcEncrypt(const PrCipherAes* aes, uint8_t iv[PR_NONNULL kPrCipherAesBlockBytes],
        const uint8_t* PR_NULLABLE in, uint8_t* PR_NULLABLE out, size_t size) {
    PR_ASSERT(size % kPrCipherAesBlockBytes == 0 && ((in != nullptr && out != nullptr) || size == 0));
    for (size_t at = 0; at < size; at += kPrCipherAesBlockBytes) {
        uint8_t block[kPrCipherAesBlockBytes];
        for (uint32_t i = 0; i < kPrCipherAesBlockBytes; ++i)
            block[i] = in[at + i] ^ iv[i];
        prCipherAesEncryptBlock(aes, block, iv);
        prMemCopy(out + at, iv, kPrCipherAesBlockBytes);
    }
}

void prCipherAesCbcDecrypt(const PrCipherAes* aes, uint8_t iv[PR_NONNULL kPrCipherAesBlockBytes],
        const uint8_t* PR_NULLABLE in, uint8_t* PR_NULLABLE out, size_t size) {
    PR_ASSERT(size % kPrCipherAesBlockBytes == 0 && ((in != nullptr && out != nullptr) || size == 0));
    for (size_t at = 0; at < size; at += kPrCipherAesBlockBytes) {
        uint8_t cipher[kPrCipherAesBlockBytes];
        prMemCopy(cipher, in + at, kPrCipherAesBlockBytes);
        uint8_t block[kPrCipherAesBlockBytes];
        prCipherAesDecryptBlock(aes, cipher, block);
        for (uint32_t i = 0; i < kPrCipherAesBlockBytes; ++i)
            out[at + i] = block[i] ^ iv[i];
        prMemCopy(iv, cipher, kPrCipherAesBlockBytes);
    }
}
