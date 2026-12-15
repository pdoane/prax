# Digest: cryptographic hashes (MD5, SHA-1, SHA-256, SHA-384 and SHA-512), HMAC message authentication codes, and
# PBKDF2 key derivation.
pr_library(digest INCLUDE include
    src/digest_hmac.cpp
    src/digest_md5.cpp
    src/digest_pbkdf2.cpp
    src/digest_sha1.cpp
    src/digest_sha256.cpp
    src/digest_sha512.cpp
)
target_link_libraries(pr_digest PUBLIC prax::core)

if (PR_DEVELOP)
    pr_module_tests(digest
        tests/test_digest.cpp
        tests/test_digest_c.c
    )
endif()
