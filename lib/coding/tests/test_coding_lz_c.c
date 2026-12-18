#include "pr/coding_lz.h"

int prTestCodingCApi(void);

// Copies a match through the C API, and returns zero if it repeats the pattern.
int prTestCodingCApi(void) {
    uint8_t buffer[16 + kPrCodingLzMatchSlack] = {1, 2, 3};
    prCodingLzCopyMatch(buffer + 3, 3, 12);
    for (uint32_t i = 0; i < 15; ++i) {
        if (buffer[i] != (uint8_t)(i % 3 + 1))
            return 1;
    }
    return 0;
}
