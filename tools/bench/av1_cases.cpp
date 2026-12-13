#include "tools/bench/av1_cases.h"

#include "pr/av1.h"
#include "pr/mem.h"
#include "pr/string_ops.h"

#include "tools/harness/harness.h"

using namespace harness;
using namespace pr;

namespace av1_cases {

namespace {

// Returns the first frame of an IVF file, which follows a 32-byte header that gives its own size and a 12-byte frame
// header, or an empty view if the file is not IVF.
PrByteView ivfFirstFrame(PrByteView file) {
    if (file.size < 32 || PrStringView(reinterpret_cast<const char*>(file.data), 4) != "DKIF")
        return {};
    const size_t at = uint32_t(file.data[6]) | uint32_t(file.data[7]) << 8;
    if (file.size < at + 12)
        return {};
    const uint32_t size = prMemReadLeU32(file.data + at);
    if (size > file.size - at - 12)
        return {};
    return {file.data + at + 12, size};
}

// Appends the frame of AV1 image `index` of the case's HEIF.
PrStatus addImage(Case* source, uint32_t index) {
    const PrHeifImage* image = prHeifImage(source->heif, index);
    if (image->type != PR_ISOBMFF_TYPE("av01"))
        return PrStatus_NotSupported;
    PrAv1Config config = {};
    if (image->configType != PR_ISOBMFF_TYPE("av1C") || !prAv1ConfigRead(image->config, &config))
        return PrStatus_InvalidData;
    const PrBlob* data = nullptr;
    const PrStatus status = prHeifImageData(source->heif, index, &data);
    if (status != PrStatus_Ok)
        return status;
    source->blobs.push(data);
    source->frames.push({config.obus, prBlobBytes(data)});
    return PrStatus_Ok;
}

} // namespace

PrStatus caseRead(const char* path, Case* out) {
    out->name = harnessFileName(path);
    if (!harnessReadFile(&out->bytes, path))
        return PrStatus_Io;
    const PrByteView file = {reinterpret_cast<const uint8_t*>(out->bytes.data), out->bytes.size};
    if (prStringEndsWith(out->name, ".ivf")) {
        const PrByteView unit = ivfFirstFrame(file);
        if (unit.size == 0)
            return PrStatus_InvalidData;
        out->frames.push({{}, unit});
        return PrStatus_Ok;
    }
    out->avif = true;
    const PrBlob* blob = prBlobCopy(file);
    PrStatus status = prHeifCreate(blob, nullptr, &out->heif);
    prBlobRelease(blob);
    if (status != PrStatus_Ok)
        return status;
    const uint32_t primary = prHeifPrimaryImage(out->heif);
    if (primary == kPrHeifImageNone)
        return PrStatus_NotFound;
    const PrHeifImage* image = prHeifImage(out->heif, primary);
    if (image->type != PR_ISOBMFF_TYPE("grid"))
        return addImage(out, primary);
    for (uint32_t i = 0; i < image->inputCount && status == PrStatus_Ok; ++i)
        status = addImage(out, image->inputs[i]);
    return status;
}

void caseReset(Case* source) {
    for (const PrBlob* blob : source->blobs)
        prBlobRelease(blob);
    prHeifDestroy(source->heif);
    prTextBufferReset(&source->bytes);
    *source = Case{};
}

} // namespace av1_cases
