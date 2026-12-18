#include "pr/digest_hmac.h"
#include "pr/digest_md5.h"
#include "pr/digest_pbkdf2.h"
#include "pr/digest_sha1.h"
#include "pr/digest_sha256.h"
#include "pr/digest_sha512.h"

int prTestDigestCApi(void);

// The public headers compiled as C.
int prTestDigestCApi(void) {
    static const uint8_t message[] = {'a', 'b', 'c'};
    PrByteView bytes = {message, sizeof(message)};
    uint8_t md5[kPrDigestMd5Bytes];
    prDigestMd5(bytes, md5);
    uint8_t sha1[kPrDigestSha1Bytes];
    prDigestSha1(bytes, sha1);
    uint8_t sha256[kPrDigestSha256Bytes];
    prDigestSha256(bytes, sha256);
    uint8_t sha384[kPrDigestSha384Bytes];
    prDigestSha384(bytes, sha384);
    uint8_t sha512[kPrDigestSha512Bytes];
    prDigestSha512(bytes, sha512);
    uint8_t hmac[kPrDigestSha256Bytes];
    prDigestHmacSha256(bytes, bytes, hmac);
    uint8_t key[8];
    prDigestPbkdf2HmacSha256(bytes, bytes, 1, key, sizeof(key));
    return md5[0] != 0x90 || sha1[0] != 0xa9 || sha256[0] != 0xba || sha384[0] != 0xcb || sha512[0] != 0xdd;
}
