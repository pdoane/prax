// PDF files read from their bytes (ISO 32000-2, 7.5): the cross-reference data of every update, the indirect objects,
// resolved as they are asked for, and the decoded data of streams.
//
// Opening a file reads its cross-reference tables and streams, hybrid files among them, and follows each /Prev to the
// updates before it. Where updates define an object more than once, the newest definition wins. Opening reads no object
// that it does not need, so its cost does not grow with the number of objects. An indirect object is parsed when it is
// first resolved, from its offset or from the object stream that holds it, and stays until the file is destroyed. The
// decoded data of object streams is kept for those read most recently, and decoded again as it is needed. A linearized
// file is read as any other.
//
// Every object that the cross-reference data lists is read, even if its number is at or past the trailer's /Size. ISO
// 32000-2, Table 15, makes /Size one more than the highest object number and an object whose number exceeds it missing,
// but files that understate /Size are common, and their readers read those objects.
//
// An encrypted file is decrypted as it is read, by the standard security handler (ISO 32000-2, 7.6.4), and the values
// that it gives are its plaintext: every string and the data of every stream, by the crypt filter that applies to it
// (7.6.5), except what is never encrypted (7.6.2): the encryption dictionary, cross-reference streams, the /Contents of
// signature dictionaries, and metadata streams if /EncryptMetadata is false. A stream's dictionary still names a crypt
// filter that it has, which decoding passes over, since the file applied it. An object of an object stream is decrypted
// with its object stream. What the encryption dictionary permits (/P) is reported, and not enforced.
//
// A damaged file is recovered, never refused for its damage alone. If the cross-reference data is missing or does not
// parse, or an entry's offset holds another object, the file is scanned for objects and trailers, and what the scan
// finds replaces the cross-reference data. The newest trailer that has /Root becomes the file's trailer. Data that is
// missing, or has no /Root, is scanned as the file opens. An entry's offset is checked as its object resolves, and an
// entry that holds another object is scanned for then, by the resolution that found it, which then resolves from the
// data that the scan made. Each recovery adds a diagnostic to the list that the options name.
//
// What an object resolves to does not depend on what resolved before it. The file's revision (prPdfFileRevision) names
// the state of its cross-reference data and trailer: within a revision, an object resolves to the one value that any
// order of resolution gives. A scan made after the file opens starts a new revision, the only one that can follow the
// first, whose data and trailer are those that opening would have made had it checked every entry; every value parses
// again from it as it next resolves, and the values of the revision before stay valid until the file is destroyed. So
// once the revision no longer changes, the file's values are those of a reading that checks every entry as it opens.
//
// A file may be used from any number of threads at once. Resolution takes a lock, which also guards the diagnostics.

#pragma once

#include "pr/base.h"
#include "pr/blob.h"
#include "pr/compress.h"
#include "pr/pdf.h"
#include "pr/pdf_filter.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A PDF file open for reading.
typedef struct PrPdfFile PrPdfFile;

// The security handlers that a file may be encrypted by (ISO 32000-2, 7.6.1).
enum {
    PrPdfSecurity_None,             // the file is not encrypted
    PrPdfSecurity_Standard,         // the standard security handler, which a password opens (7.6.4)
};
typedef uint8_t PrPdfSecurity;

// How a crypt filter encrypts (ISO 32000-2, 7.6.3 and Table 25).
enum {
    PrPdfCryptMethod_None,          // not at all, as the Identity filter
    PrPdfCryptMethod_Rc4,           // RC4, with a key of each object (/V2)
    PrPdfCryptMethod_AesV2,         // AES-128 in CBC mode, with a key of each object
    PrPdfCryptMethod_AesV3,         // AES-256 in CBC mode, with the file's key
    PrPdfCryptMethod_Unsupported,   // a method that the reader does not decrypt, or a filter that is not defined
};
typedef uint8_t PrPdfCryptMethod;

// The password that opened an encrypted file.
enum {
    PrPdfPassword_None,             // none: the file is not encrypted, or encrypts only its embedded files (/EFOpen)
    PrPdfPassword_User,             // the user's password, which may be empty
    PrPdfPassword_Owner,            // the owner's password
};
typedef uint8_t PrPdfPassword;

// What the document permits a user to do (ISO 32000-2, Table 22): bits of the encryption dictionary's /P. A reader that
// the owner's password did not open is meant to honor them.
enum {
    PrPdfPermission_Print = 1u << 2,
    PrPdfPermission_Modify = 1u << 3,
    PrPdfPermission_Copy = 1u << 4,             // copy or extract text and graphics
    PrPdfPermission_Annotate = 1u << 5,         // add or modify annotations, and fill in form fields
    PrPdfPermission_FillForms = 1u << 8,
    PrPdfPermission_Accessibility = 1u << 9,    // deprecated in PDF 2.0, which always permits it
    PrPdfPermission_Assemble = 1u << 10,        // insert, rotate or delete pages, and create bookmarks or thumbnails
    PrPdfPermission_PrintFaithfully = 1u << 11, // print at the highest quality, as opposed to a degraded image
};
typedef uint32_t PrPdfPermissions;

// How a file is encrypted, and what opened it.
typedef struct PrPdfEncryption {
    PrPdfSecurity security;
    PrPdfPassword password;
    uint8_t version;                // the encryption dictionary's /V, the algorithm
    uint8_t revision;               // its /R, the standard security handler's revision
    PrPdfCryptMethod strings;       // the crypt filters of strings, of streams and of embedded files
    PrPdfCryptMethod streams;
    PrPdfCryptMethod embeddedFiles;
    bool encryptMetadata;           // whether metadata streams are encrypted
    uint16_t keyBits;               // the length of the file encryption key, in bits
    PrPdfPermissions permissions;   // the bits of /P
} PrPdfEncryption;

// How a file is read.
typedef struct PrPdfFileOptions {
    // The list that the file adds its diagnostics to, or null for none. It must outlive the file, and must not be read
    // while a thread resolves the file's objects or decodes its streams.
    PrPdfDiagnostics* PR_NULLABLE diagnostics;

    // The most bytes that one stream decodes to, the file's own object streams and cross-reference streams included.
    uint64_t decodeLimit;

    // The password that opens an encrypted file, as UTF-8, or the null view for none: its user's or its owner's. The
    // empty user password is tried first, and then this as the user's and as the owner's, and then the empty owner
    // password; a file that the empty user password opens is still the owner's if this is the owner's password.
    // Revisions 2 to 4 take the password in PDFDocEncoding, or as UTF-8 if PDFDocEncoding does not hold it, at most 32
    // bytes. Revisions 5 and 6 take UTF-8, at most 127 bytes, which revision 6 prepares by SASLprep's mapping and
    // normalization to NFKC (RFC 4013), and tries as it is if that changes it.
    PrStringView password;
} PrPdfFileOptions;

// No diagnostics, streams of up to 1 GiB, and no password.
PrPdfFileOptions prPdfFileOptionsDefault(void);

// Creates the file whose bytes are `bytes`, which the file retains, reading its cross-reference data. Its Flate streams
// decode through `compress`, which must decode zlib and outlive the file. A null `options` means the defaults.
//
// Returns InvalidData for bytes in which neither a header nor an object is found. For an encrypted file, returns
// NotAllowed if no password opens it, NotSupported for a security handler or an algorithm that the reader does not
// decrypt, as a public-key handler's, and InvalidData for an encryption dictionary that lacks what its algorithm needs,
// each with a diagnostic that says why. `*out` is the file if the status is Ok, and null otherwise.
PrStatus prPdfFileCreate(const PrBlob* bytes, const PrCompressCodecSet* compress, const PrPdfFileOptions* PR_NULLABLE options,
    PrPdfFile* PR_NULLABLE* PR_NONNULL out);

// Frees the file and every value that it resolved.
void prPdfFileDestroy(PrPdfFile* PR_NULLABLE file);

// The version that the file's header gives, or 2.0 for a file without one. A catalog's /Version may give a later one.
PrPdfVersion prPdfFileVersion(const PrPdfFile* file);

// How the file is encrypted, which is security None for a file that is not.
PrPdfEncryption prPdfFileEncryption(const PrPdfFile* file);

// The number of bytes of the file from its header on, which its offsets count from.
uint64_t prPdfFileSize(const PrPdfFile* file);

// The file's revision: zero as it opens, and one once a resolution found the cross-reference data wrong and the data
// was rebuilt.
uint64_t prPdfFileRevision(const PrPdfFile* file);

// The file's trailer: the newest section's trailer, which holds every entry of the trailers before it (ISO 32000-2,
// 7.5.6), without the keys that describe a section rather than the file (/Prev, /XRefStm, and a cross-reference
// stream's own entries), of the file's current revision. The value stays valid until the file is destroyed.
PrPdfValue prPdfFileTrailer(const PrPdfFile* file);

// Returns the value of the object that `reference` names, parsing it if this is the first time. A reference to an
// object that the file does not define, or defines with another generation, is null (ISO 32000-2, 7.3.10). What the
// value points to is valid until the file is destroyed.
PrPdfValue prPdfFileObject(PrPdfFile* file, PrPdfReference reference);

// Returns `value`, or if it is a reference, the value of the object that it names, following any chain of references. A
// chain that loops resolves to null.
PrPdfValue prPdfFileResolve(PrPdfFile* file, const PrPdfValue* value);

// Writes up to `capacity` references to `out` to the objects that the file defines, in increasing order of number, and
// returns their number.
uint32_t prPdfFileObjects(const PrPdfFile* file, PrPdfReference* PR_NULLABLE out, uint32_t capacity);

// Where an object is (ISO 32000-2, 7.5.4 and 7.5.8.3).
enum {
    PrPdfObjectPlace_None,          // the file does not define the object, or its entry is free
    PrPdfObjectPlace_Direct,        // at a byte offset
    PrPdfObjectPlace_Compressed,    // in an object stream
};
typedef uint8_t PrPdfObjectPlace;

// The entry of one object in the file's cross-reference data, rebuilt if the file was recovered.
typedef struct PrPdfObjectLocation {
    PrPdfObjectPlace place;
    uint32_t generation;
    uint64_t offset;            // Direct: where `number generation obj` starts
    uint32_t container;         // Compressed: the object stream
    uint32_t index;             // Compressed: the object's index in the object stream
} PrPdfObjectLocation;

// Returns the location of object `number`.
PrPdfObjectLocation prPdfFileObjectLocation(const PrPdfFile* file, uint32_t number);

// The data of a stream, decoded as far as the reader decodes it.
typedef struct PrPdfStreamData {
    const PrBlob* PR_NULLABLE data;

    // The first filter that was not applied, which is an image codec's, and its decode parameters with every reference
    // resolved; or None and null if the data is decoded whole.
    PrPdfFilter filter;
    PrPdfValue parameters;
} PrPdfStreamData;

// Decodes the data of `stream`, a stream of the file, through its filters (ISO 32000-2, 7.4), up to the first that is
// an image codec's, and writes the result to `*out`. The caller releases its data. A stream without filters gives a
// blob that shares the file's bytes. `stream` may be one that the caller makes of data outside the file's bytes, as of
// an inline image's dictionary and data, whose data is then copied.
//
// Returns Truncated if the data does not decode whole, with what decoded before the damage, and adds a diagnostic.
// Returns NotSupported, with a diagnostic, for a filter that the reader does not decode, for an image codec's filter
// that another filter follows, and for data in an external file. Returns Limit past the decode limit, and WrongType if
// `stream` is not a stream. On those failures the data is null.
PrStatus prPdfStreamDecode(PrPdfFile* file, const PrPdfValue* stream, PrPdfStreamData* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
