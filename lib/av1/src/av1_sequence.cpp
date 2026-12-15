// AV1's sequence header.

#include "av1/src/av1_sequence.h"

#include "av1/src/av1_bits.h"

namespace pr_impl {

namespace {

// Reads color_config() (AV1 5.5.2).
bool readColorConfig(Av1BitReader& reader, uint8_t profile, PrAv1ColorConfig* out) {
    const bool highBitdepth = av1BitsReadFlag(reader);
    if (profile == 2 && highBitdepth)
        out->bitDepth = av1BitsReadFlag(reader) ? 12 : 10;
    else
        out->bitDepth = highBitdepth ? 10 : 8;
    out->monochrome = profile == 1 ? false : av1BitsReadFlag(reader);
    out->planeCount = out->monochrome ? 1 : 3;
    out->colorDescriptionPresent = av1BitsReadFlag(reader);
    if (out->colorDescriptionPresent) {
        out->primaries = Av1ColorPrimaries(av1BitsRead(reader, 8));
        out->transfer = Av1TransferCharacteristics(av1BitsRead(reader, 8));
        out->matrix = Av1MatrixCoefficients(av1BitsRead(reader, 8));
    } else {
        out->primaries = Av1ColorPrimaries_Unspecified;
        out->transfer = Av1TransferCharacteristics_Unspecified;
        out->matrix = Av1MatrixCoefficients_Unspecified;
    }
    if (out->monochrome) {
        out->fullRange = av1BitsReadFlag(reader);
        out->subsamplingX = 1;
        out->subsamplingY = 1;
        out->chromaSamplePosition = Av1ChromaSamplePosition_Unknown;
        out->separateUvDeltaQ = false;
        return true;
    }
    if (out->primaries == Av1ColorPrimaries_Bt709 && out->transfer == Av1TransferCharacteristics_Srgb &&
            out->matrix == Av1MatrixCoefficients_Identity) {
        out->fullRange = true;
        out->subsamplingX = 0;
        out->subsamplingY = 0;
    } else {
        out->fullRange = av1BitsReadFlag(reader);
        if (profile == 0) {
            out->subsamplingX = 1;
            out->subsamplingY = 1;
        } else if (profile == 1) {
            out->subsamplingX = 0;
            out->subsamplingY = 0;
        } else if (out->bitDepth == 12) {
            out->subsamplingX = uint8_t(av1BitsRead(reader, 1));
            out->subsamplingY = out->subsamplingX != 0 ? uint8_t(av1BitsRead(reader, 1)) : 0;
        } else {
            out->subsamplingX = 1;
            out->subsamplingY = 0;
        }
        out->chromaSamplePosition = Av1ChromaSamplePosition_Unknown;
        if (out->subsamplingX != 0 && out->subsamplingY != 0)
            out->chromaSamplePosition = Av1ChromaSamplePosition(av1BitsRead(reader, 2));
    }
    out->separateUvDeltaQ = av1BitsReadFlag(reader);
    // Identity coefficients code each plane at full resolution (AV1 6.4.2).
    return out->matrix != Av1MatrixCoefficients_Identity || (out->subsamplingX == 0 && out->subsamplingY == 0);
}

} // namespace

PrStatus av1SequenceHeaderRead(PrByteView payload, PrAv1SequenceHeader* out) {
    Av1BitReader reader = av1BitReaderCreate(payload);
    PrAv1SequenceHeader header = {};
    header.profile = uint8_t(av1BitsRead(reader, 3));
    header.stillPicture = av1BitsReadFlag(reader);
    header.reducedStillPictureHeader = av1BitsReadFlag(reader);
    if (header.profile > 2 || (header.reducedStillPictureHeader && !header.stillPicture))
        return PrStatus_InvalidData;
    if (header.reducedStillPictureHeader) {
        header.operatingPointCount = 1;
        header.operatingPoints[0].level = uint8_t(av1BitsRead(reader, 5));
    } else {
        uint32_t bufferDelayLength = 0;
        header.timingInfoPresent = av1BitsReadFlag(reader);
        if (header.timingInfoPresent) {
            // timing_info() (AV1 5.5.3).
            header.unitsInDisplayTick = av1BitsRead(reader, 32);
            header.timeScale = av1BitsRead(reader, 32);
            if (header.unitsInDisplayTick == 0 || header.timeScale == 0)
                return PrStatus_InvalidData;
            header.equalPictureInterval = av1BitsReadFlag(reader);
            if (header.equalPictureInterval) {
                const uint32_t ticksMinus1 = av1BitsReadUvlc(reader);
                if (ticksMinus1 == 0xFFFFFFFFu)
                    return PrStatus_InvalidData;
                header.ticksPerPicture = ticksMinus1 + 1;
            }
            header.decoderModelInfoPresent = av1BitsReadFlag(reader);
            if (header.decoderModelInfoPresent) {
                // decoder_model_info() (AV1 5.5.4).
                bufferDelayLength = av1BitsRead(reader, 5) + 1;
                av1BitsRead(reader, 32);    // num_units_in_decoding_tick
                header.bufferRemovalTimeLength = uint8_t(av1BitsRead(reader, 5) + 1);
                header.framePresentationTimeLength = uint8_t(av1BitsRead(reader, 5) + 1);
            }
        }
        header.initialDisplayDelayPresent = av1BitsReadFlag(reader);
        header.operatingPointCount = av1BitsRead(reader, 5) + 1;
        for (uint32_t i = 0; i < header.operatingPointCount; ++i) {
            PrAv1OperatingPoint& point = header.operatingPoints[i];
            point.idc = uint16_t(av1BitsRead(reader, 12));
            for (uint32_t j = 0; j < i; ++j) {
                if (header.operatingPoints[j].idc == point.idc)
                    return PrStatus_InvalidData;
            }
            point.level = uint8_t(av1BitsRead(reader, 5));
            point.tier = point.level > 7 ? uint8_t(av1BitsRead(reader, 1)) : 0;
            if (header.decoderModelInfoPresent) {
                point.hasDecoderModel = av1BitsReadFlag(reader);
                if (point.hasDecoderModel) {
                    // operating_parameters_info() (AV1 5.5.5): the buffer delays and low_delay_mode_flag.
                    av1BitsRead(reader, bufferDelayLength);
                    av1BitsRead(reader, bufferDelayLength);
                    av1BitsRead(reader, 1);
                }
            }
            if (header.initialDisplayDelayPresent && av1BitsReadFlag(reader))
                av1BitsRead(reader, 4);     // initial_display_delay_minus_1
        }
    }
    header.frameWidthBits = uint8_t(av1BitsRead(reader, 4) + 1);
    header.frameHeightBits = uint8_t(av1BitsRead(reader, 4) + 1);
    header.maxFrameWidth = av1BitsRead(reader, header.frameWidthBits) + 1;
    header.maxFrameHeight = av1BitsRead(reader, header.frameHeightBits) + 1;
    header.frameIdNumbersPresent = header.reducedStillPictureHeader ? false : av1BitsReadFlag(reader);
    if (header.frameIdNumbersPresent) {
        header.deltaFrameIdLength = uint8_t(av1BitsRead(reader, 4) + 2);
        header.frameIdLength = uint8_t(av1BitsRead(reader, 3) + 1 + header.deltaFrameIdLength);
        // A frame ID is at most 16 bits (AV1 6.8.2).
        if (header.frameIdLength > 16)
            return PrStatus_InvalidData;
    }
    header.use128x128Superblock = av1BitsReadFlag(reader);
    header.enableFilterIntra = av1BitsReadFlag(reader);
    header.enableIntraEdgeFilter = av1BitsReadFlag(reader);
    header.forceScreenContentTools = kPrAv1SelectScreenContentTools;
    header.forceIntegerMv = kPrAv1SelectIntegerMv;
    if (!header.reducedStillPictureHeader) {
        header.enableInterintraCompound = av1BitsReadFlag(reader);
        header.enableMaskedCompound = av1BitsReadFlag(reader);
        header.enableWarpedMotion = av1BitsReadFlag(reader);
        header.enableDualFilter = av1BitsReadFlag(reader);
        header.enableOrderHint = av1BitsReadFlag(reader);
        if (header.enableOrderHint) {
            header.enableJntComp = av1BitsReadFlag(reader);
            header.enableRefFrameMvs = av1BitsReadFlag(reader);
        }
        if (!av1BitsReadFlag(reader))       // seq_choose_screen_content_tools
            header.forceScreenContentTools = uint8_t(av1BitsRead(reader, 1));
        if (header.forceScreenContentTools > 0) {
            if (!av1BitsReadFlag(reader))   // seq_choose_integer_mv
                header.forceIntegerMv = uint8_t(av1BitsRead(reader, 1));
        }
        if (header.enableOrderHint)
            header.orderHintBits = uint8_t(av1BitsRead(reader, 3) + 1);
    }
    header.enableSuperres = av1BitsReadFlag(reader);
    header.enableCdef = av1BitsReadFlag(reader);
    header.enableRestoration = av1BitsReadFlag(reader);
    if (!readColorConfig(reader, header.profile, &header.color))
        return PrStatus_InvalidData;
    header.filmGrainParamsPresent = av1BitsReadFlag(reader);
    if (reader.overrun || !av1BitsTrailing(reader))
        return PrStatus_InvalidData;
    *out = header;
    return PrStatus_Ok;
}

} // namespace pr_impl
