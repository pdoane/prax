#include "pr/array.h"
#include "pr/cipher_aes.h"
#include "pr/cipher_rc4.h"
#include "pr/mem.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "tools/harness/test.h"

extern "C" int prTestCipherCApi(void);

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

uint8_t nibble(char digit) {
    return uint8_t(digit <= '9' ? digit - '0' : digit - 'a' + 10);
}

Array<uint8_t> unhex(PrStringView text) {
    Array<uint8_t> bytes(uint32_t(text.size / 2));
    for (size_t i = 0; i < text.size / 2; ++i)
        bytes[uint32_t(i)] = uint8_t(nibble(text.data[2 * i]) << 4 | nibble(text.data[2 * i + 1]));
    return bytes;
}

PrByteView view(const Array<uint8_t>& bytes) {
    return PrByteView(bytes.data(), bytes.count());
}

// The keystream of `key` at `offset`, 16 bytes, as RFC 6229 lists it.
String keystream(PrStringView key, uint32_t offset) {
    Array<uint8_t> bytes(offset + 16);
    prMemZero(bytes.data(), bytes.count());
    prCipherRc4(view(unhex(key)), bytes.data(), bytes.data(), bytes.count());
    return hex(bytes.data() + offset, 16);
}

String aesBlock(PrStringView key, PrStringView text, bool decrypt) {
    PrCipherAes aes;
    CHECK(prCipherAesInit(&aes, view(unhex(key))));
    Array<uint8_t> block = unhex(text);
    if (decrypt)
        prCipherAesDecryptBlock(&aes, block.data(), block.data());
    else
        prCipherAesEncryptBlock(&aes, block.data(), block.data());
    return hex(block.data(), block.count());
}

// SP 800-38A's plaintext and initialization vector for the CBC examples.
constexpr PrStringView kCbcPlaintext = "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"
    "30c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710";
constexpr PrStringView kCbcIv = "000102030405060708090a0b0c0d0e0f";

// Encrypts or decrypts `text` in CBC mode in pieces of `piece` blocks, carrying the vector from one to the next.
String aesCbc(PrStringView key, PrStringView text, bool decrypt, uint32_t piece) {
    PrCipherAes aes;
    CHECK(prCipherAesInit(&aes, view(unhex(key))));
    Array<uint8_t> iv = unhex(kCbcIv);
    Array<uint8_t> bytes = unhex(text);
    size_t step = piece * kPrCipherAesBlockBytes;
    for (size_t at = 0; at < bytes.count(); at += step) {
        size_t size = bytes.count() - at < step ? bytes.count() - at : step;
        if (decrypt)
            prCipherAesCbcDecrypt(&aes, iv.data(), bytes.data() + at, bytes.data() + at, size);
        else
            prCipherAesCbcEncrypt(&aes, iv.data(), bytes.data() + at, bytes.data() + at, size);
    }
    return hex(bytes.data(), bytes.count());
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("RC4 matches the keystreams of rfc 6229") {
    CHECK(keystream("0102030405", 0) == "b2396305f03dc027ccc3524a0a1118a8");
    CHECK(keystream("0102030405", 16) == "6982944f18fc82d589c403a47a0d0919");
    CHECK(keystream("0102030405", 4096) == "ff25b58995996707e51fbdf08b34d875");
    CHECK(keystream("0102030405060708090a0b0c0d0e0f10", 0) == "9ac7cc9a609d1ef7b2932899cde41b97");
    CHECK(keystream("0102030405060708090a0b0c0d0e0f10", 16) == "5248c4959014126a6e8a84f11d1a9e1c");
}

TEST_CASE("RC4 applied in pieces continues the keystream, and decrypts what it encrypted") {
    PrStringView text = "Attack at dawn, and again at dusk";
    Array<uint8_t> whole(uint32_t(text.size));
    prCipherRc4(prStringBytes("Secret"), reinterpret_cast<const uint8_t*>(text.data), whole.data(), text.size);
    CHECK(hex(whole.data(), 14) == "45a01f645fc35b383552544b9bf5");
    PrCipherRc4 rc4;
    prCipherRc4Init(&rc4, prStringBytes("Secret"));
    Array<uint8_t> pieces(uint32_t(text.size));
    for (size_t at = 0; at < text.size; at += 5) {
        size_t size = text.size - at < 5 ? text.size - at : 5;
        prCipherRc4Apply(&rc4, reinterpret_cast<const uint8_t*>(text.data) + at, pieces.data() + at, size);
    }
    CHECK(prMemEquals(whole.data(), pieces.data(), text.size));
    prCipherRc4(prStringBytes("Secret"), whole.data(), whole.data(), whole.count());
    CHECK(prMemEquals(whole.data(), text.data, text.size));
}

TEST_CASE("AES matches the examples of FIPS 197 appendix C") {
    PrStringView plaintext = "00112233445566778899aabbccddeeff";
    struct Example {
        PrStringView key;
        PrStringView ciphertext;
    };
    const Example examples[] = {
        {"000102030405060708090a0b0c0d0e0f", "69c4e0d86a7b0430d8cdb78070b4c55a"},
        {"000102030405060708090a0b0c0d0e0f1011121314151617", "dda97ca4864cdfe06eaf70a0ec0d7191"},
        {"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", "8ea2b7ca516745bfeafc49904b496089"},
    };
    for (const Example& example : examples) {
        CHECK(aesBlock(example.key, plaintext, false) == example.ciphertext);
        CHECK(aesBlock(example.key, example.ciphertext, true) == plaintext);
    }
}

TEST_CASE("AES in CBC mode matches the examples of SP 800-38A") {
    PrStringView key128 = "2b7e151628aed2a6abf7158809cf4f3c";
    PrStringView ciphertext128 = "7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b2"
        "73bed6b8e3c1743b7116e69e222295163ff1caa1681fac09120eca307586e1a7";
    PrStringView key256 = "603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4";
    PrStringView ciphertext256 = "f58c4c04d6e5f1ba779eabfb5f7bfbd69cfc4e967edb808d679f777bc6702c7d"
        "39f23369a9d9bacfa530e26304231461b2eb05e2c39be9fcda6c19078c6a9d1b";
    // Whole, and a block at a time, which carries the vector across calls.
    const uint32_t pieces[] = {4, 1};
    for (uint32_t piece : pieces) {
        CHECK(aesCbc(key128, kCbcPlaintext, false, piece) == ciphertext128);
        CHECK(aesCbc(key128, ciphertext128, true, piece) == kCbcPlaintext);
        CHECK(aesCbc(key256, kCbcPlaintext, false, piece) == ciphertext256);
        CHECK(aesCbc(key256, ciphertext256, true, piece) == kCbcPlaintext);
    }
}

TEST_CASE("AES refuses keys of other sizes") {
    PrCipherAes aes;
    uint8_t key[33] = {};
    CHECK_FALSE(prCipherAesInit(&aes, PrByteView(key, 15)));
    CHECK_FALSE(prCipherAesInit(&aes, PrByteView(key, 33)));
    CHECK_FALSE(prCipherAesInit(&aes, PrByteView(key, 0)));
}

TEST_CASE("Cipher's public headers compile as C") {
    CHECK(prTestCipherCApi() == 0);
}
