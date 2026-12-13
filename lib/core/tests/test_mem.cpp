#include "pr/mem.h"

#include "tools/harness/test.h"

TEST_CASE("secrets compare equal only where every byte is equal") {
    const uint8_t a[4] = {1, 2, 3, 4};
    const uint8_t b[4] = {1, 2, 3, 5};
    CHECK(prMemEqualsSecret(a, a, 4));
    CHECK(!prMemEqualsSecret(a, b, 4));
    CHECK(prMemEqualsSecret(a, b, 3));
    CHECK(prMemEqualsSecret(a, b, 0));
}

TEST_CASE("a mismatch is the bytes that two runs start with alike") {
    CHECK(prMemMismatch("abc", "abd", 3) == 2);
    CHECK(prMemMismatch("abc", "abc", 3) == 3);
    CHECK(prMemMismatch("abc", "xbc", 0) == 0);
    CHECK(prMemMismatch("abcdefghij", "abcdefghij", 10) == 10);
    CHECK(prMemMismatch("abcdefghijklmnop", "abcdefghijklmnoq", 16) == 15);
    // At each byte of a word and past it.
    const char a[24] = "abcdefghijklmnopqrstuvw";
    for (size_t k = 0; k < 23; ++k) {
        char b[24];
        prMemCopy(b, a, sizeof(b));
        b[k] = 'X';
        CHECK(prMemMismatch(a, b, 23) == k);
    }
}
