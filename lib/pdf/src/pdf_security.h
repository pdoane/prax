// The standard security handler (ISO 32000-2, 7.6.4): opening an encrypted file's encryption dictionary with a
// password, and decrypting its strings and streams (7.6.2, 7.6.3 and 7.6.5). The file layer decides what is encrypted
// and with which crypt filter; this computes the keys and runs the ciphers.

#pragma once

#include "pr/base.h"
#include "pr/pdf.h"
#include "pr/pdf_file.h"
#include "pr/raw_array.h"
#include "pr/status.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A crypt filter that /CF defines, by its name.
struct PdfCryptFilter {
    PrStringView name;
    PrPdfCryptMethod method;
    bool onEmbeddedFile;            // /AuthEvent /EFOpen: the password is asked for as an embedded file is opened
};

// An open security handler: how the file is encrypted, its file encryption key, and its crypt filters.
struct PdfSecurityHandler {
    PrPdfEncryption encryption;
    uint8_t key[32];
    uint32_t keyBytes;              // zero for a file opened without its key, whose embedded files alone are encrypted
    RawArray<PdfCryptFilter> filters;
};

// Resolves a value of the encryption dictionary that may be a reference.
typedef PrPdfValue (*PdfSecurityResolveFn)(void* PR_NULLABLE context, const PrPdfValue& value);

// Opens the encryption dictionary `encrypt` of a file whose identifier's first string is `id`, with `password`, as
// prPdfFileCreate describes. Returns Ok and fills `*out`, or else returns NotSupported for a handler or an algorithm
// that is not supported, InvalidData for a dictionary that lacks what its algorithm needs, and NotAllowed if no
// password opens it, and sets `*kind` and appends to `detail` what the diagnostic says.
PrStatus pdfSecurityOpen(const PrPdfValue& encrypt, PrByteView id, PrStringView password, PdfSecurityResolveFn resolve,
    void* PR_NULLABLE context, PdfSecurityHandler* out, PrPdfDiagnosticKind* kind, PrTextBuffer* detail);

// Frees what the handler holds.
void pdfSecurityReset(PdfSecurityHandler& security);

// Returns in `*out` the method of the crypt filter named `name`: Identity's, which is none, or one that /CF defines.
// Returns false for a name that names neither.
bool pdfSecurityFilter(const PdfSecurityHandler& security, PrStringView name, PrPdfCryptMethod* out);

// Appends to `out` the decryption of `data`, a string or a stream's data of `object`, by `method` (7.6.3.2). Returns
// Truncated if the data is not whole blocks of AES, or its padding is wrong, with what decrypted; NotSupported, with
// the data as it is, for an unsupported method; and NotAllowed, appending nothing, if the file was opened without its
// key.
PrStatus pdfSecurityDecrypt(const PdfSecurityHandler& security, PrPdfCryptMethod method, PrPdfReference object,
    PrByteView data, RawArray<uint8_t>& out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
