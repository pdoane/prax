// PDF's standard filters: their names, their parameters, and their decoding.

#include "pr/pdf_filter.h"

#include "pr/assert.h"
#include "pr/count_of.h"

#include "pdf/src/pdf_decode.h"

namespace pr_impl {

namespace {

// The filters' names, by filter.
constexpr PrStringView kFilterNames[] = {
    {nullptr, 0}, "ASCIIHexDecode", "ASCII85Decode", "LZWDecode", "FlateDecode", "RunLengthDecode", "CCITTFaxDecode",
    "JBIG2Decode", "DCTDecode", "JPXDecode", "Crypt",
};
static_assert(countOf(kFilterNames) == PrPdfFilter_Count);

// The abbreviations of the filters' names that an inline image may use.
struct FilterAbbreviation {
    PrStringView name;
    PrPdfFilter filter;
};
constexpr FilterAbbreviation kFilterAbbreviations[] = {
    {"AHx", PrPdfFilter_AsciiHex}, {"A85", PrPdfFilter_Ascii85}, {"LZW", PrPdfFilter_Lzw}, {"Fl", PrPdfFilter_Flate},
    {"RL", PrPdfFilter_RunLength}, {"CCF", PrPdfFilter_CcittFax}, {"DCT", PrPdfFilter_Dct},
};

// Returns the integer value of `key` in `dictionary`, or `fallback` if it has none.
int64_t integerOf(const PrPdfValue* dictionary, PrStringView key, int64_t fallback) {
    const PrPdfValue* value = prPdfDictionaryFind(dictionary, key);
    return value != nullptr && value->kind == PrPdfKind_Integer ? value->integer : fallback;
}

// Returns `value` clamped to the range of a uint32_t. A value below zero is zero, which no parameter accepts.
uint32_t clampParameter(int64_t value) {
    if (value < 0)
        return 0;
    return value > int64_t(UINT32_MAX) ? UINT32_MAX : uint32_t(value);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrPdfFilter prPdfFilterFromName(PrStringView name) {
    for (uint32_t filter = PrPdfFilter_None + 1; filter < PrPdfFilter_Count; ++filter) {
        if (kFilterNames[filter] == name)
            return PrPdfFilter(filter);
    }
    for (const FilterAbbreviation& abbreviation : kFilterAbbreviations) {
        if (abbreviation.name == name)
            return abbreviation.filter;
    }
    return PrPdfFilter_None;
}

PrStringView prPdfFilterName(PrPdfFilter filter) {
    PR_ASSERT(filter < PrPdfFilter_Count);
    return kFilterNames[filter];
}

bool prPdfFilterIsImageCodec(PrPdfFilter filter) {
    return filter == PrPdfFilter_CcittFax || filter == PrPdfFilter_Jbig2 || filter == PrPdfFilter_Dct ||
        filter == PrPdfFilter_Jpx;
}

PrPdfFilterParameters prPdfFilterParametersDefault(void) {
    return PrPdfFilterParameters{.predictor = 1, .colors = 1, .bitsPerComponent = 8, .columns = 1, .earlyChange = true};
}

PrPdfFilterParameters prPdfFilterParametersFromValue(const PrPdfValue* PR_NULLABLE parameters) {
    PrPdfFilterParameters p = prPdfFilterParametersDefault();
    if (parameters == nullptr || parameters->kind != PrPdfKind_Dictionary)
        return p;
    p.predictor = clampParameter(integerOf(parameters, "Predictor", p.predictor));
    p.colors = clampParameter(integerOf(parameters, "Colors", p.colors));
    p.bitsPerComponent = clampParameter(integerOf(parameters, "BitsPerComponent", p.bitsPerComponent));
    p.columns = clampParameter(integerOf(parameters, "Columns", p.columns));
    p.earlyChange = integerOf(parameters, "EarlyChange", 1) != 0;
    return p;
}

PrStatus prPdfFilterDecode(PrPdfFilter filter, const PrPdfFilterParameters* PR_NULLABLE parameters, PrByteView input,
        const PrCompressCodecSet* compress, uint64_t limit, const PrBlob* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrPdfFilterParameters p = parameters != nullptr ? *parameters : prPdfFilterParametersDefault();
    RawArray<uint8_t> bytes;
    PrStatus status = pdfDecode(filter, p, input, compress, limit, bytes);
    if (status == PrStatus_Ok || status == PrStatus_Truncated)
        *out = pdfBlobFromArray(bytes);
    bytes.reset();
    return status;
}
