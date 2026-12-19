// The standard security handler (ISO 32000-2, 7.6.4): the file encryption key from a password, by algorithms 2 to 7 for
// revisions 2 to 4 and 2.A and 2.B for revision 6 (and revision 5, of Adobe's extension level 3, which hashes with
// SHA-256 alone), and the decryption of strings and streams by RC4 and AES (7.6.3).

#include "pdf/src/pdf_security.h"

#include "pr/align.h"
#include "pr/charset.h"
#include "pr/cipher_aes.h"
#include "pr/cipher_rc4.h"
#include "pr/digest_md5.h"
#include "pr/digest_sha256.h"
#include "pr/digest_sha512.h"
#include "pr/mem.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/unicode_normalization.h"
#include "pr/utf8.h"

namespace pr_impl {

namespace {

// The padding of a password of revisions 2 to 4 (7.6.4.3.2, algorithm 2, step a).
constexpr uint8_t kPadding[32] = {
    0x28, 0xbf, 0x4e, 0x5e, 0x4e, 0x75, 0x8a, 0x41, 0x64, 0x00, 0x4e, 0x56, 0xff, 0xfa, 0x01, 0x08,
    0x2e, 0x2e, 0x00, 0xb6, 0xd0, 0x68, 0x3e, 0x80, 0x2f, 0x0c, 0xa9, 0xfe, 0x64, 0x53, 0x69, 0x7a,
};

// The longest password of revisions 5 and 6, in bytes of UTF-8 (7.6.4.3.3, algorithm 2.A, step a).
constexpr size_t kMaxPasswordBytes = 127;

// The values of the encryption dictionary that the handler reads.
struct Dictionary {
    int64_t version;
    int64_t revision;
    int64_t length;                 // /Length in bits, or -1 if absent
    uint32_t permissions;
    bool encryptMetadata;
    PrByteView owner;               // /O
    PrByteView user;                // /U
    PrByteView ownerKey;            // /OE
    PrByteView userKey;             // /UE
    PrByteView id;                  // the first string of the trailer's /ID
};

PrByteView stringOf(const PrPdfValue& value) {
    return value.kind == PrPdfKind_String ? PrByteView{value.string, value.count} : PrByteView{};
}

// ---------------------------------------------------------------------------------------------------------------------
// Passwords

// The characters that SASLprep maps to nothing (RFC 3454, table B.1).
bool mappedToNothing(uint32_t c) {
    return c == 0x00ad || c == 0x034f || c == 0x1806 || (c >= 0x180b && c <= 0x180d) || (c >= 0x200b && c <= 0x200d) ||
        c == 0x2060 || (c >= 0xfe00 && c <= 0xfe0f) || c == 0xfeff;
}

// The non-ASCII space characters that SASLprep maps to a space (RFC 3454, table C.1.2).
bool nonAsciiSpace(uint32_t c) {
    return c == 0x00a0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200b) || c == 0x202f || c == 0x205f || c == 0x3000;
}

// Returns `password` prepared by SASLprep's mapping and normalization (RFC 4013, sections 2.1 and 2.2), as revision 6
// prepares a password (7.6.4.3.3, algorithm 2.A, step a). Its prohibitions and bidirectional checks are not applied: a
// password that they refuse prepares to one that opens no file that a conforming writer wrote. The caller releases the
// result with prRawStringReset.
PrRawString saslPrepare(PrStringView password) {
    PrRawString mapped = prRawStringEmpty();
    for (size_t at = 0; at < password.size;) {
        uint32_t c = 0;
        at += prWtf8DecodeScalar(password, at, &c);
        if (mappedToNothing(c))
            continue;
        if (nonAsciiSpace(c))
            c = ' ';
        char bytes[kPrUtf8MaxBytes];
        prRawStringAppend(&mapped, PrStringView{bytes, prUtf8Encode(c, bytes)});
    }
    PrRawString normalized = prUnicodeNormalize(prRawStringView(&mapped), PrUnicodeNormalForm_Nfkc);
    prRawStringReset(&mapped);
    return normalized;
}

// Returns the bytes of a password of revisions 2 to 4, whose text is in PDFDocEncoding (7.6.4.3.2, algorithm 2, step
// a): the text's PDFDocEncoding if it holds every character, and the text's UTF-8 otherwise, at most 32 bytes. The
// caller releases the result with prRawStringReset.
PrRawString legacyPassword(PrStringView password) {
    PrCharsetEncoder encoder = prCharsetEncoderMake(PrCharset_PdfDoc);
    RawArray<char> bytes;
    bytes.resize(uint32_t(prCharsetEncodeMaxSize(&encoder, password.size)) + 1);
    size_t size = 0;
    uint32_t unencoded = kPrCharsetUnencodedNone;
    prCharsetEncode(&encoder, password, PrCharsetInput_Final, bytes.data, &size, &unencoded);
    PrStringView encoded = unencoded == kPrCharsetUnencodedNone ? PrStringView{bytes.data, size} : password;
    PrRawString out = prRawStringCopy(prStringHead(encoded, 32));
    bytes.reset();
    return out;
}

// Writes the first 32 bytes of `password` padded with kPadding (algorithm 2, step a).
void pad(PrByteView password, uint8_t out[32]) {
    size_t size = password.size < 32 ? password.size : 32;
    if (size != 0)
        prMemCopy(out, password.data, size);
    prMemCopy(out + size, kPadding, 32 - size);
}

// ---------------------------------------------------------------------------------------------------------------------
// Revisions 2 to 4

// Computes the file encryption key of `keyBytes` from a padded password (algorithm 2).
void legacyKey(const Dictionary& d, const uint8_t padded[32], uint32_t keyBytes, uint8_t* key) {
    PrDigestMd5 md5;
    prDigestMd5Begin(&md5);
    prDigestMd5Update(&md5, PrByteView{padded, 32});
    prDigestMd5Update(&md5, PrByteView{d.owner.data, 32});
    uint8_t permissions[4];
    prMemWriteLeU32(permissions, d.permissions);
    prDigestMd5Update(&md5, PrByteView{permissions, 4});
    prDigestMd5Update(&md5, d.id);
    if (d.revision >= 4 && !d.encryptMetadata) {
        constexpr uint8_t kUnencryptedMetadata[4] = {0xff, 0xff, 0xff, 0xff};
        prDigestMd5Update(&md5, PrByteView{kUnencryptedMetadata, 4});
    }
    uint8_t hash[kPrDigestMd5Bytes];
    prDigestMd5End(&md5, hash);
    if (d.revision >= 3) {
        for (uint32_t i = 0; i < 50; ++i)
            prDigestMd5(PrByteView{hash, keyBytes}, hash);
    }
    prMemCopy(key, hash, keyBytes);
}

// Returns true if `key` is the key of the user's password: the /U that it computes matches the file's (algorithms 4, 5
// and 6).
bool legacyUserMatches(const Dictionary& d, const uint8_t* key, uint32_t keyBytes) {
    uint8_t computed[32];
    if (d.revision == 2) {
        prCipherRc4(PrByteView{key, keyBytes}, kPadding, computed, 32);
        return prMemEquals(computed, d.user.data, 32);
    }
    PrDigestMd5 md5;
    prDigestMd5Begin(&md5);
    prDigestMd5Update(&md5, PrByteView{kPadding, 32});
    prDigestMd5Update(&md5, d.id);
    prDigestMd5End(&md5, computed);
    uint8_t round[16];
    for (uint32_t i = 0; i < 20; ++i) {
        for (uint32_t k = 0; k < keyBytes; ++k)
            round[k] = uint8_t(key[k] ^ i);
        prCipherRc4(PrByteView{round, keyBytes}, computed, computed, 16);
    }
    // Only the first 16 bytes of /U are the hash; the rest is arbitrary padding.
    return prMemEquals(computed, d.user.data, 16);
}

// Returns true, and writes the file encryption key, if `password` is the user's password (algorithm 6).
bool legacyUser(const Dictionary& d, PrByteView password, uint32_t keyBytes, uint8_t* key) {
    uint8_t filled[32];
    pad(password, filled);
    legacyKey(d, filled, keyBytes, key);
    return legacyUserMatches(d, key, keyBytes);
}

// Returns true, and writes the file encryption key, if `password` is the owner's password: the user's password that /O
// encrypts with the key of the owner's opens the file (algorithm 7).
bool legacyOwner(const Dictionary& d, PrByteView password, uint32_t keyBytes, uint8_t* key) {
    uint8_t hash[kPrDigestMd5Bytes];
    uint8_t filled[32];
    pad(password, filled);
    prDigestMd5(PrByteView{filled, 32}, hash);
    if (d.revision >= 3) {
        for (uint32_t i = 0; i < 50; ++i)
            prDigestMd5(PrByteView{hash, kPrDigestMd5Bytes}, hash);
    }
    uint8_t user[32];
    prMemCopy(user, d.owner.data, 32);
    if (d.revision == 2) {
        prCipherRc4(PrByteView{hash, keyBytes}, user, user, 32);
    } else {
        uint8_t round[16];
        for (uint32_t i = 20; i-- > 0;) {
            for (uint32_t k = 0; k < keyBytes; ++k)
                round[k] = uint8_t(hash[k] ^ i);
            prCipherRc4(PrByteView{round, keyBytes}, user, user, 32);
        }
    }
    // The decrypted password is padded already.
    legacyKey(d, user, keyBytes, key);
    return legacyUserMatches(d, key, keyBytes);
}

// ---------------------------------------------------------------------------------------------------------------------
// Revisions 5 and 6

// Computes the hash of algorithm 2.B (revision 6), or SHA-256 alone (revision 5), of `password`, `salt` and `user`,
// which is /U's first 48 bytes for the owner's password and empty for the user's.
void hash(int64_t revision, PrByteView password, PrByteView salt, PrByteView user, uint8_t out[32]) {
    PrDigestSha256 sha;
    prDigestSha256Begin(&sha);
    prDigestSha256Update(&sha, password);
    prDigestSha256Update(&sha, salt);
    prDigestSha256Update(&sha, user);
    uint8_t k[kPrDigestSha512Bytes];
    prDigestSha256End(&sha, k);
    if (revision == 5) {
        prMemCopy(out, k, 32);
        return;
    }
    uint32_t kBytes = kPrDigestSha256Bytes;
    RawArray<uint8_t> k1;
    RawArray<uint8_t> e;
    for (uint32_t round = 0;; ++round) {
        // K1 is 64 repetitions of the password, K and the user's bytes, encrypted by AES-128 in CBC mode with K's first
        // 16 bytes as the key and its next 16 as the initialization vector.
        size_t sequence = password.size + kBytes + user.size;
        k1.resize(uint32_t(sequence * 64));
        for (uint32_t i = 0; i < 64; ++i) {
            uint8_t* at = k1.data + sequence * i;
            if (password.size != 0)
                prMemCopy(at, password.data, password.size);
            prMemCopy(at + password.size, k, kBytes);
            if (user.size != 0)
                prMemCopy(at + password.size + kBytes, user.data, user.size);
        }
        e.resize(k1.count);
        PrCipherAes aes;
        prCipherAesInit(&aes, PrByteView{k, 16});
        uint8_t iv[kPrCipherAesBlockBytes];
        prMemCopy(iv, k + 16, kPrCipherAesBlockBytes);
        prCipherAesCbcEncrypt(&aes, iv, k1.data, e.data, e.count);
        // The first 16 bytes of E as a number modulo 3, which is the sum of the bytes modulo 3, since 256 is 1 modulo
        // 3, choose the next hash.
        uint32_t sum = 0;
        for (uint32_t i = 0; i < 16; ++i)
            sum += e.data[i];
        if (sum % 3 == 0) {
            prDigestSha256(PrByteView{e.data, e.count}, k);
            kBytes = kPrDigestSha256Bytes;
        } else if (sum % 3 == 1) {
            prDigestSha384(PrByteView{e.data, e.count}, k);
            kBytes = kPrDigestSha384Bytes;
        } else {
            prDigestSha512(PrByteView{e.data, e.count}, k);
            kBytes = kPrDigestSha512Bytes;
        }
        // At least 64 rounds, and then until the last byte of E is at most the rounds done less 32.
        uint32_t done = round + 1;
        if (done >= 64 && uint32_t(e.data[e.count - 1]) + 32 <= done)
            break;
    }
    k1.reset();
    e.reset();
    prMemCopy(out, k, 32);
}

// Decrypts the 32 bytes of /UE or /OE with the key of `hashed`, by AES-256 with a zero initialization vector and no
// padding (algorithm 2.A, steps d and e).
void unwrapKey(const uint8_t hashed[32], PrByteView wrapped, uint8_t key[32]) {
    PrCipherAes aes;
    prCipherAesInit(&aes, PrByteView{hashed, 32});
    uint8_t iv[kPrCipherAesBlockBytes] = {};
    prCipherAesCbcDecrypt(&aes, iv, wrapped.data, key, 32);
}

// Returns true, and writes the file encryption key, if `password` is the user's password (algorithm 11, and 2.A step
// e).
bool modernUser(const Dictionary& d, PrByteView password, uint8_t key[32]) {
    uint8_t computed[32];
    hash(d.revision, password, PrByteView{d.user.data + 32, 8}, PrByteView{}, computed);
    if (!prMemEquals(computed, d.user.data, 32))
        return false;
    hash(d.revision, password, PrByteView{d.user.data + 40, 8}, PrByteView{}, computed);
    unwrapKey(computed, d.userKey, key);
    return true;
}

// Returns true, and writes the file encryption key, if `password` is the owner's password (algorithm 12, and 2.A step
// d).
bool modernOwner(const Dictionary& d, PrByteView password, uint8_t key[32]) {
    PrByteView user{d.user.data, 48};
    uint8_t computed[32];
    hash(d.revision, password, PrByteView{d.owner.data + 32, 8}, user, computed);
    if (!prMemEquals(computed, d.owner.data, 32))
        return false;
    hash(d.revision, password, PrByteView{d.owner.data + 40, 8}, user, computed);
    unwrapKey(computed, d.ownerKey, key);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// The encryption dictionary

// Returns the method of a crypt filter dictionary's /CFM (Table 25). /None, which leaves decryption to the handler, is
// the Identity filter here.
PrPdfCryptMethod cryptMethod(const PrPdfValue& filter, PdfSecurityResolveFn resolve, void* PR_NULLABLE context) {
    const PrPdfValue* found = prPdfDictionaryFind(&filter, "CFM");
    PrPdfValue method = found != nullptr ? resolve(context, *found) : prPdfValueNull();
    if (method.kind == PrPdfKind_Null || prPdfValueIsName(&method, "None"))
        return PrPdfCryptMethod_None;
    if (prPdfValueIsName(&method, "V2"))
        return PrPdfCryptMethod_Rc4;
    if (prPdfValueIsName(&method, "AESV2"))
        return PrPdfCryptMethod_AesV2;
    if (prPdfValueIsName(&method, "AESV3"))
        return PrPdfCryptMethod_AesV3;
    return PrPdfCryptMethod_Unsupported;
}

// Returns the method of the default crypt filter that `key` names (/StmF, /StrF or /EFF): Identity's if it names none,
// and unsupported if it names one that /CF does not define.
PrPdfCryptMethod defaultFilter(const PdfSecurityHandler& security, const PrPdfValue& encrypt, PrStringView key,
        PdfSecurityResolveFn resolve, void* PR_NULLABLE context) {
    const PrPdfValue* found = prPdfDictionaryFind(&encrypt, key);
    PrPdfValue name = found != nullptr ? resolve(context, *found) : prPdfValueNull();
    PrPdfCryptMethod method = PrPdfCryptMethod_None;
    if (name.kind == PrPdfKind_Name && !pdfSecurityFilter(security, prPdfValueName(&name), &method))
        return PrPdfCryptMethod_Unsupported;
    return method;
}

int64_t integerOf(const PrPdfValue& dictionary, PrStringView key, PdfSecurityResolveFn resolve,
        void* PR_NULLABLE context, int64_t fallback) {
    const PrPdfValue* found = prPdfDictionaryFind(&dictionary, key);
    PrPdfValue value = found != nullptr ? resolve(context, *found) : prPdfValueNull();
    return value.kind == PrPdfKind_Integer ? value.integer : fallback;
}

PrByteView bytesOf(const PrPdfValue& dictionary, PrStringView key, PdfSecurityResolveFn resolve, void* PR_NULLABLE context) {
    const PrPdfValue* found = prPdfDictionaryFind(&dictionary, key);
    return found != nullptr ? stringOf(resolve(context, *found)) : PrByteView{};
}

// Returns the object key of algorithm 1 for RC4 and AES-128: the file key, the object's number and generation, and for
// AES "sAlT", hashed.
uint32_t objectKey(const PdfSecurityHandler& security, PrPdfReference object, bool aes, uint8_t out[16]) {
    PrDigestMd5 md5;
    prDigestMd5Begin(&md5);
    prDigestMd5Update(&md5, PrByteView{security.key, security.keyBytes});
    uint8_t suffix[9] = {
        uint8_t(object.number), uint8_t(object.number >> 8), uint8_t(object.number >> 16),
        uint8_t(object.generation), uint8_t(object.generation >> 8), 's', 'A', 'l', 'T',
    };
    prDigestMd5Update(&md5, PrByteView{suffix, aes ? 9u : 5u});
    prDigestMd5End(&md5, out);
    return security.keyBytes + 5 < 16 ? security.keyBytes + 5 : 16;
}

void appendInteger(PrTextBuffer* out, int64_t value) {
    if (value < 0)
        prTextBufferAppendChar(out, '-');
    prTextBufferAppendU64(out, value < 0 ? 0 - uint64_t(value) : uint64_t(value), 10);
}

// Reports a failure to open: what kind it is, and why.
PrStatus fail(PrStatus status, PrPdfDiagnosticKind kind, PrStringView why, PrPdfDiagnosticKind* outKind, PrTextBuffer* detail) {
    *outKind = kind;
    prTextBufferAppend(detail, why);
    return status;
}

} // namespace

PrStatus pdfSecurityOpen(const PrPdfValue& encrypt, PrByteView id, PrStringView password, PdfSecurityResolveFn resolve,
        void* PR_NULLABLE context, PdfSecurityHandler* out, PrPdfDiagnosticKind* kind, PrTextBuffer* detail) {
    pdfSecurityReset(*out);
    *out = PdfSecurityHandler{};
    if (encrypt.kind != PrPdfKind_Dictionary)
        return fail(PrStatus_InvalidData, PrPdfDiagnosticKind_EncryptionDamaged,
            "the trailer's /Encrypt is not a dictionary, so the file cannot be decrypted", kind, detail);
    const PrPdfValue* filterEntry = prPdfDictionaryFind(&encrypt, "Filter");
    PrPdfValue filter = filterEntry != nullptr ? resolve(context, *filterEntry) : prPdfValueNull();
    if (!prPdfValueIsName(&filter, "Standard")) {
        *kind = PrPdfDiagnosticKind_EncryptionUnsupported;
        prTextBufferAppend(detail, "the file is encrypted by the security handler ");
        if (filter.kind == PrPdfKind_Name) {
            prTextBufferAppendChar(detail, '/');
            prTextBufferAppend(detail, prPdfValueName(&filter));
        } else {
            prTextBufferAppend(detail, "that /Filter does not name");
        }
        prTextBufferAppend(detail, ", which the reader does not support; it opens the standard security handler's files");
        return PrStatus_NotSupported;
    }

    Dictionary d{};
    d.version = integerOf(encrypt, "V", resolve, context, 0);
    d.revision = integerOf(encrypt, "R", resolve, context, -1);
    d.length = integerOf(encrypt, "Length", resolve, context, -1);
    d.permissions = uint32_t(integerOf(encrypt, "P", resolve, context, -1));
    d.owner = bytesOf(encrypt, "O", resolve, context);
    d.user = bytesOf(encrypt, "U", resolve, context);
    d.ownerKey = bytesOf(encrypt, "OE", resolve, context);
    d.userKey = bytesOf(encrypt, "UE", resolve, context);
    d.id = id;
    const PrPdfValue* metadataEntry = prPdfDictionaryFind(&encrypt, "EncryptMetadata");
    PrPdfValue metadata = metadataEntry != nullptr ? resolve(context, *metadataEntry) : prPdfValueNull();
    // /EncryptMetadata is read for crypt filters alone (Table 21).
    d.encryptMetadata = d.version < 4 || metadata.kind != PrPdfKind_Boolean || metadata.boolean;

    bool modern = d.version == 5;
    if ((d.version != 1 && d.version != 2 && d.version != 4 && !modern) ||
            (modern ? d.revision != 5 && d.revision != 6 : d.revision < 2 || d.revision > 4)) {
        *kind = PrPdfDiagnosticKind_EncryptionUnsupported;
        prTextBufferAppend(detail, "the file is encrypted by the standard security handler's algorithm ");
        appendInteger(detail, d.version);
        prTextBufferAppend(detail, " and revision ");
        appendInteger(detail, d.revision);
        prTextBufferAppend(detail, ", which the reader does not support");
        return PrStatus_NotSupported;
    }
    // Revisions 3 and 4 compare only the first 16 bytes of /U, and a writer may leave out the rest.
    bool shortened = d.owner.size < 32 || d.user.size < (d.revision == 2 ? 32u : 16u);
    if (modern)
        shortened = d.owner.size < 48 || d.user.size < 48 || d.ownerKey.size < 32 || d.userKey.size < 32;
    if (shortened)
        return fail(PrStatus_InvalidData, PrPdfDiagnosticKind_EncryptionDamaged,
            "the encryption dictionary's /O, /U, /OE or /UE is shorter than its revision makes it, so the file "
                "cannot be decrypted", kind, detail);

    // The crypt filters (7.6.5), of algorithm 4 and later. Algorithms 1 and 2 encrypt strings and streams alike by RC4.
    // A filter of a method that the reader does not support stands in the way only of what it applies to.
    PdfSecurityHandler& s = *out;
    PrPdfCryptMethod legacyMethod = PrPdfCryptMethod_Rc4;
    if (d.version >= 4) {
        const PrPdfValue* filtersEntry = prPdfDictionaryFind(&encrypt, "CF");
        PrPdfValue filters = filtersEntry != nullptr ? resolve(context, *filtersEntry) : prPdfValueNull();
        for (uint32_t i = 0; filters.kind == PrPdfKind_Dictionary && i < filters.count; ++i) {
            PrPdfValue each = resolve(context, filters.entries[i].value);
            const PrPdfValue* eventEntry = prPdfDictionaryFind(&each, "AuthEvent");
            PrPdfValue event = eventEntry != nullptr ? resolve(context, *eventEntry) : prPdfValueNull();
            s.filters.push(PdfCryptFilter{
                .name = filters.entries[i].key,
                .method = cryptMethod(each, resolve, context),
                .onEmbeddedFile = prPdfValueIsName(&event, "EFOpen"),
            });
        }
    }
    PrPdfCryptMethod strings = legacyMethod;
    PrPdfCryptMethod streams = legacyMethod;
    PrPdfCryptMethod files = legacyMethod;
    if (d.version >= 4) {
        strings = defaultFilter(s, encrypt, "StrF", resolve, context);
        streams = defaultFilter(s, encrypt, "StmF", resolve, context);
        files = prPdfDictionaryFind(&encrypt, "EFF") != nullptr ? defaultFilter(s, encrypt, "EFF", resolve, context) : streams;
    }

    // The file key's length: 40 bits for algorithm 1, /Length for 2 and 4, where a writer that leaves it out for 4 is
    // read by its stream filter's /Length, which some writers give in bytes, and 256 bits for 5. AES-128 takes 128. A
    // length that is not one is recovered from: the default of 40 bits and the common 128 are each tried, and the one
    // that a password opens the file with is its length.
    uint32_t lengths[2] = {32, 0};
    if (!modern) {
        int64_t bits = d.version == 1 ? 40 : d.length;
        if (bits < 0 && d.version == 4) {
            bits = 128;
            const PrPdfValue* streamName = prPdfDictionaryFind(&encrypt, "StmF");
            const PrPdfValue* filtersEntry = prPdfDictionaryFind(&encrypt, "CF");
            PrPdfValue filters = filtersEntry != nullptr ? resolve(context, *filtersEntry) : prPdfValueNull();
            if (streamName != nullptr && streamName->kind == PrPdfKind_Name) {
                const PrPdfValue* streamFilter = prPdfDictionaryFind(&filters, prPdfValueName(streamName));
                if (streamFilter != nullptr) {
                    int64_t given = integerOf(resolve(context, *streamFilter), "Length", resolve, context, 128);
                    bits = given < 40 ? given * 8 : given;
                }
            }
        }
        if (bits < 0 && prPdfDictionaryFind(&encrypt, "Length") == nullptr)
            bits = 40;
        if (streams == PrPdfCryptMethod_AesV2 || strings == PrPdfCryptMethod_AesV2)
            bits = 128;
        if (bits >= 40 && bits <= 128 && bits % 8 == 0) {
            lengths[0] = uint32_t(bits / 8);
            if (prPdfDictionaryFind(&encrypt, "Length") == nullptr && d.version == 2)
                lengths[1] = 16;
        } else {
            lengths[0] = 5;
            lengths[1] = 16;
        }
    }

    // The empty user password first, which opens most files, then the password as the user's and as the owner's, and
    // the empty owner password. A file that the empty user password opens is the owner's if the password is the
    // owner's. Revision 6 tries the password as SASLprep prepares it, and as it is if that differs.
    PrRawString candidates[2] = {prRawStringEmpty(), prRawStringEmpty()};
    uint32_t candidateCount = 0;
    if (password.data != nullptr) {
        if (modern) {
            PrStringView whole = password;
            if (d.revision == 6) {
                candidates[candidateCount] = saslPrepare(password);
                PrStringView prepared = prRawStringView(&candidates[candidateCount]);
                prRawStringReplace(&candidates[candidateCount], prStringHead(prepared, kMaxPasswordBytes));
                ++candidateCount;
            }
            if (candidateCount == 0 || prStringHead(whole, kMaxPasswordBytes) != prRawStringView(&candidates[0]))
                candidates[candidateCount++] = prRawStringCopy(prStringHead(whole, kMaxPasswordBytes));
        } else {
            candidates[candidateCount++] = legacyPassword(password);
        }
    }
    uint32_t keyBytes = 0;
    auto user = [&](PrByteView given) {
        return modern ? modernUser(d, given, s.key) : legacyUser(d, given, keyBytes, s.key);
    };
    auto owner = [&](PrByteView given) {
        return modern ? modernOwner(d, given, s.key) : legacyOwner(d, given, keyBytes, s.key);
    };
    PrPdfPassword opened = PrPdfPassword_None;
    for (uint32_t length : lengths) {
        if (length == 0 || opened != PrPdfPassword_None)
            break;
        keyBytes = length;
        if (user(PrByteView{})) {
            opened = PrPdfPassword_User;
            uint8_t key[32];
            prMemCopy(key, s.key, 32);
            for (uint32_t i = 0; i < candidateCount && opened == PrPdfPassword_User; ++i) {
                if (owner(prStringBytes(prRawStringView(&candidates[i]))))
                    opened = PrPdfPassword_Owner;
            }
            prMemCopy(s.key, key, 32);
        }
        for (uint32_t i = 0; i < candidateCount && opened == PrPdfPassword_None; ++i) {
            PrByteView given = prStringBytes(prRawStringView(&candidates[i]));
            if (user(given))
                opened = PrPdfPassword_User;
            else if (owner(given))
                opened = PrPdfPassword_Owner;
        }
        if (opened == PrPdfPassword_None && owner(PrByteView{}))
            opened = PrPdfPassword_Owner;
    }
    if (opened == PrPdfPassword_None)
        keyBytes = lengths[0];
    for (PrRawString& candidate : candidates)
        prRawStringReset(&candidate);
    // A file that encrypts only its embedded files, by a filter that asks for the password as one is opened (/AuthEvent
    // /EFOpen, 7.6.5), opens without it, and its embedded files do not decrypt.
    bool keyless = false;
    if (opened == PrPdfPassword_None && strings == PrPdfCryptMethod_None && streams == PrPdfCryptMethod_None) {
        const PrPdfValue* effEntry = prPdfDictionaryFind(&encrypt, "EFF");
        PrPdfValue eff = effEntry != nullptr ? resolve(context, *effEntry) : prPdfValueNull();
        for (const PdfCryptFilter& each : s.filters)
            keyless =
                keyless || (eff.kind == PrPdfKind_Name && each.name == prPdfValueName(&eff) && each.onEmbeddedFile);
    }
    if (opened == PrPdfPassword_None && !keyless) {
        pdfSecurityReset(s);
        *kind = PrPdfDiagnosticKind_PasswordRequired;
        if (password.data == nullptr)
            prTextBufferAppend(detail, "the file needs a password: the empty user password does not open it");
        else
            prTextBufferAppend(detail, "the password opens the file neither as its user's nor as its owner's");
        return PrStatus_NotAllowed;
    }
    s.keyBytes = keyless ? 0 : keyBytes;
    s.encryption = PrPdfEncryption{
        .security = PrPdfSecurity_Standard,
        .password = opened,
        .version = uint8_t(d.version),
        .revision = uint8_t(d.revision),
        .strings = strings,
        .streams = streams,
        .embeddedFiles = files,
        .encryptMetadata = d.encryptMetadata,
        .keyBits = uint16_t(keyBytes * 8),
        .permissions = d.permissions,
    };
    return PrStatus_Ok;
}

void pdfSecurityReset(PdfSecurityHandler& security) {
    security.filters.reset();
    prMemZero(security.key, sizeof(security.key));
}

bool pdfSecurityFilter(const PdfSecurityHandler& security, PrStringView name, PrPdfCryptMethod* out) {
    if (name == "Identity") {
        *out = PrPdfCryptMethod_None;
        return true;
    }
    for (const PdfCryptFilter& filter : security.filters) {
        if (filter.name == name) {
            *out = filter.method;
            return true;
        }
    }
    return false;
}

PrStatus pdfSecurityDecrypt(const PdfSecurityHandler& security, PrPdfCryptMethod method, PrPdfReference object,
        PrByteView data, RawArray<uint8_t>& out) {
    if (method == PrPdfCryptMethod_None || method == PrPdfCryptMethod_Unsupported) {
        out.append(data.data, uint32_t(data.size));
        return method == PrPdfCryptMethod_None ? PrStatus_Ok : PrStatus_NotSupported;
    }
    if (security.keyBytes == 0)
        return PrStatus_NotAllowed;
    uint8_t key[32];
    uint32_t keyBytes = 32;
    if (method == PrPdfCryptMethod_Rc4 || method == PrPdfCryptMethod_AesV2)
        keyBytes = objectKey(security, object, method == PrPdfCryptMethod_AesV2, key);
    else
        prMemCopy(key, security.key, 32);
    if (method == PrPdfCryptMethod_Rc4) {
        uint32_t at = out.count;
        out.resize(at + uint32_t(data.size));
        prCipherRc4(PrByteView{key, keyBytes}, data.data, out.data + at, data.size);
        return PrStatus_Ok;
    }
    // AES data is the initialization vector, then whole blocks, padded as RFC 8018, 6.1.1, pads them (7.6.3.2). A last
    // block that is cut short is completed with zeros, as qpdf completes it, and data without the vector is empty.
    if (data.size < kPrCipherAesBlockBytes)
        return data.size == 0 ? PrStatus_Ok : PrStatus_Truncated;
    PrCipherAes aes;
    prCipherAesInit(&aes, PrByteView{key, keyBytes});
    uint8_t iv[kPrCipherAesBlockBytes];
    prMemCopy(iv, data.data, kPrCipherAesBlockBytes);
    size_t body = data.size - kPrCipherAesBlockBytes;
    size_t blocks = alignUp(body, size_t(kPrCipherAesBlockBytes));
    uint32_t at = out.count;
    out.resize(at + uint32_t(blocks));
    if (body != 0)
        prMemCopy(out.data + at, data.data + kPrCipherAesBlockBytes, body);
    prMemZero(out.data + at + body, blocks - body);
    prCipherAesCbcDecrypt(&aes, iv, out.data + at, out.data + at, blocks);
    if (blocks == 0)
        return PrStatus_Truncated;
    uint8_t padding = out.data[out.count - 1];
    bool padded = padding >= 1 && padding <= kPrCipherAesBlockBytes;
    for (uint32_t i = 0; padded && i < padding; ++i)
        padded = out.data[out.count - 1 - i] == padding;
    if (padded)
        out.count -= padding;
    return padded && blocks == body ? PrStatus_Ok : PrStatus_Truncated;
}

} // namespace pr_impl
