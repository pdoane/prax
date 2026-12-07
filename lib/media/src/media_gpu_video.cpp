// A sample decoder of H.264 on a device's video API (pr/gpu_video.h): the bitstream's syntax and reference pictures
// from lib/media's decoding (pr/media_h264.h), and each picture's samples from the device.

#include "pr/media_gpu_video.h"

#include "pr/alloc.h"
#include "pr/gpu_video.h"
#include "pr/media_h264.h"
#include "pr/memory.h"
#include "pr/string_ops.h"

#include "media/src/media_gpu_picture.h"

namespace pr_impl {

namespace {

struct GpuVideo : PrMediaSampleDecoder {
    PrGpuDevice* device;
    PrGpuVideoDecoder* decoder;
    PrMediaH264Decoder* h264;
    uint32_t lengthSize;                // of the length before each NAL unit of a sample
    PrUVec2 coded;                      // of the sequence that the device's decoder decodes
    uint32_t slots;
};

void videoDestroy(PrMediaSampleDecoder* decoder) {
    GpuVideo* v = static_cast<GpuVideo*>(decoder);
    prGpuVideoDecoderDestroy(v->decoder);
    prMediaH264DecoderDestroy(v->h264);
    prMemoryFree(v);
}

bool videoDecode(PrMediaSampleDecoder* decoder, const PrMediaBufferedFrame* frame, const PrMediaSampleSink* sink) {
    GpuVideo& v = *static_cast<GpuVideo*>(decoder);
    PrMediaH264Picture picture{};
    if (prMediaH264DecoderDecode(v.h264, frame->bytes, v.lengthSize, &picture) != PrStatus_Ok)
        return false;
    if (picture.decode.sliceCount == 0)
        return true;
    // A sequence of another extent needs a decoder of its own, which the decoder of its track makes.
    PrUVec2 coded = prMediaH264CodedExtent(picture.decode.sps);
    if (coded.x != v.coded.x || coded.y != v.coded.y || picture.slots > v.slots)
        return false;
    PrGpuTexture texture{};
    if (prGpuVideoDecodeH264(v.decoder, &picture.decode, &texture) != PrStatus_Ok)
        return false;
    const PrTextureSource* shown = mediaGpuPictureCreate(v.device, texture,
        prMediaH264DisplayExtent(picture.decode.sps), prMediaH264Ycbcr(picture.decode.sps));
    if (sink->picture != nullptr)
        sink->picture(sink->context, shown, frame->presentation);
    else
        prTextureSourceRelease(shown);
    return true;
}

// The pictures decode as they are given, so a jump on the timeline only starts the decoding again.
void videoFlush(PrMediaSampleDecoder* decoder) {
    prMediaH264DecoderReset(static_cast<GpuVideo*>(decoder)->h264);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrStatus prMediaSampleDecoderCreateGpu(const PrMediaTrackInfo* track, PrGpuDevice* device,
        PrMediaSampleDecoder* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    bool h264 = prStringStartsWith(track->codec, "avc1") || prStringStartsWith(track->codec, "avc3");
    if (track->kind != PrMediaTrackKind_Video || !h264)
        return PrStatus_NotSupported;
    PrMediaH264Config config{};
    if (!prMediaH264ConfigParse(track->config, &config))
        return PrStatus_InvalidData;
    // The device's decoder is made for the sequence of the record's first sequence parameter set.
    PrByteView sets[1];
    PrGpuH264Sps sps{};
    if (prMediaH264ConfigParameterSets(track->config, sets, 1) == 0 ||
            prMediaH264SpsParse(sets[0], &sps) != PrStatus_Ok)
        return PrStatus_NotSupported;
    if (sps.bitDepthLuma != sps.bitDepthChroma || !sps.frameMbsOnly)
        return PrStatus_NotSupported;
    uint32_t references = sps.maxNumRefFrames > 0 ? sps.maxNumRefFrames : 1u;
    PrGpuVideoDecoderDesc desc{
        .profile = PrGpuVideoProfile{
            .codec = PrGpuVideoCodec_H264,
            .profileIdc = sps.profileIdc,
            .chromaFormatIdc = sps.chromaFormatIdc,
            .bitDepth = sps.bitDepthLuma,
        },
        .extent = prMediaH264CodedExtent(&sps),
        .slots = references + 1,
        .references = references,
    };
    PrGpuVideoDecoder* decoder = nullptr;
    PrStatus status = prGpuVideoDecoderCreate(device, &desc, &decoder);
    if (status != PrStatus_Ok)
        return status;
    GpuVideo* v = allocZeroed<GpuVideo>();
    v->name = prGpuDeviceNative(device).kind == PrGpuNativeDeviceKind_D3d12 ? "Direct3D 12 Video" : "Vulkan Video";
    v->destroyFn = videoDestroy;
    v->decodeFn = videoDecode;
    v->flushFn = videoFlush;
    v->device = device;
    v->decoder = decoder;
    v->h264 = prMediaH264DecoderCreate();
    v->lengthSize = config.lengthSize;
    v->coded = desc.extent;
    v->slots = desc.slots;
    status = prMediaH264DecoderConfigure(v->h264, track->config);
    if (status != PrStatus_Ok) {
        videoDestroy(v);
        return status;
    }
    *out = v;
    return PrStatus_Ok;
}
