#include "pr/array.h"
#include "pr/digest_hmac.h"
#include "pr/digest_md5.h"
#include "pr/digest_pbkdf2.h"
#include "pr/digest_sha1.h"
#include "pr/digest_sha256.h"
#include "pr/mem.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "tools/harness/test.h"

extern "C" int prTestDigestCApi(void);

namespace pr_impl {

namespace {

String hex(const uint8_t* bytes, size_t size) {
    String out;
    for (size_t i = 0; i < size; ++i) {
        out.append("0123456789abcdef"[bytes[i] >> 4]);
        out.append("0123456789abcdef"[bytes[i] & 15]);
    }
    return out;
}

String md5(PrStringView text) {
    uint8_t out[kPrDigestMd5Bytes];
    prDigestMd5(prStringBytes(text), out);
    return hex(out, kPrDigestMd5Bytes);
}

String sha1(PrStringView text) {
    uint8_t out[kPrDigestSha1Bytes];
    prDigestSha1(prStringBytes(text), out);
    return hex(out, kPrDigestSha1Bytes);
}

String sha256(PrStringView text) {
    uint8_t out[kPrDigestSha256Bytes];
    prDigestSha256(prStringBytes(text), out);
    return hex(out, kPrDigestSha256Bytes);
}

String hmac(PrByteView key, PrByteView message) {
    uint8_t out[kPrDigestSha256Bytes];
    prDigestHmacSha256(key, message, out);
    return hex(out, kPrDigestSha256Bytes);
}

String pbkdf2(PrStringView password, PrStringView salt, uint32_t iterations, uint32_t size) {
    Array<uint8_t> key(size);
    prDigestPbkdf2HmacSha256(prStringBytes(password), prStringBytes(salt), iterations, key.data(), size);
    return hex(key.data(), size);
}

Array<uint8_t> repeated(uint8_t value, uint32_t count) {
    Array<uint8_t> bytes(count);
    prMemFill(bytes.data(), value, count);
    return bytes;
}

String million() {
    String text;
    for (uint32_t i = 0; i < 1000000; ++i)
        text.append('a');
    return text;
}

// The bytes 0, 7, 14, ... that the incremental tests add.
Array<uint8_t> pattern(uint32_t count) {
    Array<uint8_t> bytes(count);
    for (uint32_t i = 0; i < count; ++i)
        bytes[i] = uint8_t(i * 7);
    return bytes;
}

// Checks that a digest of bytes added in pieces matches the one-call digest of the same bytes. The total sizes and
// piece sizes are near the block size, where padding and buffering behavior change.
template <typename State, size_t Bytes>
void checkPieces(void (*begin)(State*), void (*update)(State*, PrByteView), void (*end)(State*, uint8_t*),
        void (*whole)(PrByteView, uint8_t*)) {
    Array<uint8_t> bytes = pattern(300);
    const size_t totals[] = {0, 55, 56, 63, 64, 65, 119, 120, 300};
    const size_t pieceSizes[] = {1, 13, 64, 100};
    for (size_t total : totals) {
        uint8_t expected[Bytes];
        whole(PrByteView(bytes.data(), total), expected);
        for (size_t piece : pieceSizes) {
            State state;
            begin(&state);
            for (size_t at = 0; at < total; at += piece)
                update(&state, PrByteView(bytes.data() + at, total - at < piece ? total - at : piece));
            uint8_t actual[Bytes];
            end(&state, actual);
            CHECK(prMemEquals(expected, actual, Bytes));
        }
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("MD5 matches the digests of rfc 1321") {
    CHECK(md5("") == "d41d8cd98f00b204e9800998ecf8427e");
    CHECK(md5("a") == "0cc175b9c0f1b6a831c399e269772661");
    CHECK(md5("abc") == "900150983cd24fb0d6963f7d28e17f72");
    CHECK(md5("message digest") == "f96b697d7cb7938d525a2f31aaf161d0");
    CHECK(md5("abcdefghijklmnopqrstuvwxyz") == "c3fcd3d76192e4007dfb496cca67e13b");
    CHECK(md5("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789") == "d174ab98d277d9f5a5611c2c9f419d9f");
    CHECK(md5("12345678901234567890123456789012345678901234567890123456789012345678901234567890") ==
        "57edf4a22be3c955ac49da2e2107b67a");
}

TEST_CASE("SHA-1 matches the digests of rfc 3174 and FIPS 180") {
    CHECK(sha1("") == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    CHECK(sha1("abc") == "a9993e364706816aba3e25717850c26c9cd0d89d");
    // 56 bytes, whose padding needs a second block.
    CHECK(sha1("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
        "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    CHECK(sha1(million()) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
}

TEST_CASE("SHA-256 matches the digests of FIPS 180-4") {
    CHECK(sha256("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK(sha256(million()) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST_CASE("Digests of bytes added in pieces match the digests of the bytes at once") {
    checkPieces<PrDigestMd5, kPrDigestMd5Bytes>(prDigestMd5Begin, prDigestMd5Update, prDigestMd5End, prDigestMd5);
    checkPieces<PrDigestSha1, kPrDigestSha1Bytes>(prDigestSha1Begin, prDigestSha1Update, prDigestSha1End, prDigestSha1);
    checkPieces<PrDigestSha256, kPrDigestSha256Bytes>(prDigestSha256Begin, prDigestSha256Update, prDigestSha256End,
        prDigestSha256);
}

TEST_CASE("HMAC-SHA-256 matches the codes of rfc 4231") {
    CHECK(hmac(repeated(0x0b, 20), prStringBytes("Hi There")) ==
        "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    CHECK(hmac(prStringBytes("Jefe"), prStringBytes("what do ya want for nothing?")) ==
        "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    CHECK(hmac(repeated(0xaa, 20), repeated(0xdd, 50)) ==
        "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe");
    // Keys longer than a block are hashed first.
    CHECK(hmac(repeated(0xaa, 131), prStringBytes("Test Using Larger Than Block-Size Key - Hash Key First")) ==
        "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
    PrStringView longer = "This is a test using a larger than block-size key and a larger than block-size data. The "
        "key needs to be hashed before being used by the HMAC algorithm.";
    CHECK(hmac(repeated(0xaa, 131), prStringBytes(longer)) ==
        "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2");
}

TEST_CASE("HMAC-SHA-256 of a message added in pieces, from a copied keyed state, matches the code at once") {
    PrDigestHmacSha256 keyed;
    prDigestHmacSha256Begin(&keyed, prStringBytes("Jefe"));
    PrDigestHmacSha256 copy = keyed;
    prDigestHmacSha256Update(&copy, prStringBytes("what do ya "));
    prDigestHmacSha256Update(&copy, prStringBytes("want for nothing?"));
    uint8_t pieces[kPrDigestSha256Bytes];
    prDigestHmacSha256End(&copy, pieces);
    CHECK(hex(pieces, kPrDigestSha256Bytes) == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
}

TEST_CASE("PBKDF2-HMAC-SHA-256 matches the keys of rfc 7914") {
    CHECK(pbkdf2("passwd", "salt", 1, 64) == "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc"
        "49ca9cccf179b645991664b39d77ef317c71b845b1e30bd509112041d3a19783");
    CHECK(pbkdf2("Password", "NaCl", 80000, 64) == "4ddcd8f60b98be21830cee5ef22701f9641a4418d04c0414aeff08876b34ab56"
        "a1d425a1225833549adb841b51c9b3176a272bdebba1d078478f62b397f33c8d");
}

TEST_CASE("PBKDF2-HMAC-SHA-256 derives keys of any size and number of rounds") {
    CHECK(pbkdf2("password", "salt", 1, 32) == "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b");
    CHECK(pbkdf2("password", "salt", 2, 32) == "ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43");
    CHECK(pbkdf2("password", "salt", 4096, 32) == "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a");
    // A key that ends partway through its second block.
    CHECK(pbkdf2("passwordPASSWORDpassword", "saltSALTsaltSALTsaltSALTsaltSALTsalt", 4096, 40) ==
        "348c89dbcbd32b2f32d814b8116e84cf2b17347ebc1800181c4e2a1fb8dd53e1c635518c7dac47e9");
    // A key shorter than a block, taken from the start of the longer key.
    CHECK(pbkdf2("password", "salt", 2, 7) == "ae4d0c95af6b46");
}

TEST_CASE("Digest's public headers compile as C") {
    CHECK(prTestDigestCApi() == 0);
}
