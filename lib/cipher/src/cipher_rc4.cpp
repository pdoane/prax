// RC4: the key-scheduling algorithm and the pseudo-random generation algorithm.

#include "pr/cipher_rc4.h"

#include "pr/assert.h"

void prCipherRc4Init(PrCipherRc4* rc4, PrByteView key) {
    PR_ASSERT(key.size >= 1 && key.size <= kPrCipherRc4MaxKeyBytes);
    for (uint32_t i = 0; i < 256; ++i)
        rc4->state[i] = uint8_t(i);
    uint8_t j = 0;
    for (uint32_t i = 0; i < 256; ++i) {
        j = uint8_t(j + rc4->state[i] + key.data[i % key.size]);
        uint8_t swap = rc4->state[i];
        rc4->state[i] = rc4->state[j];
        rc4->state[j] = swap;
    }
    rc4->i = 0;
    rc4->j = 0;
}

void prCipherRc4Apply(PrCipherRc4* rc4, const uint8_t* PR_NULLABLE in, uint8_t* PR_NULLABLE out, size_t size) {
    PR_ASSERT((in != nullptr && out != nullptr) || size == 0);
    uint8_t i = rc4->i;
    uint8_t j = rc4->j;
    uint8_t* state = rc4->state;
    for (size_t at = 0; at < size; ++at) {
        i = uint8_t(i + 1);
        j = uint8_t(j + state[i]);
        uint8_t swap = state[i];
        state[i] = state[j];
        state[j] = swap;
        out[at] = in[at] ^ state[uint8_t(state[i] + state[j])];
    }
    rc4->i = i;
    rc4->j = j;
}

void prCipherRc4(PrByteView key, const uint8_t* PR_NULLABLE in, uint8_t* PR_NULLABLE out, size_t size) {
    PrCipherRc4 rc4;
    prCipherRc4Init(&rc4, key);
    prCipherRc4Apply(&rc4, in, out, size);
}
