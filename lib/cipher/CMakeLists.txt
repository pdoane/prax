# Cipher: the symmetric ciphers that formats encrypt with, RC4 and AES, by the block and in CBC mode. They serve
# reading and writing what the formats encrypt, not secrets that an adversary must not learn by timing them.
pr_library(cipher INCLUDE include
    src/cipher_aes.cpp
    src/cipher_rc4.cpp
)
target_link_libraries(pr_cipher PUBLIC prax::core)

if (PR_DEVELOP)
    pr_module_tests(cipher
        tests/test_cipher.cpp
        tests/test_cipher_c.c
    )
endif()
