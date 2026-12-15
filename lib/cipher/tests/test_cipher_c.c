#include "pr/cipher_aes.h"
#include "pr/cipher_rc4.h"

int prTestCipherCApi(void);

// The public headers compiled as C.
int prTestCipherCApi(void) {
    static const uint8_t key[16] = {0};
    PrByteView keyBytes = {key, sizeof(key)};
    uint8_t block[kPrCipherAesBlockBytes] = {0};
    PrCipherAes aes;
    if (!prCipherAesInit(&aes, keyBytes))
        return 1;
    prCipherAesEncryptBlock(&aes, block, block);
    prCipherAesDecryptBlock(&aes, block, block);
    uint8_t iv[kPrCipherAesBlockBytes] = {0};
    prCipherAesCbcEncrypt(&aes, iv, block, block, sizeof(block));
    uint8_t stream[4] = {0};
    prCipherRc4(keyBytes, stream, stream, sizeof(stream));
    return block[0] == 0 && stream[0] == 0;
}
