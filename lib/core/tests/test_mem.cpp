#include "pr/mem.h"

#include "tools/harness/test.h"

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
