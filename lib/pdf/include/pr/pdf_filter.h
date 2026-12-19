// PDF's standard filters (ISO 32000-2, 7.4): their names, their parameters, and the decoding of the filters that are
// not an image codec's. The data of an image codec's filter passes to that codec undecoded.

#pragma once

#include "pr/base.h"
#include "pr/blob.h"
#include "pr/byte_view.h"
#include "pr/compress.h"
#include "pr/pdf.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The standard filters (ISO 32000-2, Table 6), and None for a name that is not one.
enum {
    PrPdfFilter_None,
    PrPdfFilter_AsciiHex,   // ASCIIHexDecode
    PrPdfFilter_Ascii85,    // ASCII85Decode
    PrPdfFilter_Lzw,        // LZWDecode
    PrPdfFilter_Flate,      // FlateDecode
    PrPdfFilter_RunLength,  // RunLengthDecode
    PrPdfFilter_CcittFax,   // CCITTFaxDecode
    PrPdfFilter_Jbig2,      // JBIG2Decode
    PrPdfFilter_Dct,        // DCTDecode
    PrPdfFilter_Jpx,        // JPXDecode
    PrPdfFilter_Crypt,      // Crypt
    PrPdfFilter_Count,
};
typedef uint8_t PrPdfFilter;

// Returns the filter that `name` names, or PrPdfFilter_None. The abbreviations of an inline image's filters (ISO
// 32000-2, Table 92) name them too, since writers use them in streams as well.
PrPdfFilter prPdfFilterFromName(PrStringView name);

// Returns the name of `filter`, or the null view for PrPdfFilter_None.
PrStringView prPdfFilterName(PrPdfFilter filter);

// Returns true if `filter` is an image codec's: CCITTFax, JBIG2, DCT or JPX. The data of such a filter passes to its
// codec undecoded.
bool prPdfFilterIsImageCodec(PrPdfFilter filter);

// The parameters of the LZW and Flate filters (ISO 32000-2, Table 8 and Table 10). The predictor is 1 for none, 2 for
// TIFF's Predictor 2, and 10 to 15 for PNG's filters, of which each row names its own.
typedef struct PrPdfFilterParameters {
    uint32_t predictor;
    uint32_t colors;            // the samples of a pixel
    uint32_t bitsPerComponent;  // 1, 2, 4, 8 or 16
    uint32_t columns;           // the pixels of a row
    bool earlyChange;           // LZW: the code length grows one code early
} PrPdfFilterParameters;

// No predictor, one color of eight bits, one column, and an early change.
PrPdfFilterParameters prPdfFilterParametersDefault(void);

// Returns the parameters that a decode parameters dictionary gives, with the default of each entry that it lacks or
// gives as anything other than an integer. A null value or one that is not a dictionary gives the defaults.
PrPdfFilterParameters prPdfFilterParametersFromValue(const PrPdfValue* PR_NULLABLE parameters);

// Decodes `input` through `filter` with `parameters`, or the defaults if they are null, and sets `*out` to a blob of
// the bytes, which the caller releases. Flate decodes through `compress`, which must decode zlib. The decoded bytes are
// held to `limit`.
//
// Returns Truncated if the data is damaged or ends early: `*out` then holds what decoded before the damage. Returns
// InvalidData for parameters that the filter does not define, Limit if the decoded bytes would pass `limit`, and
// NotSupported for an image codec's filter, Crypt or None. On those failures `*out` is null.
PrStatus prPdfFilterDecode(PrPdfFilter filter, const PrPdfFilterParameters* PR_NULLABLE parameters, PrByteView input,
    const PrCompressCodecSet* compress, uint64_t limit, const PrBlob* PR_NULLABLE* PR_NONNULL out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
