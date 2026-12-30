// Video decoding: the checks of the entry points, and the codecs' own rules that every backend applies alike.

#include "pr/gpu_video.h"

#include "pr/gpu_backend.h"
#include "pr/mem.h"

namespace pr_impl {

namespace {

// Scaling lists (itu-t-h264 7.3.2.1.1.1, Tables 7-3 and 7-4), in zig-zag order

constexpr uint8_t kDefault4x4Intra[16] = {6, 13, 13, 20, 20, 20, 28, 28, 28, 28, 32, 32, 32, 37, 37, 42};
constexpr uint8_t kDefault4x4Inter[16] = {10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34};
constexpr uint8_t kDefault8x8Intra[64] = {
    6, 10, 10, 13, 11, 13, 16, 16, 16, 16, 18, 18, 18, 18, 18, 23, 23, 23, 23, 23, 23, 25, 25, 25, 25, 25, 25, 25, 27,
    27, 27, 27, 27, 27, 27, 27, 29, 29, 29, 29, 29, 29, 29, 31, 31, 31, 31, 31, 31, 33, 33, 33, 33, 33, 36, 36, 36, 36,
    38, 38, 38, 40, 40, 42,
};
constexpr uint8_t kDefault8x8Inter[64] = {
    9, 13, 13, 15, 13, 15, 17, 17, 17, 17, 19, 19, 19, 19, 19, 21, 21, 21, 21, 21, 21, 22, 22, 22, 22, 22, 22, 22, 24,
    24, 24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27, 27, 27, 28, 28, 28, 28, 28, 30, 30, 30, 30,
    32, 32, 32, 33, 33, 35,
};

// Resolves the six lists of one size, of which `present` and `useDefault` hold a bit each: those present and not
// default as coded, and the others by the fall-back rule. The 4x4 lists are intra's Y, Cb and Cr and then inter's, and
// the 8x8 lists alternate intra and inter. The first of each falls back to the sequence's list or the default, and the
// others to the list of their kind before them.
template <uint32_t kSize>
void resolveSize(uint32_t present, uint32_t useDefault, const uint8_t (&coded)[6][kSize],
        const uint8_t (*PR_NULLABLE fallback)[kSize], const uint8_t (&intra)[kSize], const uint8_t (&inter)[kSize],
        uint8_t (&out)[6][kSize]) {
    constexpr bool k4x4 = kSize == 16;
    for (uint32_t i = 0; i < 6; ++i) {
        bool first = k4x4 ? i % 3 == 0 : i < 2;
        const uint8_t* values = (k4x4 ? i < 3 : i % 2 == 0) ? intra : inter;
        if ((present & (1u << i)) != 0) {
            if ((useDefault & (1u << i)) == 0)
                values = coded[i];
        } else if (!first) {
            values = out[i - (k4x4 ? 1 : 2)];
        } else if (fallback != nullptr) {
            values = fallback[i];
        }
        prMemCopy(out[i], values, kSize);
    }
}

// Resolves the lists of a set, by fall-back rule A, or rule B where `fallback` gives the sequence's lists (itu-t-h264
// Table 7-2). The bits of the 8x8 lists follow the six of the 4x4 lists.
void resolveLists(uint16_t present, uint16_t useDefault, const PrGpuH264ScalingLists& coded,
        const PrGpuH264ScalingLists* PR_NULLABLE fallback, PrGpuH264ScalingLists* out) {
    resolveSize(present, useDefault, coded.list4x4, fallback != nullptr ? fallback->list4x4 : nullptr, kDefault4x4Intra,
        kDefault4x4Inter, out->list4x4);
    resolveSize(present >> 6, useDefault >> 6, coded.list8x8, fallback != nullptr ? fallback->list8x8 : nullptr,
        kDefault8x8Intra, kDefault8x8Inter, out->list8x8);
}

// Makes every list of a set flat: 16 throughout.
void flatten(PrGpuH264ScalingLists* lists) {
    for (uint8_t (&list)[16] : lists->list4x4) {
        for (uint8_t& value : list)
            value = 16;
    }
    for (uint8_t (&list)[64] : lists->list8x8) {
        for (uint8_t& value : list)
            value = 16;
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prGpuH264ScalingListsResolve(const PrGpuH264Sps* sps, const PrGpuH264Pps* pps, PrGpuH264ScalingLists* out) {
    PrGpuH264ScalingLists sequence;
    if (sps->scalingMatrixPresent)
        resolveLists(sps->scalingListPresent, sps->scalingListDefault, sps->scalingLists, nullptr, &sequence);
    else
        flatten(&sequence);
    if (!pps->scalingMatrixPresent) {
        *out = sequence;
        return;
    }
    // Rule B falls back to the sequence's lists where the sequence has a matrix, and rule A to the defaults.
    resolveLists(pps->scalingListPresent, pps->scalingListDefault, pps->scalingLists,
        sps->scalingMatrixPresent ? &sequence : nullptr, out);
}

PrStatus prGpuVideoDecoderCreate(PrGpuDevice* device, const PrGpuVideoDecoderDesc* desc,
        PrGpuVideoDecoder* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PR_ASSERT(desc->extent.x != 0 && desc->extent.y != 0 && desc->slots > desc->references);
    if (prGpuDeviceIsLost(device))
        return PrStatus_Lost;
    if (device->videoDecoderCreateFn == nullptr)
        return PrStatus_NotSupported;
    return device->videoDecoderCreateFn(device, desc, out);
}

void prGpuVideoDecoderDestroy(PrGpuVideoDecoder* PR_NULLABLE decoder) {
    if (decoder != nullptr)
        decoder->destroyFn(decoder);
}

PrStatus prGpuVideoDecodeH264(PrGpuVideoDecoder* decoder, const PrGpuH264Picture* picture, PrGpuTexture* out) {
    *out = PrGpuTexture{};
    PR_ASSERT(decoder->decodeH264Fn != nullptr);
    PR_ASSERT(picture->referenceCount <= kPrGpuH264MaxReferences && picture->sliceCount != 0);
    if (prGpuDeviceIsLost(decoder->device))
        return PrStatus_Lost;
    return decoder->decodeH264Fn(decoder, picture, out);
}

PrStatus prGpuVideoDecodeH265(PrGpuVideoDecoder* decoder, const PrGpuH265Picture* picture, PrGpuTexture* out) {
    *out = PrGpuTexture{};
    PR_ASSERT(decoder->decodeH265Fn != nullptr);
    PR_ASSERT(picture->referenceCount <= kPrGpuH265MaxReferences && picture->sliceCount != 0);
    if (prGpuDeviceIsLost(decoder->device))
        return PrStatus_Lost;
    return decoder->decodeH265Fn(decoder, picture, out);
}

PrStatus prGpuVideoDecodeAv1(PrGpuVideoDecoder* decoder, const PrGpuAv1Picture* picture, PrGpuTexture* out) {
    *out = PrGpuTexture{};
    PR_ASSERT(decoder->decodeAv1Fn != nullptr);
    PR_ASSERT(picture->tileCount != 0 && picture->slot != kPrGpuAv1NoSlot);
    if (prGpuDeviceIsLost(decoder->device))
        return PrStatus_Lost;
    return decoder->decodeAv1Fn(decoder, picture, out);
}
