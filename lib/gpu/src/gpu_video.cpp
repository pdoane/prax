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

// Returns the values of list `i` of a set's twelve, of which the first six are 4x4 and the others 8x8.
uint8_t* listOf(PrGpuH264ScalingLists& lists, uint32_t i) {
    return i < 6 ? lists.list4x4[i] : lists.list8x8[i - 6];
}

// Returns the default values of list `i`: intra for Y, Cb and Cr of 4x4 and the even lists of 8x8.
const uint8_t* defaultOf(uint32_t i) {
    if (i < 6)
        return i < 3 ? kDefault4x4Intra : kDefault4x4Inter;
    return (i - 6) % 2 == 0 ? kDefault8x8Intra : kDefault8x8Inter;
}

// Resolves the lists of a set: those present and not default as coded, and the others by fall-back rule A, or rule B
// where `fallback` gives the sequence's lists (itu-t-h264 Table 7-2).
void resolveLists(uint16_t present, uint16_t useDefault, const PrGpuH264ScalingLists& coded,
        const PrGpuH264ScalingLists* PR_NULLABLE fallback, PrGpuH264ScalingLists* out) {
    for (uint32_t i = 0; i < 12; ++i) {
        uint32_t size = i < 6 ? 16 : 64;
        uint8_t* to = listOf(*out, i);
        if ((present & (1u << i)) != 0) {
            const uint8_t* from = listOf(const_cast<PrGpuH264ScalingLists&>(coded), i);
            if ((useDefault & (1u << i)) != 0)
                from = defaultOf(i);
            prMemCopy(to, from, size);
            continue;
        }
        // The first of each kind falls back to the default or the sequence's; the others to the list of their kind
        // before them: the 4x4 list before, and the 8x8 list of the same intra or inter two before.
        bool first = i == 0 || i == 3 || i == 6 || i == 7;
        if (first && fallback != nullptr)
            prMemCopy(to, listOf(const_cast<PrGpuH264ScalingLists&>(*fallback), i), size);
        else if (first)
            prMemCopy(to, defaultOf(i), size);
        else
            prMemCopy(to, listOf(*out, i < 6 ? i - 1 : i - 2), size);
    }
}

// Makes every list of a set flat: 16 throughout.
void flatten(PrGpuH264ScalingLists* lists) {
    for (uint32_t i = 0; i < 12; ++i) {
        uint8_t* list = listOf(*lists, i);
        for (uint32_t j = 0; j < (i < 6 ? 16u : 64u); ++j)
            list[j] = 16;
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
