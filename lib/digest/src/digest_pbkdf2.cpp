// PBKDF2 with HMAC-SHA-256 (RFC 8018 section 5.2).

#include "pr/digest_pbkdf2.h"

#include "pr/assert.h"
#include "pr/digest_hmac.h"
#include "pr/mem.h"

void prDigestPbkdf2HmacSha256(PrByteView password, PrByteView salt, uint32_t iterations, uint8_t* out, size_t size) {
    PR_ASSERT(iterations >= 1 && size >= 1);
    // Every round uses the password as its key, so process the keyed pads once and copy that state for each round.
    PrDigestHmacSha256 keyed;
    prDigestHmacSha256Begin(&keyed, password);
    uint8_t index[4];
    for (uint32_t block = 1; size != 0; ++block) {
        // The block is U_1 ^ U_2 ^ ... ^ U_c, where U_1 = PRF(P, S || INT(i)) and U_j = PRF(P, U_{j-1}).
        PrDigestHmacSha256 hmac = keyed;
        prDigestHmacSha256Update(&hmac, salt);
        prMemWriteBeU32(index, block);
        prDigestHmacSha256Update(&hmac, index);
        uint8_t round[kPrDigestSha256Bytes];
        prDigestHmacSha256End(&hmac, round);
        uint8_t sum[kPrDigestSha256Bytes];
        prMemCopy(sum, round, kPrDigestSha256Bytes);
        for (uint32_t i = 1; i < iterations; ++i) {
            hmac = keyed;
            prDigestHmacSha256Update(&hmac, round);
            prDigestHmacSha256End(&hmac, round);
            for (uint32_t j = 0; j < kPrDigestSha256Bytes; ++j)
                sum[j] ^= round[j];
        }
        size_t taken = size < kPrDigestSha256Bytes ? size : kPrDigestSha256Bytes;
        prMemCopy(out, sum, taken);
        out += taken;
        size -= taken;
    }
}
