// H.264 decoding with Direct3D 12 Video on a lib/gpu device's ID3D12Device, through the DXVA structures of H.264
// (dxva-h264).
//
// The decoder decodes on a video decode queue of its own into the decoded picture buffer, an array texture with a slice
// a slot. Each picture then reaches lib/gpu as a texture of its own, which the decoder adopts: a copy of its slice that
// the device's direct queue makes, or, on hardware that keeps its reference pictures apart from the pictures that it
// outputs (D3D12_VIDEO_DECODE_CONFIGURATION_FLAG_REFERENCE_ONLY_ALLOCATIONS_REQUIRED), the output that the decode
// writes. Each decode waits for its work, as a sample decoder's decode gives its picture during the call. Every barrier
// is an enhanced barrier, as lib/gpu's are.

#include "media/src/media_d3d12_video.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/media_h264.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"

#include "media/src/media_gpu_picture.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <d3d12video.h>
#include <dxva.h>

namespace pr_impl {

namespace {

template <typename T>
void release(T* PR_NULLABLE& object) {
    if (object != nullptr)
        object->Release();
    object = nullptr;
}

struct D3d12Video : PrMediaSampleDecoder {
    PrGpuDevice* gpu;
    ID3D12Device10* device;
    ID3D12CommandQueue* direct;         // the device's own, which copies and moves the pictures for lib/gpu
    ID3D12VideoDevice* video;
    ID3D12VideoDecoder* decoder;
    ID3D12VideoDecoderHeap* heap;

    ID3D12CommandQueue* queue;          // of video decoding
    ID3D12CommandAllocator* decodeAllocator;
    ID3D12VideoDecodeCommandList3* decodeList;
    ID3D12CommandAllocator* directAllocator;
    ID3D12GraphicsCommandList7* directList;
    ID3D12Fence* fence;
    UINT64 fenceValue;

    PrMediaH264Decoder* h264;
    uint32_t lengthSize;
    PrUVec2 coded;                      // of the sequence's pictures
    PrUVec2 allocated;                  // of the textures that hold them, as the hardware aligns them
    uint32_t slots;
    bool referenceOnly;                 // the hardware outputs each picture apart from its reference picture
    UINT feedback;                      // StatusReportFeedbackNumber of the last picture

    ID3D12Resource* references;         // the decoded picture buffer, a slice a slot
    ID3D12Resource* bitstream;          // in upload memory
    UINT64 bitstreamSize;
};

// Returns the barrier of `resource`'s slices from `first` on, of both planes, from one layout and use to another.
D3D12_TEXTURE_BARRIER textureBarrier(ID3D12Resource* resource, UINT first, UINT slices, D3D12_BARRIER_LAYOUT before,
        D3D12_BARRIER_LAYOUT after, D3D12_BARRIER_SYNC syncBefore, D3D12_BARRIER_SYNC syncAfter,
        D3D12_BARRIER_ACCESS accessBefore, D3D12_BARRIER_ACCESS accessAfter) {
    D3D12_TEXTURE_BARRIER b{};
    b.SyncBefore = syncBefore;
    b.SyncAfter = syncAfter;
    b.AccessBefore = accessBefore;
    b.AccessAfter = accessAfter;
    b.LayoutBefore = before;
    b.LayoutAfter = after;
    b.pResource = resource;
    b.Subresources = D3D12_BARRIER_SUBRESOURCE_RANGE{0, 1, first, slices, 0, 2};
    return b;
}

// Returns a group of `count` texture barriers.
D3D12_BARRIER_GROUP textureGroup(const D3D12_TEXTURE_BARRIER* barriers, UINT count) {
    D3D12_BARRIER_GROUP group{};
    group.Type = D3D12_BARRIER_TYPE_TEXTURE;
    group.NumBarriers = count;
    group.pTextureBarriers = barriers;
    return group;
}

// Returns the barrier that moves resources at rest into a decode's use of them, and the one that moves them back.
D3D12_TEXTURE_BARRIER intoDecode(ID3D12Resource* resource, UINT slice, bool write) {
    return textureBarrier(resource, slice, 1, D3D12_BARRIER_LAYOUT_COMMON,
        write ? D3D12_BARRIER_LAYOUT_VIDEO_DECODE_WRITE : D3D12_BARRIER_LAYOUT_VIDEO_DECODE_READ,
        D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_SYNC_VIDEO_DECODE, D3D12_BARRIER_ACCESS_NO_ACCESS,
        write ? D3D12_BARRIER_ACCESS_VIDEO_DECODE_WRITE : D3D12_BARRIER_ACCESS_VIDEO_DECODE_READ);
}

D3D12_TEXTURE_BARRIER outOfDecode(ID3D12Resource* resource, UINT slice, bool write) {
    return textureBarrier(resource, slice, 1,
        write ? D3D12_BARRIER_LAYOUT_VIDEO_DECODE_WRITE : D3D12_BARRIER_LAYOUT_VIDEO_DECODE_READ,
        D3D12_BARRIER_LAYOUT_COMMON, D3D12_BARRIER_SYNC_VIDEO_DECODE, D3D12_BARRIER_SYNC_NONE,
        write ? D3D12_BARRIER_ACCESS_VIDEO_DECODE_WRITE : D3D12_BARRIER_ACCESS_VIDEO_DECODE_READ,
        D3D12_BARRIER_ACCESS_NO_ACCESS);
}

// Creates a texture of the pictures' format, of `slices` slices, in `layout`.
ID3D12Resource* PR_NULLABLE createTexture(D3d12Video& v, UINT16 slices, D3D12_RESOURCE_FLAGS flags, D3D12_BARRIER_LAYOUT layout) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC1 desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = v.allocated.x;
    desc.Height = v.allocated.y;
    desc.DepthOrArraySize = slices;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_NV12;
    desc.SampleDesc.Count = 1;
    desc.Flags = flags;
    ID3D12Resource* texture = nullptr;
    if (FAILED(v.device->CreateCommittedResource3(&heap, D3D12_HEAP_FLAG_NONE, &desc, layout, nullptr, nullptr, 0, nullptr,
            IID_PPV_ARGS(&texture))))
        return nullptr;
    return texture;
}

// Makes the bitstream buffer hold at least `size` bytes.
bool reserveBitstream(D3d12Video& v, UINT64 size) {
    if (v.bitstreamSize >= size)
        return true;
    release(v.bitstream);
    v.bitstreamSize = 0;
    UINT64 reserved = size < 65536 ? 65536 : size * 2;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = reserved;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(v.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr, IID_PPV_ARGS(&v.bitstream))))
        return false;
    v.bitstreamSize = reserved;
    return true;
}

// Runs a closed command list on `queue`, and waits for it.
bool runAndWait(D3d12Video& v, ID3D12CommandQueue* queue, ID3D12CommandList* list) {
    queue->ExecuteCommandLists(1, &list);
    ++v.fenceValue;
    if (FAILED(queue->Signal(v.fence, v.fenceValue)))
        return false;
    // A null event waits until the fence reaches the value.
    return SUCCEEDED(v.fence->SetEventOnCompletion(v.fenceValue, nullptr));
}

// Fills the picture parameters of DXVA (dxva-h264 4.0).
void pictureParameters(D3d12Video& v, const PrMediaH264Picture& picture, DXVA_PicParams_H264* out) {
    const PrMediaH264Sps& s = *picture.sps;
    const PrMediaH264Pps& p = *picture.pps;
    const PrMediaH264SliceHeader& h = picture.header;
    DXVA_PicParams_H264& pp = *out;
    pp = DXVA_PicParams_H264{};
    pp.wFrameWidthInMbsMinus1 = USHORT(s.picWidthInMbs - 1);
    pp.wFrameHeightInMbsMinus1 = USHORT(s.picHeightInMapUnits * (s.frameMbsOnly ? 1 : 2) - 1);
    pp.CurrPic.Index7Bits = UCHAR(picture.slot & 0x7f);
    pp.num_ref_frames = s.maxNumRefFrames;
    pp.field_pic_flag = 0;
    pp.MbaffFrameFlag = s.mbAdaptiveFrameField;
    pp.residual_colour_transform_flag = s.separateColourPlane;
    pp.sp_for_switch_flag = 0;
    pp.chroma_format_idc = USHORT(s.chromaFormatIdc & 3);
    pp.RefPicFlag = picture.reference;
    pp.constrained_intra_pred_flag = p.constrainedIntraPred;
    pp.weighted_pred_flag = p.weightedPred;
    pp.weighted_bipred_idc = USHORT(p.weightedBipredIdc & 3);
    pp.MbsConsecutiveFlag = 1;
    pp.frame_mbs_only_flag = s.frameMbsOnly;
    pp.transform_8x8_mode_flag = p.transform8x8Mode;
    pp.MinLumaBipredSize8x8Flag = s.levelIdc >= 31;
    pp.IntraPicFlag = h.sliceType == 2 || h.sliceType == 4;
    pp.bit_depth_luma_minus8 = UCHAR(s.bitDepthLuma - 8);
    pp.bit_depth_chroma_minus8 = UCHAR(s.bitDepthChroma - 8);
    // The value that drivers take for the short format of slices.
    pp.Reserved16Bits = 3;
    pp.StatusReportFeedbackNumber = ++v.feedback;
    for (uint32_t i = 0; i < 16; ++i)
        pp.RefFrameList[i].bPicEntry = 0xff;
    for (uint32_t i = 0; i < picture.referenceCount; ++i) {
        const PrMediaH264Reference& r = picture.references[i];
        // A frame that a gap left out takes the slot of the picture, which holds nothing that it predicts from.
        pp.RefFrameList[i].Index7Bits = UCHAR((r.nonExisting ? picture.slot : r.slot) & 0x7f);
        pp.RefFrameList[i].AssociatedFlag = r.longTerm;
        pp.FieldOrderCntList[i][0] = r.topFieldOrderCnt;
        pp.FieldOrderCntList[i][1] = r.bottomFieldOrderCnt;
        pp.FrameNumList[i] = USHORT(r.frameNum);
        pp.UsedForReferenceFlags |= 3u << (2 * i);
        if (r.nonExisting)
            pp.NonExistingFrameFlags = USHORT(pp.NonExistingFrameFlags | (1u << i));
    }
    pp.CurrFieldOrderCnt[0] = picture.topFieldOrderCnt;
    pp.CurrFieldOrderCnt[1] = picture.bottomFieldOrderCnt;
    pp.pic_init_qs_minus26 = p.picInitQsMinus26;
    pp.chroma_qp_index_offset = p.chromaQpIndexOffset;
    pp.second_chroma_qp_index_offset = p.secondChromaQpIndexOffset;
    pp.ContinuationFlag = 1;
    pp.pic_init_qp_minus26 = p.picInitQpMinus26;
    pp.num_ref_idx_l0_active_minus1 = UCHAR(p.numRefIdxL0DefaultActive - 1);
    pp.num_ref_idx_l1_active_minus1 = UCHAR(p.numRefIdxL1DefaultActive - 1);
    pp.frame_num = USHORT(h.frameNum);
    pp.log2_max_frame_num_minus4 = UCHAR(s.log2MaxFrameNum - 4);
    pp.pic_order_cnt_type = s.picOrderCntType;
    pp.log2_max_pic_order_cnt_lsb_minus4 = UCHAR(s.picOrderCntType == 0 ? s.log2MaxPicOrderCntLsb - 4 : 0);
    pp.delta_pic_order_always_zero_flag = s.deltaPicOrderAlwaysZero;
    pp.direct_8x8_inference_flag = s.direct8x8Inference;
    pp.entropy_coding_mode_flag = p.entropyCodingMode;
    pp.pic_order_present_flag = p.bottomFieldPicOrderInFramePresent;
    pp.deblocking_filter_control_present_flag = p.deblockingFilterControlPresent;
    pp.redundant_pic_cnt_present_flag = p.redundantPicCntPresent;
}

// Decodes `picture` into a texture of its own, which it writes to `out`, in the layout of shader reads.
bool decodePicture(D3d12Video& v, const PrMediaH264Picture& picture, ID3D12Resource* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    // DXVA takes a bitstream of whole blocks of 128 bytes, padded with zeros.
    UINT64 size = alignUp(UINT64(picture.bitstream.size), UINT64(128));
    if (!reserveBitstream(v, size))
        return false;
    void* mapped = nullptr;
    D3D12_RANGE none{0, 0};
    if (FAILED(v.bitstream->Map(0, &none, &mapped)))
        return false;
    prMemCopy(mapped, picture.bitstream.data, picture.bitstream.size);
    prMemZero(static_cast<uint8_t*>(mapped) + picture.bitstream.size, size_t(size - picture.bitstream.size));
    v.bitstream->Unmap(0, nullptr);

    DXVA_PicParams_H264 parameters;
    pictureParameters(v, picture, &parameters);
    DXVA_Qmatrix_H264 matrices{};
    PrMediaH264ScalingLists lists;
    prMediaH264ScalingLists(picture.sps, picture.pps, &lists);
    prMemCopy(matrices.bScalingLists4x4, lists.list4x4, sizeof(matrices.bScalingLists4x4));
    prMemCopy(matrices.bScalingLists8x8[0], lists.list8x8[0], 64);
    prMemCopy(matrices.bScalingLists8x8[1], lists.list8x8[1], 64);
    RawArray<DXVA_Slice_H264_Short> slices;
    for (uint32_t i = 0; i < picture.sliceCount; ++i) {
        uint32_t end = i + 1 < picture.sliceCount ? picture.sliceOffsets[i + 1] : uint32_t(picture.bitstream.size);
        slices.push(DXVA_Slice_H264_Short{picture.sliceOffsets[i], end - picture.sliceOffsets[i], 0});
    }

    // Each slot of the buffer is a slice of the array of references.
    ID3D12Resource* textures[kPrMediaH264MaxReferences + 1];
    UINT subresources[kPrMediaH264MaxReferences + 1];
    for (uint32_t i = 0; i < v.slots; ++i) {
        textures[i] = v.references;
        subresources[i] = i;
    }
    D3D12_VIDEO_DECODE_INPUT_STREAM_ARGUMENTS input{};
    input.NumFrameArguments = 3;
    input.FrameArguments[0] = {D3D12_VIDEO_DECODE_ARGUMENT_TYPE_PICTURE_PARAMETERS, sizeof(parameters), &parameters};
    input.FrameArguments[1] =
        {D3D12_VIDEO_DECODE_ARGUMENT_TYPE_INVERSE_QUANTIZATION_MATRIX, sizeof(matrices), &matrices};
    input.FrameArguments[2] = {
        D3D12_VIDEO_DECODE_ARGUMENT_TYPE_SLICE_CONTROL,
        UINT(sizeof(DXVA_Slice_H264_Short) * slices.count), slices.data,
    };
    input.ReferenceFrames = D3D12_VIDEO_DECODE_REFERENCE_FRAMES{v.slots, textures, subresources, nullptr};
    input.CompressedBitstream = D3D12_VIDEO_DECODE_COMPRESSED_BITSTREAM{v.bitstream, 0, size};
    input.pHeap = v.heap;

    // Hardware that outputs apart from its references writes the picture's texture too; other hardware writes the
    // picture into its slot, which the direct queue copies out.
    ID3D12Resource* output = nullptr;
    if (v.referenceOnly) {
        output = createTexture(v, 1, D3D12_RESOURCE_FLAG_NONE, D3D12_BARRIER_LAYOUT_COMMON);
        if (output == nullptr) {
            slices.reset();
            return false;
        }
    }
    D3D12_VIDEO_DECODE_OUTPUT_STREAM_ARGUMENTS outputArgs{};
    if (v.referenceOnly) {
        outputArgs.pOutputTexture2D = output;
        outputArgs.OutputSubresource = 0;
        outputArgs.ConversionArguments.Enable = TRUE;
        outputArgs.ConversionArguments.pReferenceTexture2D = v.references;
        outputArgs.ConversionArguments.ReferenceSubresource = picture.slot;
        outputArgs.ConversionArguments.OutputColorSpace = DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
        outputArgs.ConversionArguments.DecodeColorSpace = DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
    } else {
        outputArgs.pOutputTexture2D = v.references;
        outputArgs.OutputSubresource = picture.slot;
    }

    D3D12_TEXTURE_BARRIER into[kPrMediaH264MaxReferences + 2];
    D3D12_TEXTURE_BARRIER back[kPrMediaH264MaxReferences + 2];
    UINT count = 0;
    for (uint32_t i = 0; i < picture.referenceCount; ++i) {
        const PrMediaH264Reference& r = picture.references[i];
        if (r.nonExisting)
            continue;
        into[count] = intoDecode(v.references, r.slot, false);
        back[count++] = outOfDecode(v.references, r.slot, false);
    }
    into[count] = intoDecode(v.references, picture.slot, true);
    back[count++] = outOfDecode(v.references, picture.slot, true);
    if (output != nullptr) {
        into[count] = intoDecode(output, 0, true);
        back[count++] = outOfDecode(output, 0, true);
    }
    D3D12_BARRIER_GROUP intoGroup = textureGroup(into, count);
    D3D12_BARRIER_GROUP backGroup = textureGroup(back, count);
    v.decodeAllocator->Reset();
    v.decodeList->Reset(v.decodeAllocator);
    v.decodeList->Barrier(1, &intoGroup);
    v.decodeList->DecodeFrame(v.decoder, &outputArgs, &input);
    v.decodeList->Barrier(1, &backGroup);
    bool decoded = SUCCEEDED(v.decodeList->Close()) && runAndWait(v, v.queue, v.decodeList);
    slices.reset();
    if (!decoded) {
        release(output);
        return false;
    }

    // The direct queue moves the picture into the layout of shader reads, copying it out of its slot first if it
    // decoded there.
    v.directAllocator->Reset();
    v.directList->Reset(v.directAllocator, nullptr);
    if (output == nullptr) {
        output = createTexture(v, 1, D3D12_RESOURCE_FLAG_NONE, D3D12_BARRIER_LAYOUT_COPY_DEST);
        if (output == nullptr)
            return false;
        D3D12_TEXTURE_BARRIER toCopy = textureBarrier(v.references, picture.slot, 1, D3D12_BARRIER_LAYOUT_COMMON,
            D3D12_BARRIER_LAYOUT_COPY_SOURCE, D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_SYNC_COPY,
            D3D12_BARRIER_ACCESS_NO_ACCESS, D3D12_BARRIER_ACCESS_COPY_SOURCE);
        D3D12_BARRIER_GROUP copyGroup = textureGroup(&toCopy, 1);
        v.directList->Barrier(1, &copyGroup);
        for (UINT plane = 0; plane < 2; ++plane) {
            D3D12_TEXTURE_COPY_LOCATION to{};
            to.pResource = output;
            to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            to.SubresourceIndex = plane;
            D3D12_TEXTURE_COPY_LOCATION from{};
            from.pResource = v.references;
            from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            from.SubresourceIndex = picture.slot + plane * v.slots;
            v.directList->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        }
        D3D12_TEXTURE_BARRIER rest[2] = {
            textureBarrier(v.references, picture.slot, 1, D3D12_BARRIER_LAYOUT_COPY_SOURCE, D3D12_BARRIER_LAYOUT_COMMON,
                D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_ACCESS_COPY_SOURCE,
                D3D12_BARRIER_ACCESS_NO_ACCESS),
            textureBarrier(output, 0, 1, D3D12_BARRIER_LAYOUT_COPY_DEST, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE,
                D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_ACCESS_COPY_DEST,
                D3D12_BARRIER_ACCESS_NO_ACCESS),
        };
        D3D12_BARRIER_GROUP restGroup = textureGroup(rest, 2);
        v.directList->Barrier(1, &restGroup);
    } else {
        D3D12_TEXTURE_BARRIER shown = textureBarrier(output, 0, 1, D3D12_BARRIER_LAYOUT_COMMON,
            D3D12_BARRIER_LAYOUT_SHADER_RESOURCE, D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_SYNC_NONE,
            D3D12_BARRIER_ACCESS_NO_ACCESS, D3D12_BARRIER_ACCESS_NO_ACCESS);
        D3D12_BARRIER_GROUP shownGroup = textureGroup(&shown, 1);
        v.directList->Barrier(1, &shownGroup);
    }
    if (FAILED(v.directList->Close()) || !runAndWait(v, v.direct, v.directList)) {
        release(output);
        return false;
    }
    *out = output;
    return true;
}

void videoDestroy(PrMediaSampleDecoder* decoder) {
    D3d12Video* v = static_cast<D3d12Video*>(decoder);
    release(v->bitstream);
    release(v->references);
    release(v->fence);
    release(v->directList);
    release(v->directAllocator);
    release(v->decodeList);
    release(v->decodeAllocator);
    release(v->queue);
    release(v->heap);
    release(v->decoder);
    release(v->video);
    release(v->device);
    prMediaH264DecoderDestroy(v->h264);
    prMemoryFree(v);
}

bool videoDecode(PrMediaSampleDecoder* decoder, const PrMediaBufferedFrame* frame, const PrMediaSampleSink* sink) {
    D3d12Video& v = *static_cast<D3d12Video*>(decoder);
    PrMediaH264Picture picture{};
    if (prMediaH264DecoderDecode(v.h264, frame->bytes, v.lengthSize, &picture) != PrStatus_Ok)
        return false;
    if (picture.sliceCount == 0)
        return true;
    // A sequence of another extent needs a decoder of its own, which the decoder of its track makes.
    PrUVec2 coded = prMediaH264CodedExtent(picture.sps);
    if (coded.x != v.coded.x || coded.y != v.coded.y || picture.slots > v.slots)
        return false;
    ID3D12Resource* output = nullptr;
    if (!decodePicture(v, picture, &output))
        return false;
    // The device takes its own reference to the texture.
    PrGpuNativeTexture native{.kind = PrGpuNativeTextureKind_D3d12, .d3d12 = output};
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Gbr8Biplanar420, v.allocated, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    PrStatus adopted = prGpuTextureAdopt(v.gpu, &native, &desc, nullptr, nullptr, &texture);
    output->Release();
    if (adopted != PrStatus_Ok)
        return false;
    const PrTextureSource* shown =
        mediaGpuPictureCreate(v.gpu, texture, prMediaH264DisplayExtent(picture.sps), prMediaH264Ycbcr(picture.sps));
    if (sink->picture != nullptr)
        sink->picture(sink->context, shown, frame->presentation);
    else
        prTextureSourceRelease(shown);
    return true;
}

// The pictures decode as they are given, so a jump on the timeline only starts the decoding again.
void videoFlush(PrMediaSampleDecoder* decoder) {
    prMediaH264DecoderReset(static_cast<D3d12Video*>(decoder)->h264);
}

// Creates the decoder, its heap and what each decode records with, for the sequence of `sps`.
PrStatus createDecoder(D3d12Video& v, const PrMediaH264Sps& sps) {
    if (sps.chromaFormatIdc != 1 || sps.bitDepthLuma != 8 || sps.bitDepthChroma != 8 || !sps.frameMbsOnly)
        return PrStatus_NotSupported;
    v.coded = prMediaH264CodedExtent(&sps);
    v.slots = (sps.maxNumRefFrames > 0 ? sps.maxNumRefFrames : 1u) + 1;
    D3D12_VIDEO_DECODE_CONFIGURATION configuration{
        D3D12_VIDEO_DECODE_PROFILE_H264, D3D12_BITSTREAM_ENCRYPTION_TYPE_NONE,
        D3D12_VIDEO_FRAME_CODED_INTERLACE_TYPE_NONE,
    };
    D3D12_FEATURE_DATA_VIDEO_DECODE_SUPPORT support{};
    support.Configuration = configuration;
    support.Width = v.coded.x;
    support.Height = v.coded.y;
    support.DecodeFormat = DXGI_FORMAT_NV12;
    support.FrameRate = DXGI_RATIONAL{0, 1};
    if (FAILED(v.video->CheckFeatureSupport(D3D12_FEATURE_VIDEO_DECODE_SUPPORT, &support, sizeof(support))) ||
            (support.SupportFlags & D3D12_VIDEO_DECODE_SUPPORT_FLAG_SUPPORTED) == 0)
        return PrStatus_NotSupported;
    bool align32 =
        (support.ConfigurationFlags & D3D12_VIDEO_DECODE_CONFIGURATION_FLAG_HEIGHT_ALIGNMENT_MULTIPLE_32_REQUIRED) != 0;
    v.referenceOnly =
        (support.ConfigurationFlags & D3D12_VIDEO_DECODE_CONFIGURATION_FLAG_REFERENCE_ONLY_ALLOCATIONS_REQUIRED) != 0;
    v.allocated = PrUVec2{v.coded.x, align32 ? alignUp(v.coded.y, 32u) : v.coded.y};

    D3D12_VIDEO_DECODER_DESC decoderDesc{0, configuration};
    if (FAILED(v.video->CreateVideoDecoder(&decoderDesc, IID_PPV_ARGS(&v.decoder))))
        return PrStatus_NotSupported;
    D3D12_VIDEO_DECODER_HEAP_DESC heapDesc{};
    heapDesc.Configuration = configuration;
    heapDesc.DecodeWidth = v.allocated.x;
    heapDesc.DecodeHeight = v.allocated.y;
    heapDesc.Format = DXGI_FORMAT_NV12;
    heapDesc.FrameRate = DXGI_RATIONAL{0, 1};
    heapDesc.MaxDecodePictureBufferCount = v.slots;
    if (FAILED(v.video->CreateVideoDecoderHeap(&heapDesc, IID_PPV_ARGS(&v.heap))))
        return PrStatus_Limit;
    D3D12_RESOURCE_FLAGS referenceFlags = D3D12_RESOURCE_FLAG_NONE;
    if (v.referenceOnly)
        referenceFlags = D3D12_RESOURCE_FLAG_VIDEO_DECODE_REFERENCE_ONLY | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
    v.references = createTexture(v, UINT16(v.slots), referenceFlags, D3D12_BARRIER_LAYOUT_COMMON);
    if (v.references == nullptr)
        return PrStatus_Limit;

    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_VIDEO_DECODE;
    ID3D12VideoDecodeCommandList* decodeList = nullptr;
    bool made = SUCCEEDED(v.device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&v.queue))) &&
        SUCCEEDED(v.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_VIDEO_DECODE,
            IID_PPV_ARGS(&v.decodeAllocator))) &&
        SUCCEEDED(v.device->CreateCommandList1(0, D3D12_COMMAND_LIST_TYPE_VIDEO_DECODE, D3D12_COMMAND_LIST_FLAG_NONE,
            IID_PPV_ARGS(&decodeList))) && SUCCEEDED(decodeList->QueryInterface(IID_PPV_ARGS(&v.decodeList))) &&
        SUCCEEDED(v.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&v.directAllocator))) &&
        SUCCEEDED(v.device->CreateCommandList1(0, D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_FLAG_NONE,
            IID_PPV_ARGS(&v.directList))) &&
        SUCCEEDED(v.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&v.fence)));
    release(decodeList);
    return made ? PrStatus_Ok : PrStatus_NotSupported;
}

} // namespace

PrStatus mediaD3d12VideoDecoderCreate(const PrMediaTrackInfo* track, PrGpuDevice* device,
        PrMediaSampleDecoder* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrGpuNativeDevice native = prGpuDeviceNative(device);
    bool h264 = prStringStartsWith(track->codec, "avc1") || prStringStartsWith(track->codec, "avc3");
    if (native.kind != PrGpuNativeDeviceKind_D3d12 || !h264)
        return PrStatus_NotSupported;
    PrMediaH264Config config{};
    if (!prMediaH264ConfigParse(track->config, &config))
        return PrStatus_InvalidData;
    // The decoder is made for the sequence of the record's first sequence parameter set.
    PrByteView sets[1];
    PrMediaH264Sps sps{};
    if (prMediaH264ConfigParameterSets(track->config, sets, 1) == 0 ||
            prMediaH264SpsParse(sets[0], &sps) != PrStatus_Ok)
        return PrStatus_NotSupported;

    D3d12Video* v = allocZeroed<D3d12Video>();
    v->destroyFn = videoDestroy;
    v->decodeFn = videoDecode;
    v->flushFn = videoFlush;
    v->gpu = device;
    v->direct = static_cast<ID3D12CommandQueue*>(native.d3d12.queue);
    v->lengthSize = config.lengthSize;
    v->h264 = prMediaH264DecoderCreate();
    ID3D12Device* base = static_cast<ID3D12Device*>(native.d3d12.device);
    PrStatus status = PrStatus_NotSupported;
    if (SUCCEEDED(base->QueryInterface(IID_PPV_ARGS(&v->device))) &&
            SUCCEEDED(base->QueryInterface(IID_PPV_ARGS(&v->video))))
        status = prMediaH264DecoderConfigure(v->h264, track->config);
    if (status == PrStatus_Ok)
        status = createDecoder(*v, sps);
    if (status != PrStatus_Ok) {
        videoDestroy(v);
        return status;
    }
    *out = v;
    return PrStatus_Ok;
}

} // namespace pr_impl
