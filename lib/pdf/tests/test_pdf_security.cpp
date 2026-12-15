// Encrypted files: each revision of the standard security handler, its passwords, its crypt filters and what it leaves
// unencrypted, made by an encryptor of the tests' own from lib/digest's hashes and lib/cipher's ciphers, which follows
// the algorithms that the writer of an encrypted file runs (ISO 32000-2, 7.6.4.4).

#include "pr/blob.h"
#include "pr/cipher_aes.h"
#include "pr/cipher_rc4.h"
#include "pr/digest_md5.h"
#include "pr/digest_sha256.h"
#include "pr/digest_sha512.h"
#include "pr/mem.h"
#include "pr/pdf.h"
#include "pr/pdf_document.h"
#include "pr/pdf_file.h"
#include "pr/pdf_writer.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "pdf/tests/pdf_builder.h"
#include "tools/harness/harness_codecs.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

using namespace harness;
using namespace pr;

constexpr uint8_t kPadding[32] = {
    0x28, 0xbf, 0x4e, 0x5e, 0x4e, 0x75, 0x8a, 0x41, 0x64, 0x00, 0x4e, 0x56, 0xff, 0xfa, 0x01, 0x08,
    0x2e, 0x2e, 0x00, 0xb6, 0xd0, 0x68, 0x3e, 0x80, 0x2f, 0x0c, 0xa9, 0xfe, 0x64, 0x53, 0x69, 0x7a,
};

// The file identifier's first string, which revisions 2 to 4 hash into the key.
constexpr PrStringView kId = "0123456789abcdef";

String hex(PrByteView bytes) {
    String out("<");
    for (size_t i = 0; i < bytes.size; ++i) {
        out.append("0123456789abcdef"[bytes.data[i] >> 4]);
        out.append("0123456789abcdef"[bytes.data[i] & 15]);
    }
    out.append(">");
    return out;
}

PrByteView bytesOf(const String& text) {
    return prStringBytes(PrStringView(text));
}

// The padded password of revisions 2 to 4.
void padded(PrStringView password, uint8_t out[32]) {
    size_t size = password.size < 32 ? password.size : 32;
    if (size != 0)
        prMemCopy(out, password.data, size);
    prMemCopy(out + size, kPadding, 32 - size);
}

// The hash of algorithm 2.B.
void hard(PrByteView password, PrByteView salt, PrByteView user, uint8_t out[32]) {
    PrDigestSha256 sha;
    prDigestSha256Begin(&sha);
    prDigestSha256Update(&sha, password);
    prDigestSha256Update(&sha, salt);
    prDigestSha256Update(&sha, user);
    uint8_t k[64];
    prDigestSha256End(&sha, k);
    size_t kBytes = 32;
    for (uint32_t round = 0;; ++round) {
        String k1;
        for (uint32_t i = 0; i < 64; ++i) {
            k1.append(prStringFromBytes(password));
            k1.append(PrStringView{reinterpret_cast<const char*>(k), kBytes});
            k1.append(prStringFromBytes(user));
        }
        Array<uint8_t> e(k1.count());
        PrCipherAes aes;
        prCipherAesInit(&aes, PrByteView{k, 16});
        uint8_t iv[16];
        prMemCopy(iv, k + 16, 16);
        prCipherAesCbcEncrypt(&aes, iv, reinterpret_cast<const uint8_t*>(k1.data()), e.data(), e.count());
        const uint8_t* bytes = e.data();
        uint32_t sum = 0;
        for (uint32_t i = 0; i < 16; ++i)
            sum += bytes[i];
        PrByteView whole = e;
        if (sum % 3 == 0) {
            prDigestSha256(whole, k);
            kBytes = 32;
        } else if (sum % 3 == 1) {
            prDigestSha384(whole, k);
            kBytes = 48;
        } else {
            prDigestSha512(whole, k);
            kBytes = 64;
        }
        if (round + 1 >= 64 && uint32_t(bytes[e.count() - 1]) + 32 <= round + 1)
            break;
    }
    prMemCopy(out, k, 32);
}

// AES-256 of 32 bytes with a zero vector and no padding, as /UE and /OE wrap the file key.
String wrap(const uint8_t hashed[32], const uint8_t key[32]) {
    PrCipherAes aes;
    prCipherAesInit(&aes, PrByteView{hashed, 32});
    uint8_t iv[16] = {};
    uint8_t out[32];
    prCipherAesCbcEncrypt(&aes, iv, key, out, 32);
    return String(PrStringView{reinterpret_cast<const char*>(out), 32});
}

// The standard security handler's encryption of a file, as a writer runs it: the encryption dictionary for a user's and
// an owner's password, and the encryption of each string and stream.
struct Encryptor {
    int32_t version = 2;
    int32_t revision = 3;
    uint32_t keyBytes = 16;
    PrPdfCryptMethod method = PrPdfCryptMethod_Rc4;    // the method of /StdCF, for algorithms 4 and 5
    bool encryptMetadata = true;
    int32_t permissions = -3904;
    String user;
    String owner;
    uint8_t key[32] = {};
    String dictionary;

    // Computes the key and the encryption dictionary.
    void begin() {
        if (version == 5)
            beginModern();
        else
            beginLegacy();
    }

    void beginLegacy() {
        // Algorithm 3: /O, the user's padded password encrypted by a key from the owner's.
        uint8_t ownerPadded[32];
        padded(owner.count() != 0 ? PrStringView(owner) : PrStringView(user), ownerPadded);
        uint8_t hash[16];
        prDigestMd5(PrByteView{ownerPadded, 32}, hash);
        if (revision >= 3) {
            for (uint32_t i = 0; i < 50; ++i)
                prDigestMd5(PrByteView{hash, 16}, hash);
        }
        uint8_t o[32];
        padded(user, o);
        prCipherRc4(PrByteView{hash, keyBytes}, o, o, 32);
        if (revision >= 3) {
            for (uint32_t i = 1; i <= 19; ++i) {
                uint8_t round[16];
                for (uint32_t k = 0; k < keyBytes; ++k)
                    round[k] = uint8_t(hash[k] ^ i);
                prCipherRc4(PrByteView{round, keyBytes}, o, o, 32);
            }
        }
        // Algorithm 2: the file key.
        uint8_t userPadded[32];
        padded(user, userPadded);
        PrDigestMd5 md5;
        prDigestMd5Begin(&md5);
        prDigestMd5Update(&md5, PrByteView{userPadded, 32});
        prDigestMd5Update(&md5, PrByteView{o, 32});
        uint8_t p[4];
        prMemWriteLeU32(p, uint32_t(permissions));
        prDigestMd5Update(&md5, PrByteView{p, 4});
        prDigestMd5Update(&md5, prStringBytes(kId));
        if (revision >= 4 && !encryptMetadata) {
            const uint8_t ff[4] = {0xff, 0xff, 0xff, 0xff};
            prDigestMd5Update(&md5, PrByteView{ff, 4});
        }
        prDigestMd5End(&md5, hash);
        if (revision >= 3) {
            for (uint32_t i = 0; i < 50; ++i)
                prDigestMd5(PrByteView{hash, keyBytes}, hash);
        }
        prMemCopy(key, hash, keyBytes);
        // Algorithms 4 and 5: /U.
        uint8_t u[32];
        if (revision == 2) {
            prCipherRc4(PrByteView{key, keyBytes}, kPadding, u, 32);
        } else {
            prDigestMd5Begin(&md5);
            prDigestMd5Update(&md5, PrByteView{kPadding, 32});
            prDigestMd5Update(&md5, prStringBytes(kId));
            prDigestMd5End(&md5, u);
            for (uint32_t i = 0; i < 20; ++i) {
                uint8_t round[16];
                for (uint32_t k = 0; k < keyBytes; ++k)
                    round[k] = uint8_t(key[k] ^ i);
                prCipherRc4(PrByteView{round, keyBytes}, u, u, 16);
            }
            for (uint32_t i = 16; i < 32; ++i)
                u[i] = uint8_t(i);
        }
        dictionary = "<< /Filter /Standard /V ";
        dictionary.append(decimal(uint64_t(version))).append(" /R ").append(decimal(uint64_t(revision)));
        dictionary.append(" /Length ").append(decimal(keyBytes * 8));
        dictionary.append(" /O ").append(hex(PrByteView{o, 32})).append(" /U ").append(hex(PrByteView{u, 32}));
        appendCommon();
    }

    void beginModern() {
        keyBytes = 32;
        for (uint32_t i = 0; i < 32; ++i)
            key[i] = uint8_t(0xa0 + i * 7);
        // Algorithms 8 and 9: /U and /UE, then /O and /OE, each a hash of the password and a salt.
        const uint8_t userSalts[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        const uint8_t ownerSalts[16] = {21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36};
        uint8_t hashed[32];
        hard(bytesOf(user), PrByteView{userSalts, 8}, PrByteView{}, hashed);
        String u(PrStringView{reinterpret_cast<const char*>(hashed), 32});
        u.append(PrStringView{reinterpret_cast<const char*>(userSalts), 16});
        hard(bytesOf(user), PrByteView{userSalts + 8, 8}, PrByteView{}, hashed);
        String ue = wrap(hashed, key);
        hard(bytesOf(owner), PrByteView{ownerSalts, 8}, bytesOf(u), hashed);
        String o(PrStringView{reinterpret_cast<const char*>(hashed), 32});
        o.append(PrStringView{reinterpret_cast<const char*>(ownerSalts), 16});
        hard(bytesOf(owner), PrByteView{ownerSalts + 8, 8}, bytesOf(u), hashed);
        String oe = wrap(hashed, key);
        // Algorithm 10: /Perms.
        uint8_t perms[16] = {0, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, uint8_t(encryptMetadata ? 'T' : 'F'), 'a', 'd', 'b'};
        prMemWriteLeU32(perms, uint32_t(permissions));
        PrCipherAes aes;
        prCipherAesInit(&aes, PrByteView{key, 32});
        prCipherAesEncryptBlock(&aes, perms, perms);
        dictionary = "<< /Filter /Standard /V 5 /R 6 /Length 256";
        dictionary.append(" /O ").append(hex(bytesOf(o))).append(" /U ").append(hex(bytesOf(u)));
        dictionary.append(" /OE ").append(hex(bytesOf(oe))).append(" /UE ").append(hex(bytesOf(ue)));
        dictionary.append(" /Perms ").append(hex(PrByteView{perms, 16}));
        appendCommon();
    }

    void appendCommon() {
        dictionary.append(" /P -").append(decimal(uint64_t(-int64_t(permissions))));
        if (version >= 4) {
            const char* names[] = {"/None", "/V2", "/AESV2", "/AESV3"};
            dictionary.append(" /CF << /StdCF << /AuthEvent /DocOpen /CFM ").append(names[method]);
            dictionary.append(" /Length ").append(decimal(keyBytes)).append(" >> >> /StmF /StdCF /StrF /StdCF");
            if (!encryptMetadata)
                dictionary.append(" /EncryptMetadata false");
        }
        dictionary.append(" >>");
    }

    PrPdfCryptMethod methodOf() const { return version >= 4 ? method : PrPdfCryptMethod_Rc4; }

    // Encrypts `plain` as a string or stream of object `number` (algorithm 1), with `iv` for AES.
    String encrypt(uint32_t number, PrStringView plain, uint8_t ivSeed = 0x40) const {
        PrPdfCryptMethod m = methodOf();
        uint8_t objectKey[32];
        uint32_t objectBytes = 32;
        if (m == PrPdfCryptMethod_AesV3) {
            prMemCopy(objectKey, key, 32);
        } else {
            PrDigestMd5 md5;
            prDigestMd5Begin(&md5);
            prDigestMd5Update(&md5, PrByteView{key, keyBytes});
            const uint8_t suffix[9] = {
                uint8_t(number), uint8_t(number >> 8), uint8_t(number >> 16), 0, 0,
                's', 'A', 'l', 'T',
            };
            prDigestMd5Update(&md5, PrByteView{suffix, m == PrPdfCryptMethod_AesV2 ? 9u : 5u});
            prDigestMd5End(&md5, objectKey);
            objectBytes = keyBytes + 5 < 16 ? keyBytes + 5 : 16;
        }
        Array<uint8_t> out;
        out.append(prStringBytes(plain));
        if (m == PrPdfCryptMethod_Rc4) {
            prCipherRc4(PrByteView{objectKey, objectBytes}, out.data(), out.data(), out.count());
            return String(prStringFromBytes(out));
        }
        uint32_t pad = 16 - uint32_t(plain.size % 16);
        for (uint32_t i = 0; i < pad; ++i)
            out.push(uint8_t(pad));
        uint8_t iv[16];
        for (uint32_t i = 0; i < 16; ++i)
            iv[i] = uint8_t(ivSeed + i);
        String result(PrStringView{reinterpret_cast<const char*>(iv), 16});
        PrCipherAes aes;
        prCipherAesInit(&aes, PrByteView{objectKey, objectBytes});
        prCipherAesCbcEncrypt(&aes, iv, out.data(), out.data(), out.count());
        result.append(prStringFromBytes(out));
        return result;
    }

    // An encrypted string of object `number`, written in hexadecimal.
    String string(uint32_t number, PrStringView plain) const {
        return hex(bytesOf(encrypt(number, plain)));
    }
};

// The trailer of an encrypted file whose encryption dictionary is object `encrypt`.
String trailer(uint32_t size, uint32_t encrypt) {
    String out("<< /Size ");
    out.append(decimal(size)).append(" /Root 1 0 R /Encrypt ").append(decimal(encrypt)).append(" 0 R /ID [");
    out.append(hex(prStringBytes(kId))).append(" ").append(hex(prStringBytes(kId))).append("] >>");
    return out;
}

// A file of a catalog with a string, an information dictionary, and a stream, encrypted by `e`, which has begun: the
// catalog is object 1, the stream 2, the encryption dictionary 3 and the information dictionary 4.
String simple(const Encryptor& e) {
    Builder b;
    String catalog("<< /Type /Catalog /Lang ");
    catalog.append(e.string(1, "en-US")).append(" >>");
    b.object(1, catalog);
    b.stream(2, "", e.encrypt(2, "BT /F1 12 Tf (Hello) Tj ET"));
    b.object(3, e.dictionary);
    String info("<< /Title ");
    info.append(e.string(4, "An encrypted file")).append(" /Nested [ ").append(e.string(4, "deep")).append(" ] >>");
    b.object(4, info);
    String t = trailer(5, 3);
    t.replace(t.count() - 2, 0, " /Info 4 0 R");
    b.end(b.table(t));
    return b.text;
}

// A file opened from text with a password, and the diagnostics of opening and reading it.
struct Opened {
    PrPdfDiagnostics* diagnostics = prPdfDiagnosticsCreate();
    PrPdfFile* file = nullptr;
    PrStatus status = PrStatus_Ok;

    explicit Opened(PrStringView text, PrStringView password = PrStringView{}) {
        const PrBlob* blob = prBlobCopy(prStringBytes(text));
        PrPdfFileOptions options = prPdfFileOptionsDefault();
        options.diagnostics = diagnostics;
        options.password = password;
        status = prPdfFileCreate(blob, harnessCompress(), &options, &file);
        prBlobRelease(blob);
    }
    ~Opened() {
        prPdfFileDestroy(file);
        prPdfDiagnosticsDestroy(diagnostics);
    }

    PrPdfValue object(uint32_t number) { return prPdfFileObject(file, PrPdfReference{number, 0}); }

    // The entry `key` of object `number`'s dictionary, as text.
    String text(uint32_t number, PrStringView key) {
        PrPdfValue value = object(number);
        const PrPdfValue* found = prPdfDictionaryFind(&value, key);
        return found != nullptr ? String(prStringFromBytes(prPdfValueString(found))) : String();
    }

    // The decoded data of stream `number`.
    String data(uint32_t number) {
        PrPdfValue value = object(number);
        PrPdfStreamData decoded{};
        CHECK(prPdfStreamDecode(file, &value, &decoded) == PrStatus_Ok);
        String bytes = decoded.data != nullptr ? String(prStringFromBytes(prBlobBytes(decoded.data))) : String();
        prBlobRelease(decoded.data);
        return bytes;
    }

    uint32_t count(PrPdfDiagnosticKind kind) const {
        uint32_t found = 0;
        for (uint32_t i = 0; i < prPdfDiagnosticCount(diagnostics); ++i)
            found += prPdfDiagnostic(diagnostics, i).kind == kind;
        return found;
    }
};

// Checks that the simple file decrypts whole.
void checkSimple(Opened& o) {
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.text(1, "Lang") == "en-US");
    CHECK(o.data(2) == "BT /F1 12 Tf (Hello) Tj ET");
    CHECK(o.text(4, "Title") == "An encrypted file");
    PrPdfValue info = o.object(4);
    const PrPdfValue* nested = prPdfDictionaryFind(&info, "Nested");
    REQUIRE(nested != nullptr);
    CHECK(String(prStringFromBytes(prPdfValueString(&nested->items[0]))) == "deep");
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("pdf security: RC4 of 40 bits, revision 2, opens with the empty user password") {
    Encryptor e{.version = 1, .revision = 2, .keyBytes = 5, .permissions = -64, .owner = "master"};
    e.begin();
    Opened o(simple(e));
    checkSimple(o);
    PrPdfEncryption encryption = prPdfFileEncryption(o.file);
    CHECK(encryption.security == PrPdfSecurity_Standard);
    CHECK(encryption.password == PrPdfPassword_User);
    CHECK(encryption.version == 1);
    CHECK(encryption.revision == 2);
    CHECK(encryption.keyBits == 40);
    CHECK(encryption.strings == PrPdfCryptMethod_Rc4);
    CHECK(encryption.streams == PrPdfCryptMethod_Rc4);
    CHECK(encryption.permissions == uint32_t(-64));
    CHECK((encryption.permissions & PrPdfPermission_Print) == 0);
    CHECK((encryption.permissions & PrPdfPermission_Assemble) != 0);
    // The encryption dictionary is not encrypted.
    PrPdfValue dictionary = o.object(3);
    CHECK(prPdfValueString(prPdfDictionaryFind(&dictionary, "O")).size == 32);
    // The owner's password opens it as the owner's.
    Opened owned(simple(e), "master");
    checkSimple(owned);
    CHECK(prPdfFileEncryption(owned.file).password == PrPdfPassword_Owner);
}

TEST_CASE("pdf security: RC4 of 128 bits, revision 3, needs its user password, or its owner's") {
    Encryptor e{.version = 2, .revision = 3, .keyBytes = 16, .user = "view", .owner = "master"};
    e.begin();
    String file = simple(e);

    Opened none(file);
    CHECK(none.status == PrStatus_NotAllowed);
    CHECK(none.file == nullptr);
    CHECK(none.count(PrPdfDiagnosticKind_PasswordRequired) == 1);

    Opened wrong(file, "guess");
    CHECK(wrong.status == PrStatus_NotAllowed);
    CHECK(wrong.count(PrPdfDiagnosticKind_PasswordRequired) == 1);

    Opened user(file, "view");
    checkSimple(user);
    CHECK(prPdfFileEncryption(user.file).password == PrPdfPassword_User);
    CHECK(prPdfFileEncryption(user.file).keyBits == 128);

    Opened owner(file, "master");
    checkSimple(owner);
    CHECK(prPdfFileEncryption(owner.file).password == PrPdfPassword_Owner);
}

TEST_CASE("pdf security: a password of revisions 2 to 4 is its PDFDocEncoding") {
    // "café" is é in PDFDocEncoding, one byte, not UTF-8's two.
    Encryptor e{.version = 2, .revision = 3, .keyBytes = 16};
    e.user = "caf\xe9";
    e.begin();
    Opened o(simple(e), "caf\xc3\xa9");
    checkSimple(o);
}

TEST_CASE("pdf security: AES-128, revision 4, with clear metadata and an object stream") {
    Encryptor e{
        .version = 4,
        .revision = 4,
        .keyBytes = 16,
        .method = PrPdfCryptMethod_AesV2,
        .encryptMetadata = false,
        .user = "",
        .owner = "owner",
    };
    e.begin();
    Builder b;
    b.object(1, "<< /Type /Catalog /Metadata 2 0 R /Pages 6 0 R >>");
    b.stream(2, "/Type /Metadata /Subtype /XML", "<x:xmpmeta/>");
    b.stream(3, "", e.encrypt(3, "q 1 0 0 1 0 0 cm Q"));
    b.object(4, e.dictionary);
    // Objects 5 and 6 are in object stream 7, which is encrypted whole, so that their strings are not encrypted again.
    String objects("5 0 6 20 ");
    uint32_t first = uint32_t(objects.count());
    objects.append("(in a stream)       << /Type /Pages /Kids [] /Count 0 >>");
    String dictionary("/Type /ObjStm /N 2 /First ");
    dictionary.append(decimal(first));
    b.stream(7, dictionary, e.encrypt(7, objects));
    String table = trailer(8, 4);
    // Objects 5 and 6 are found by the object stream that a rebuild reads, so the table needs not list them.
    b.end(b.table(table));
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.data(3) == "q 1 0 0 1 0 0 cm Q");
    // The metadata is not encrypted.
    CHECK(o.data(2) == "<x:xmpmeta/>");
    PrPdfEncryption encryption = prPdfFileEncryption(o.file);
    CHECK(encryption.strings == PrPdfCryptMethod_AesV2);
    CHECK(!encryption.encryptMetadata);
    CHECK(encryption.keyBits == 128);
}

TEST_CASE("pdf security: an object stream's objects decrypt with their stream, through a cross-reference stream") {
    Encryptor e{.version = 4, .revision = 4, .keyBytes = 16, .method = PrPdfCryptMethod_AesV2};
    e.begin();
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    String objects("2 0 3 37 ");
    uint32_t first = uint32_t(objects.count());
    objects.append("<< /Type /Pages /Kids [] /Count 0 >>\n(plain in the stream)");
    String dictionary("/Type /ObjStm /N 2 /First ");
    dictionary.append(decimal(first));
    b.stream(4, dictionary, e.encrypt(4, objects));
    b.object(5, e.dictionary);
    uint64_t xref = b.at();
    // The rows of objects 0 to 6, with widths 1, 4 and 2.
    struct Row {
        uint8_t type;
        uint32_t field1;
        uint16_t field2;
    };
    const Row rows[] = {
        {0, 0, 0xffff}, {1, uint32_t(b.offsets[1]), 0}, {2, 4, 0}, {2, 4, 1}, {1, uint32_t(b.offsets[4]), 0},
        {1, uint32_t(b.offsets[5]), 0}, {1, uint32_t(xref), 0},
    };
    String data;
    for (const Row& row : rows) {
        const char bytes[] = {
            char(row.type), char(row.field1 >> 24), char(row.field1 >> 16), char(row.field1 >> 8),
            char(row.field1), char(row.field2 >> 8), char(row.field2),
        };
        data.append(PrStringView{bytes, sizeof(bytes)});
    }
    // The cross-reference stream is not encrypted, and holds the identifier in the clear.
    String xrefDictionary("/Type /XRef /Size 7 /W [1 4 2] /Root 1 0 R /Encrypt 5 0 R /ID [");
    xrefDictionary.append(hex(prStringBytes(kId))).append(" ").append(hex(prStringBytes(kId))).append("]");
    b.stream(6, xrefDictionary, data);
    b.end(xref);
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(prPdfDiagnosticCount(o.diagnostics) == 0);
    PrPdfValue three = o.object(3);
    CHECK(String(prStringFromBytes(prPdfValueString(&three))) == "plain in the stream");
    PrPdfValue pages = o.object(2);
    CHECK(prPdfValueIsName(prPdfDictionaryFind(&pages, "Type"), "Pages"));
}

TEST_CASE("pdf security: AES-256, revision 6, opens with either password, prepared by SASLprep") {
    // The user's password is SASLprep's preparation of "SªSL­prep": the feminine ordinal becomes a, and the soft hyphen
    // nothing.
    Encryptor e{.version = 5, .revision = 6, .method = PrPdfCryptMethod_AesV3, .user = "SaSLprep", .owner = "owner"};
    e.begin();
    String file = simple(e);
    Opened none(file);
    CHECK(none.status == PrStatus_NotAllowed);
    Opened user(file, "S\xc2\xaaSL\xc2\xadprep");
    checkSimple(user);
    PrPdfEncryption encryption = prPdfFileEncryption(user.file);
    CHECK(encryption.password == PrPdfPassword_User);
    CHECK(encryption.version == 5);
    CHECK(encryption.revision == 6);
    CHECK(encryption.keyBits == 256);
    CHECK(encryption.streams == PrPdfCryptMethod_AesV3);
    Opened owner(file, "owner");
    checkSimple(owner);
    CHECK(prPdfFileEncryption(owner.file).password == PrPdfPassword_Owner);
    Opened wrong(file, "Owner");
    CHECK(wrong.status == PrStatus_NotAllowed);
}

TEST_CASE("pdf security: AES-256 with an empty user password opens without one") {
    Encryptor e{.version = 5, .revision = 6, .method = PrPdfCryptMethod_AesV3, .owner = "secret"};
    e.begin();
    Opened o(simple(e));
    checkSimple(o);
    CHECK(prPdfFileEncryption(o.file).password == PrPdfPassword_User);
}

TEST_CASE("pdf security: a signature's contents, and a stream's Identity crypt filter, are not decrypted") {
    Encryptor e{.version = 4, .revision = 4, .keyBytes = 16, .method = PrPdfCryptMethod_AesV2};
    e.begin();
    Builder b;
    String signature("<< /Type /Sig /ByteRange [0 1 2 3] /Contents <3082> /Name ");
    signature.append(e.string(1, "Signer")).append(" >>");
    b.object(1, signature);
    b.stream(2, "/Filter /Crypt /DecodeParms << /Name /Identity >>", "clear");
    b.stream(3, "/Filter [/Crypt] /DecodeParms [<< /Name /StdCF >>]", e.encrypt(3, "named"));
    b.object(4, e.dictionary);
    b.end(b.table(trailer(5, 4)));
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    PrPdfValue sig = o.object(1);
    PrByteView contents = prPdfValueString(prPdfDictionaryFind(&sig, "Contents"));
    REQUIRE(contents.size == 2);
    CHECK(contents.data[0] == 0x30);
    CHECK(o.text(1, "Name") == "Signer");
    CHECK(o.data(2) == "clear");
    CHECK(o.data(3) == "named");
}

TEST_CASE("pdf security: damaged AES data keeps what decrypts, and says so") {
    Encryptor e{.version = 4, .revision = 4, .keyBytes = 16, .method = PrPdfCryptMethod_AesV2};
    e.begin();
    Builder b;
    String whole = e.encrypt(1, "sixteen bytes!!!more");
    // A block and a half of ciphertext after the vector: the whole block decrypts, and the half is completed with
    // zeros, which decrypt to what they do.
    String cut(prStringHead(whole, 16 + 24));
    String catalog("<< /Type /Catalog /Lang ");
    catalog.append(hex(bytesOf(cut))).append(" >>");
    b.object(1, catalog);
    b.object(2, e.dictionary);
    b.end(b.table(trailer(3, 2)));
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    String lang = o.text(1, "Lang");
    CHECK(lang.count() == 32);
    CHECK(prStringHead(lang, 16) == "sixteen bytes!!!");
    CHECK(o.count(PrPdfDiagnosticKind_DecryptDamaged) == 1);
}

TEST_CASE("pdf security: a damaged encrypted file is rebuilt, and decrypts with an update's objects") {
    Encryptor e{.version = 2, .revision = 3, .keyBytes = 16};
    e.begin();
    String file = simple(e);
    // An update replaces the information dictionary.
    Builder b;
    b.text = file;
    b.offsets.resize(5);
    prMemZero(b.offsets.data(), sizeof(uint64_t) * 5);
    String info("<< /Title ");
    info.append(e.string(4, "Updated")).append(" >>");
    b.object(4, info);
    size_t previous = prStringFindLast(PrStringView(file), "startxref");
    String update = trailer(5, 3);
    update.replace(update.count() - 2, 0, " /Info 4 0 R /Prev ");
    String prev;
    PrStringView rest = prStringFrom(PrStringView(file), previous + 10);
    for (size_t i = 0; i < rest.size && rest.data[i] >= '0' && rest.data[i] <= '9'; ++i)
        prev.append(rest.data[i]);
    update.replace(update.count() - 2, 0, prev);
    b.end(b.table(update, 4));
    Opened updated(b.text);
    REQUIRE(updated.status == PrStatus_Ok);
    CHECK(updated.text(4, "Title") == "Updated");
    CHECK(updated.text(1, "Lang") == "en-US");

    // The same file without its cross-reference data.
    String damaged = b.text;
    damaged.replace(uint32_t(prStringFind(PrStringView(damaged), "xref")), 4, "xxxx");
    Opened rebuilt(damaged);
    REQUIRE(rebuilt.status == PrStatus_Ok);
    CHECK(rebuilt.count(PrPdfDiagnosticKind_XrefRebuilt) == 1);
    CHECK(rebuilt.text(4, "Title") == "Updated");
    CHECK(rebuilt.data(2) == "BT /F1 12 Tf (Hello) Tj ET");
}

TEST_CASE("pdf security: what the reader does not decrypt is not supported, and a damaged dictionary is invalid") {
    Builder pubsec;
    pubsec.object(1, "<< /Type /Catalog >>");
    pubsec.object(2, "<< /Filter /Adobe.PubSec /SubFilter /adbe.pkcs7.s5 /V 4 /R 4 >>");
    pubsec.end(pubsec.table(trailer(3, 2)));
    Opened unsupported(pubsec.text);
    CHECK(unsupported.status == PrStatus_NotSupported);
    CHECK(unsupported.file == nullptr);
    REQUIRE(unsupported.count(PrPdfDiagnosticKind_EncryptionUnsupported) == 1);
    PrPdfDiagnostic diagnostic = prPdfDiagnostic(unsupported.diagnostics, 0);
    CHECK(prStringFind(diagnostic.detail, "/Adobe.PubSec") != diagnostic.detail.size);

    Builder algorithm;
    algorithm.object(1, "<< /Type /Catalog >>");
    algorithm.object(2, "<< /Filter /Standard /V 3 /R 3 /O <00> /U <00> /P -4 >>");
    algorithm.end(algorithm.table(trailer(3, 2)));
    Opened three(algorithm.text);
    CHECK(three.status == PrStatus_NotSupported);

    Builder shortened;
    shortened.object(1, "<< /Type /Catalog >>");
    shortened.object(2, "<< /Filter /Standard /V 2 /R 3 /Length 128 /O <0011> /U <0011> /P -4 >>");
    shortened.end(shortened.table(trailer(3, 2)));
    Opened damaged(shortened.text);
    CHECK(damaged.status == PrStatus_InvalidData);
    CHECK(damaged.count(PrPdfDiagnosticKind_EncryptionDamaged) == 1);
}

TEST_CASE("pdf security: a file that encrypts only its embedded files by /EFOpen opens without the password") {
    Encryptor e{.version = 5, .revision = 6, .method = PrPdfCryptMethod_AesV3, .user = "attachment", .owner = "owner"};
    e.begin();
    // The handler's crypt filter is for embedded files alone, and asks for the password as one is opened.
    String dictionary = e.dictionary;
    size_t cf = prStringFind(PrStringView(dictionary), " /CF");
    dictionary = prStringHead(dictionary, cf);
    dictionary.append(" /CF << /StdCF << /AuthEvent /EFOpen /CFM /AESV3 /Length 32 >> >> /StmF /Identity /StrF "
        "/Identity /EFF /StdCF >>");
    Builder b;
    b.object(1, "<< /Type /Catalog /Lang (en) >>");
    b.stream(2, "/Type /EmbeddedFile", e.encrypt(2, "attached"));
    b.object(3, dictionary);
    b.end(b.table(trailer(4, 3)));
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    CHECK(o.text(1, "Lang") == "en");
    CHECK(prPdfFileEncryption(o.file).password == PrPdfPassword_None);
    CHECK(o.data(2).count() == 0);
    CHECK(o.count(PrPdfDiagnosticKind_PasswordRequired) == 1);
    Opened opened(b.text, "attachment");
    REQUIRE(opened.status == PrStatus_Ok);
    CHECK(opened.data(2) == "attached");
}

TEST_CASE("pdf security: a document written from an encrypted file is not encrypted") {
    Encryptor e{.version = 4, .revision = 4, .keyBytes = 16, .method = PrPdfCryptMethod_AesV2};
    e.begin();
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.object(2, "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    // The page's thumbnail is a stream without filters, and its contents one with a crypt filter alone.
    String page("<< /Type /Page /Parent 2 0 R /Contents 4 0 R /Thumb 6 0 R /PieceInfo << /Note ");
    page.append(e.string(3, "kept")).append(" >> >>");
    b.object(3, page);
    b.stream(4, "/Filter [/Crypt] /DecodeParms [<< /Name /StdCF >>]", e.encrypt(4, "0 0 m 1 1 l S"));
    b.object(5, e.dictionary);
    b.stream(6, "/Width 1 /Height 1 /ColorSpace /DeviceGray /BitsPerComponent 8", e.encrypt(6, "\x80"));
    b.end(b.table(trailer(7, 5)));
    Opened o(b.text);
    REQUIRE(o.status == PrStatus_Ok);
    PrPdfDocument* document = nullptr;
    REQUIRE(prPdfDocumentCreate(o.file, nullptr, &document) == PrStatus_Ok);
    String written;
    PrPdfWriter* writer = prPdfWriterCreate([](void* context, PrByteView bytes) {
        static_cast<String*>(context)->append(prStringFromBytes(bytes));
    }, &written, nullptr);
    uint32_t index = 0;
    prPdfDocumentWritePages(document, &index, 1, writer);
    prPdfWriterDestroy(writer);
    prPdfDocumentDestroy(document);

    Opened again(written);
    REQUIRE(again.status == PrStatus_Ok);
    CHECK(prPdfFileEncryption(again.file).security == PrPdfSecurity_None);
    PrPdfValue trailerValue = prPdfFileTrailer(again.file);
    CHECK(prPdfDictionaryFind(&trailerValue, "Encrypt") == nullptr);
    PrPdfDocument* reread = nullptr;
    REQUIRE(prPdfDocumentCreate(again.file, nullptr, &reread) == PrStatus_Ok);
    PrPdfPage shown = prPdfDocumentPage(reread, 0);
    PrPdfValue pageValue = shown.dictionary;
    PrPdfValue pieces = prPdfFileResolve(again.file, prPdfDictionaryFind(&pageValue, "PieceInfo"));
    CHECK(String(prStringFromBytes(prPdfValueString(prPdfDictionaryFind(&pieces, "Note")))) == "kept");
    PrPdfValue contents = prPdfFileResolve(again.file, prPdfDictionaryFind(&pageValue, "Contents"));
    // The crypt filter that the file applied is not written.
    CHECK(prPdfDictionaryFind(&contents, "Filter") == nullptr);
    PrPdfStreamData data{};
    CHECK(prPdfStreamDecode(again.file, &contents, &data) == PrStatus_Ok);
    CHECK(String(prStringFromBytes(prBlobBytes(data.data))) == "0 0 m 1 1 l S");
    prBlobRelease(data.data);
    PrPdfValue thumb = prPdfFileResolve(again.file, prPdfDictionaryFind(&pageValue, "Thumb"));
    REQUIRE(thumb.kind == PrPdfKind_Stream);
    CHECK(prPdfDictionaryFind(&thumb, "Filter") == nullptr);
    CHECK(prPdfStreamDecode(again.file, &thumb, &data) == PrStatus_Ok);
    CHECK(String(prStringFromBytes(prBlobBytes(data.data))) == "\x80");
    prBlobRelease(data.data);
    prPdfDocumentDestroy(reread);
}
