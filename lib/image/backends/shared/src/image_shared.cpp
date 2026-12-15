#include "image/backends/shared/src/image_shared.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/color_space.h"
#include "pr/mem.h"

namespace pr_impl {

namespace {

bool isTag(const uint8_t* bytes, const char* tag) {
    return bytes[0] == uint8_t(tag[0]) && bytes[1] == uint8_t(tag[1]) && bytes[2] == uint8_t(tag[2]) &&
        bytes[3] == uint8_t(tag[3]);
}

} // namespace

PrImageRecognition imageRecognizeSignature(PrByteView prefix, bool complete, uint64_t signatureBytes,
        bool (*hasSignature)(PrByteView bytes), uint64_t* needed) {
    if (prefix.size < signatureBytes && !complete) {
        *needed = signatureBytes;
        return PrImageRecognition_More;
    }
    return hasSignature(prefix) ? PrImageRecognition_Yes : PrImageRecognition_No;
}

PrStatus imageCheckBytes(const PrBlob* bytes, const PrImageLimits& limits, uint64_t readerBytes) {
    uint64_t size = prBlobBytes(bytes).size;
    if (size > limits.workingBytes || readerBytes > limits.workingBytes - size)
        return PrStatus_Limit;
    return PrStatus_Ok;
}

PrStatus imageOpenPart(PrImageDecoder* decoder, const PrBlob* container, PrByteView part, const PrImageLimits* limits) {
    PrByteView whole = prBlobBytes(container);
    PR_ASSERT(part.data >= whole.data && part.data + part.size <= whole.data + whole.size);
    const PrBlob* slice = prBlobSlice(container, uint64_t(part.data - whole.data), part.size);
    const PrBlobSource* source = prBlobSourceCreateBlob(slice);
    PrStatus status = prImageDecoderOpen(decoder, source, limits);
    prBlobSourceRelease(source);
    prBlobRelease(slice);
    return status;
}

PrColorSpace imageCicpSpace(uint8_t primaries, uint8_t transfer, uint8_t matrix, uint8_t fullRange) {
    if (matrix != 0 || fullRange != 1)
        return PrColorSpace_Count;
    return prColorSpaceFromCicp(primaries, transfer);
}

PrColorSpace imageProfileCicpSpace(PrByteView profile) {
    const uint8_t* bytes = profile.data;
    size_t size = profile.size;
    if (size < 132)
        return PrColorSpace_Count;
    uint32_t tags = prMemReadBeU32(bytes + 128);
    for (uint32_t i = 0; i < tags && 132 + size_t(i + 1) * 12 <= size; ++i) {
        const uint8_t* entry = bytes + 132 + size_t(i) * 12;
        uint32_t offset = prMemReadBeU32(entry + 4);
        uint32_t length = prMemReadBeU32(entry + 8);
        if (!isTag(entry, "cicp") || length < 12 || offset > size || size - offset < 12)
            continue;
        const uint8_t* tag = bytes + offset;
        if (!isTag(tag, "cicp"))
            return PrColorSpace_Count;
        return imageCicpSpace(tag[8], tag[9], tag[10], tag[11]);
    }
    return PrColorSpace_Count;
}

} // namespace pr_impl
