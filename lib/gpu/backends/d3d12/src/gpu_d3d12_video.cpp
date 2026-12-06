// The Direct3D 12 backend's video decoding: Direct3D 12 Video's decoding of H.264, through the DXVA structures of H.264
// (dxva-h264).
//
// The decoder decodes into the decoded picture buffer, an array texture with a slice a slot. Each picture then reaches
// lib/gpu as an output texture of its own, which the decoder adopts: on hardware that keeps its reference pictures
// apart from the pictures that it outputs (D3D12_VIDEO_DECODE_CONFIGURATION_FLAG_REFERENCE_ONLY_ALLOCATIONS_REQUIRED),
// the output that the decode writes, and on other hardware, a copy of the picture's slice that the device's video copy
// queue makes. Every barrier is an enhanced barrier, as lib/gpu's are.
//
// No decode waits for its work. The decoders of a device share its video queues (d3d12VideoQueues), the device's next
// submission waits for the queue that wrote the output (d3d12WaitForVideo), and a block of device work moves the output
// into the layout of shader reads, ahead of any work that reads the picture. An output returns to its pool once lib/gpu
// is done with the picture's texture and the device work that moved it is done. A decoder reuses its command lists and
// bitstreams in turn, and waits only for those of a picture kFrames pictures back.

#include "gpu/backends/d3d12/src/gpu_d3d12_video.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"

#include "gpu/backends/d3d12/src/gpu_d3d12.h"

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

struct D3d12OutputPool;

// An output texture, which the texture of a picture holds.
struct D3d12Output {
    D3d12OutputPool* pool;
    ID3D12Resource* resource;           // held

    // What holds the texture, under the pool's mutex: the picture's texture, and the device work that moves it into the
    // layout of shader reads. The texture returns to its pool once neither does.
    uint32_t holds;
};

// The output textures of a decoder. A picture decodes into an idle texture, or a new one where none is idle, so the
// pool holds as many textures as the pictures that are held at once. The pool outlives its decoder while textures hold
// its outputs, and releases each output that returns after the decoder is gone.
struct D3d12OutputPool {
    PrMutex mutex;
    RawArray<D3d12Output*> idle;
    uint32_t held;                      // the outputs that are out of the pool
    bool closed;                        // the decoder is gone
};

void outputDestroy(D3d12Output* output) {
    output->resource->Release();
    prMemoryFree(output);
}

void poolFree(D3d12OutputPool* pool) {
    pool->idle.reset();
    prMutexReset(&pool->mutex);
    prMemoryFree(pool);
}

// Drops a hold on an output, which returns to its pool once nothing holds it, or with a null resource, gives back an
// output that the pool counted out and that was never made.
void outputDrop(D3d12OutputPool* pool, D3d12Output* PR_NULLABLE output) {
    prMutexLock(&pool->mutex);
    if (output != nullptr && --output->holds != 0) {
        prMutexUnlock(&pool->mutex);
        return;
    }
    --pool->held;
    bool closed = pool->closed;
    bool last = closed && pool->held == 0;
    if (!closed && output != nullptr)
        pool->idle.push(output);
    prMutexUnlock(&pool->mutex);
    if (closed && output != nullptr)
        outputDestroy(output);
    if (last)
        poolFree(pool);
}

// Drops the texture's hold, as lib/gpu does once it is done with the picture's texture.
void outputReleased(void* PR_NULLABLE context) {
    D3d12Output* output = static_cast<D3d12Output*>(context);
    outputDrop(output->pool, output);
}

// Drops the hold of the device work that moved the output, once it is done or cancelled.
void outputMoved(void* PR_NULLABLE context, PrGpuOutcome, double) {
    D3d12Output* output = static_cast<D3d12Output*>(context);
    outputDrop(output->pool, output);
}

// Releases the pool's idle outputs as its decoder goes, and frees the pool once no output is out.
void poolClose(D3d12OutputPool* pool) {
    prMutexLock(&pool->mutex);
    pool->closed = true;
    // The pool gives up its idle outputs, which a raw array does by copying its bytes.
    RawArray<D3d12Output*> idle = pool->idle;
    pool->idle = RawArray<D3d12Output*>{};
    bool last = pool->held == 0;
    prMutexUnlock(&pool->mutex);
    for (D3d12Output* output : idle)
        outputDestroy(output);
    idle.reset();
    if (last)
        poolFree(pool);
}

// Returns the status of a failed call: Lost where the device was removed, Limit where memory ran out, and InvalidData
// for a call that the driver refused for what the picture holds.
PrStatus statusOf(HRESULT result) {
    switch (result) {
        case DXGI_ERROR_DEVICE_REMOVED:
        case DXGI_ERROR_DEVICE_RESET:
        case DXGI_ERROR_DEVICE_HUNG: return PrStatus_Lost;
        case E_OUTOFMEMORY: return PrStatus_Limit;
        default: return PrStatus_InvalidData;
    }
}

// The pictures in flight whose command lists and bitstreams a decoder keeps apart.
constexpr uint32_t kFrames = 8;

// A picture's command lists and bitstream, which the decoder reuses once the video queues' fences reach `decoded` and
// `copied`.
struct D3d12Frame {
    ID3D12CommandAllocator* decodeAllocator;           // held
    ID3D12VideoDecodeCommandList3* decodeList;         // held
    ID3D12CommandAllocator* PR_NULLABLE copyAllocator; // held, where the decoder copies pictures out of their slots
    ID3D12GraphicsCommandList7* PR_NULLABLE copyList;  // held
    ID3D12Resource* PR_NULLABLE bitstream;             // in upload memory, held
    UINT64 bitstreamSize;
    uint64_t decoded;
    uint64_t copied;
};

struct D3d12Video : PrGpuVideoDecoder {
    ID3D12Device10* d3d12;
    ID3D12VideoDevice* video;
    ID3D12VideoDecoder* decoder;
    ID3D12VideoDecoderHeap* heap;
    D3d12VideoQueues* queues;           // the video queues of the device, which its decoders share

    PrUVec2 coded;                      // of the sequence's pictures
    PrUVec2 allocated;                  // of the textures that hold them, as the hardware aligns them
    uint32_t slots;
    bool referenceOnly;                 // the hardware outputs each picture apart from its reference picture
    UINT feedback;                      // StatusReportFeedbackNumber of the last picture

    ID3D12Resource* references;         // the decoded picture buffer, a slice a slot
    D3d12OutputPool* outputs;
    D3d12Frame frames[kFrames];
    uint32_t nextFrame;
    uint64_t decoded;                   // the values of the video queues' fences at the end of the decoder's last work
    uint64_t copied;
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
    if (FAILED(v.d3d12->CreateCommittedResource3(&heap, D3D12_HEAP_FLAG_NONE, &desc, layout, nullptr, nullptr, 0, nullptr,
            IID_PPV_ARGS(&texture))))
        return nullptr;
    return texture;
}

// Makes a frame's bitstream buffer hold at least `size` bytes.
bool reserveBitstream(D3d12Video& v, D3d12Frame& f, UINT64 size) {
    if (f.bitstreamSize >= size)
        return true;
    release(f.bitstream);
    f.bitstreamSize = 0;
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
    if (FAILED(v.d3d12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr, IID_PPV_ARGS(&f.bitstream))))
        return false;
    f.bitstreamSize = reserved;
    return true;
}

// Waits until `fence` reaches `value`.
PrStatus waitFence(D3d12Video& v, ID3D12Fence* fence, uint64_t value) {
    if (value == 0 || fence->GetCompletedValue() >= value)
        return PrStatus_Ok;
    // A null event waits until the fence reaches the value.
    HRESULT result = fence->SetEventOnCompletion(value, nullptr);
    if (SUCCEEDED(result))
        result = v.d3d12->GetDeviceRemovedReason();
    return SUCCEEDED(result) ? PrStatus_Ok : statusOf(result);
}

// Takes the next frame, once the work of the picture that last used it is done.
PrStatus frameTake(D3d12Video& v, D3d12Frame** out) {
    D3d12Frame& f = v.frames[v.nextFrame];
    PrStatus status = waitFence(v, v.queues->decoded, f.decoded);
    if (status == PrStatus_Ok)
        status = waitFence(v, v.queues->copied, f.copied);
    if (status != PrStatus_Ok)
        return status;
    v.nextFrame = (v.nextFrame + 1) % kFrames;
    *out = &f;
    return PrStatus_Ok;
}

// Fills the picture parameters of DXVA (dxva-h264 4.0).
void pictureParameters(D3d12Video& v, const PrGpuH264Picture& picture, DXVA_PicParams_H264* out) {
    const PrGpuH264Sps& s = *picture.sps;
    const PrGpuH264Pps& p = *picture.pps;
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
    pp.IntraPicFlag = picture.intra;
    pp.bit_depth_luma_minus8 = UCHAR(s.bitDepthLuma - 8);
    pp.bit_depth_chroma_minus8 = UCHAR(s.bitDepthChroma - 8);
    // The value that drivers take for the short format of slices.
    pp.Reserved16Bits = 3;
    pp.StatusReportFeedbackNumber = ++v.feedback;
    for (uint32_t i = 0; i < 16; ++i)
        pp.RefFrameList[i].bPicEntry = 0xff;
    for (uint32_t i = 0; i < picture.referenceCount; ++i) {
        const PrGpuH264Reference& r = picture.references[i];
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
    pp.frame_num = USHORT(picture.frameNum);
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

// Records the copy of the picture in slot `slot` of the decoded picture buffer into `output`, which it leaves in the
// common layout. The output holds a picture that lib/gpu is done with, or nothing, so the copy discards it.
HRESULT recordCopy(D3d12Video& v, D3d12Frame& f, uint32_t slot, ID3D12Resource* output) {
    f.copyAllocator->Reset();
    f.copyList->Reset(f.copyAllocator, nullptr);
    D3D12_TEXTURE_BARRIER toCopy = textureBarrier(output, 0, 1, D3D12_BARRIER_LAYOUT_UNDEFINED,
        D3D12_BARRIER_LAYOUT_COMMON, D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_NO_ACCESS,
        D3D12_BARRIER_ACCESS_COPY_DEST);
    D3D12_BARRIER_GROUP group = textureGroup(&toCopy, 1);
    f.copyList->Barrier(1, &group);
    for (UINT plane = 0; plane < 2; ++plane) {
        D3D12_TEXTURE_COPY_LOCATION to{};
        to.pResource = output;
        to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        to.SubresourceIndex = plane;
        D3D12_TEXTURE_COPY_LOCATION from{};
        from.pResource = v.references;
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.SubresourceIndex = slot + plane * v.slots;
        f.copyList->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    }
    return f.copyList->Close();
}

// Records and submits the decode of `picture` into its slot and the output texture `output`, with frame `f`, and the
// copy into the output where the decode writes the slot alone. The output then rests in the common layout, once the
// fence that it writes to `*fence` reaches `*value`.
PrStatus decodePicture(D3d12Video& v, const PrGpuH264Picture& picture, ID3D12Resource* output, D3d12Frame& f,
        ID3D12Fence** fence, uint64_t* value) {
    // DXVA takes a bitstream of whole blocks of 128 bytes, padded with zeros.
    UINT64 size = alignUp(UINT64(picture.bitstream.size), UINT64(128));
    if (!reserveBitstream(v, f, size))
        return PrStatus_Limit;
    void* mapped = nullptr;
    D3D12_RANGE none{0, 0};
    HRESULT mappedResult = f.bitstream->Map(0, &none, &mapped);
    if (FAILED(mappedResult))
        return statusOf(mappedResult);
    prMemCopy(mapped, picture.bitstream.data, picture.bitstream.size);
    prMemZero(static_cast<uint8_t*>(mapped) + picture.bitstream.size, size_t(size - picture.bitstream.size));
    f.bitstream->Unmap(0, nullptr);

    DXVA_PicParams_H264 parameters;
    pictureParameters(v, picture, &parameters);
    DXVA_Qmatrix_H264 matrices{};
    PrGpuH264ScalingLists lists;
    prGpuH264ScalingListsResolve(picture.sps, picture.pps, &lists);
    prMemCopy(matrices.bScalingLists4x4, lists.list4x4, sizeof(matrices.bScalingLists4x4));
    prMemCopy(matrices.bScalingLists8x8[0], lists.list8x8[0], 64);
    prMemCopy(matrices.bScalingLists8x8[1], lists.list8x8[1], 64);
    RawArray<DXVA_Slice_H264_Short> slices;
    for (uint32_t i = 0; i < picture.sliceCount; ++i) {
        uint32_t end = i + 1 < picture.sliceCount ? picture.sliceOffsets[i + 1] : uint32_t(picture.bitstream.size);
        slices.push(DXVA_Slice_H264_Short{picture.sliceOffsets[i], end - picture.sliceOffsets[i], 0});
    }

    // Each slot of the buffer is a slice of the array of references.
    ID3D12Resource* textures[kPrGpuH264MaxReferences + 1];
    UINT subresources[kPrGpuH264MaxReferences + 1];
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
    input.CompressedBitstream = D3D12_VIDEO_DECODE_COMPRESSED_BITSTREAM{f.bitstream, 0, size};
    input.pHeap = v.heap;

    // Hardware that outputs apart from its references writes the output too; other hardware writes the picture into its
    // slot, which the copy queue copies out.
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

    D3D12_TEXTURE_BARRIER into[kPrGpuH264MaxReferences + 2];
    D3D12_TEXTURE_BARRIER back[kPrGpuH264MaxReferences + 2];
    UINT count = 0;
    for (uint32_t i = 0; i < picture.referenceCount; ++i) {
        const PrGpuH264Reference& r = picture.references[i];
        if (r.nonExisting)
            continue;
        into[count] = intoDecode(v.references, r.slot, false);
        back[count++] = outOfDecode(v.references, r.slot, false);
    }
    into[count] = intoDecode(v.references, picture.slot, true);
    back[count++] = outOfDecode(v.references, picture.slot, true);
    if (v.referenceOnly) {
        // The output holds a picture that lib/gpu is done with, or nothing, so the decode discards it.
        into[count] = intoDecode(output, 0, true);
        into[count].LayoutBefore = D3D12_BARRIER_LAYOUT_UNDEFINED;
        back[count++] = outOfDecode(output, 0, true);
    }
    D3D12_BARRIER_GROUP intoGroup = textureGroup(into, count);
    D3D12_BARRIER_GROUP backGroup = textureGroup(back, count);
    f.decodeAllocator->Reset();
    f.decodeList->Reset(f.decodeAllocator);
    f.decodeList->Barrier(1, &intoGroup);
    f.decodeList->DecodeFrame(v.decoder, &outputArgs, &input);
    f.decodeList->Barrier(1, &backGroup);
    // A driver that refuses what the commands decode fails their recording.
    HRESULT closed = f.decodeList->Close();
    slices.reset();
    if (FAILED(closed))
        return statusOf(closed);
    if (!v.referenceOnly) {
        closed = recordCopy(v, f, picture.slot, output);
        if (FAILED(closed))
            return statusOf(closed);
    }

    // The submissions of the device's decoders signal the queues' fences in the order that they take their values. A
    // decode waits for the copies before it, as it may write the slot of a picture that a copy reads.
    D3d12VideoQueues& q = *v.queues;
    prMutexLock(&q.lock);
    if (!v.referenceOnly && q.copyIssued != 0)
        q.decode->Wait(q.copied, q.copyIssued);
    ID3D12CommandList* decodeLists[1] = {f.decodeList};
    q.decode->ExecuteCommandLists(1, decodeLists);
    HRESULT result = q.decode->Signal(q.decoded, q.decodeIssued + 1);
    if (SUCCEEDED(result))
        f.decoded = ++q.decodeIssued;
    if (SUCCEEDED(result) && !v.referenceOnly) {
        q.copy->Wait(q.decoded, f.decoded);
        ID3D12CommandList* copyLists[1] = {f.copyList};
        q.copy->ExecuteCommandLists(1, copyLists);
        result = q.copy->Signal(q.copied, q.copyIssued + 1);
        if (SUCCEEDED(result))
            f.copied = ++q.copyIssued;
    }
    prMutexUnlock(&q.lock);
    if (FAILED(result))
        return statusOf(result);
    v.decoded = f.decoded;
    v.copied = f.copied != 0 ? f.copied : v.copied;
    *fence = v.referenceOnly ? q.decoded : q.copied;
    *value = v.referenceOnly ? f.decoded : f.copied;
    return PrStatus_Ok;
}

// Records into a block of device work the move of an output from the common layout, which the video queues leave it in,
// into the layout of shader reads. The submission that runs it waits for the queue that wrote the output.
void moveOutput(PrGpuCommands* commands, ID3D12Resource* output) {
    D3D12_TEXTURE_BARRIER shown = textureBarrier(output, 0, 1, D3D12_BARRIER_LAYOUT_COMMON,
        D3D12_BARRIER_LAYOUT_SHADER_RESOURCE, D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_SYNC_ALL,
        D3D12_BARRIER_ACCESS_NO_ACCESS, D3D12_BARRIER_ACCESS_SHADER_RESOURCE);
    D3D12_BARRIER_GROUP group = textureGroup(&shown, 1);
    d3d12CommandList(commands)->Barrier(1, &group);
}

// Takes an idle output of the decoder's pool, or makes one if none is idle.
PrStatus outputTake(D3d12Video& v, D3d12Output** out) {
    D3d12OutputPool* pool = v.outputs;
    D3d12Output* output = nullptr;
    prMutexLock(&pool->mutex);
    if (pool->idle.count != 0) {
        output = pool->idle.last();
        pool->idle.pop();
    }
    ++pool->held;
    prMutexUnlock(&pool->mutex);
    if (output == nullptr) {
        ID3D12Resource* resource = createTexture(v, 1, D3D12_RESOURCE_FLAG_NONE, D3D12_BARRIER_LAYOUT_COMMON);
        if (resource == nullptr) {
            outputDrop(pool, nullptr);
            return PrStatus_Limit;
        }
        output = allocZeroed<D3d12Output>();
        *output = D3d12Output{.pool = pool, .resource = resource};
    }
    // The decoder holds the output until it hands it to the texture and the device work.
    output->holds = 1;
    *out = output;
    return PrStatus_Ok;
}

void releaseFrame(D3d12Frame& f) {
    release(f.decodeList);
    release(f.decodeAllocator);
    release(f.copyList);
    release(f.copyAllocator);
    release(f.bitstream);
}

void videoDestroy(PrGpuVideoDecoder* decoder) {
    D3d12Video* v = static_cast<D3d12Video*>(decoder);
    // The decoder's work goes once it is done. The outputs that pictures hold stay with their pool.
    if (v->queues != nullptr) {
        waitFence(*v, v->queues->decoded, v->decoded);
        waitFence(*v, v->queues->copied, v->copied);
    }
    if (v->outputs != nullptr)
        poolClose(v->outputs);
    for (D3d12Frame& f : v->frames)
        releaseFrame(f);
    release(v->references);
    release(v->heap);
    release(v->decoder);
    release(v->video);
    release(v->d3d12);
    prMemoryFree(v);
}

PrStatus decodeH264(PrGpuVideoDecoder* decoder, const PrGpuH264Picture* picture, PrGpuTexture* out) {
    D3d12Video& v = *static_cast<D3d12Video*>(decoder);
    // A sequence of another extent, or of fields, needs a decoder of its own.
    const PrGpuH264Sps& sps = *picture->sps;
    PrUVec2 coded{uint32_t(sps.picWidthInMbs) * 16, uint32_t(sps.picHeightInMapUnits) * 16};
    if (coded.x != v.coded.x || coded.y != v.coded.y || !sps.frameMbsOnly || picture->slot >= v.slots)
        return PrStatus_NotSupported;
    D3d12Frame* frame = nullptr;
    PrStatus status = frameTake(v, &frame);
    if (status != PrStatus_Ok)
        return status;
    D3d12Output* output = nullptr;
    status = outputTake(v, &output);
    if (status != PrStatus_Ok)
        return status;
    ID3D12Fence* fence = nullptr;
    uint64_t value = 0;
    status = decodePicture(v, *picture, output->resource, *frame, &fence, &value);
    if (status != PrStatus_Ok) {
        outputDrop(v.outputs, output);
        return status;
    }

    // The device's next submission waits for the queue that wrote the output, and runs the device work that moves it
    // ahead of any work that reads the picture. The texture and the device work each hold the output.
    d3d12WaitForVideo(v.device, fence, value);
    output->holds = 2;
    PrGpuCommands* commands = prGpuCommandsBeginDeviceWork(v.device);
    if (commands != nullptr) {
        moveOutput(commands, output->resource);
        prGpuCommandsOnDone(commands, outputMoved, output);
        prGpuCommandsEndDeviceWork(commands);
    } else {
        outputDrop(v.outputs, output);
    }
    // The device takes its own reference to the texture, and the pool keeps its own.
    PrGpuNativeTexture native{.kind = PrGpuNativeTextureKind_D3d12, .d3d12 = output->resource};
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Gbr8Biplanar420, v.allocated, PrGpuTextureUsageFlag_Sampled);
    status = prGpuTextureAdopt(v.device, &native, &desc, outputReleased, output, out);
    if (status != PrStatus_Ok)
        outputDrop(v.outputs, output);
    return status;
}

// Creates a frame's command lists: the decode's, and where the decoder copies pictures out of their slots, the copy's.
bool createFrame(D3d12Video& v, D3d12Frame& f) {
    ID3D12VideoDecodeCommandList* decodeList = nullptr;
    bool made = SUCCEEDED(v.d3d12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_VIDEO_DECODE,
        IID_PPV_ARGS(&f.decodeAllocator))) &&
        SUCCEEDED(v.d3d12->CreateCommandList1(0, D3D12_COMMAND_LIST_TYPE_VIDEO_DECODE, D3D12_COMMAND_LIST_FLAG_NONE,
            IID_PPV_ARGS(&decodeList))) && SUCCEEDED(decodeList->QueryInterface(IID_PPV_ARGS(&f.decodeList)));
    release(decodeList);
    if (made && !v.referenceOnly) {
        made = SUCCEEDED(v.d3d12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY, IID_PPV_ARGS(&f.copyAllocator))) &&
            SUCCEEDED(v.d3d12->CreateCommandList1(0, D3D12_COMMAND_LIST_TYPE_COPY, D3D12_COMMAND_LIST_FLAG_NONE,
                IID_PPV_ARGS(&f.copyList)));
    }
    return made;
}

// Creates the decoder, its heap and what each decode records with, for the sequence of `sps`.
PrStatus createDecoder(D3d12Video& v, const PrGpuVideoDecoderDesc& desc) {
    const PrGpuVideoProfile& profile = desc.profile;
    if (profile.codec != PrGpuVideoCodec_H264 || profile.chromaFormatIdc != 1 || profile.bitDepth != 8)
        return PrStatus_NotSupported;
    v.coded = desc.extent;
    v.slots = desc.slots;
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

    for (D3d12Frame& f : v.frames) {
        if (!createFrame(v, f))
            return PrStatus_Limit;
    }
    return PrStatus_Ok;
}

} // namespace

PrStatus d3d12VideoDecoderCreate(PrGpuDevice* device, const PrGpuVideoDecoderDesc* desc,
        PrGpuVideoDecoder* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (desc->profile.codec != PrGpuVideoCodec_H264)
        return PrStatus_NotSupported;
    PrGpuNativeDevice native = prGpuDeviceNative(device);
    D3d12Video* v = allocZeroed<D3d12Video>();
    v->device = device;
    v->destroyFn = videoDestroy;
    v->decodeH264Fn = decodeH264;
    v->queues = d3d12VideoQueues(device);
    v->outputs = allocZeroed<D3d12OutputPool>();
    prMutexInit(&v->outputs->mutex);
    ID3D12Device* base = static_cast<ID3D12Device*>(native.d3d12.device);
    PrStatus status = PrStatus_NotSupported;
    if (v->queues != nullptr && SUCCEEDED(base->QueryInterface(IID_PPV_ARGS(&v->d3d12))) &&
            SUCCEEDED(base->QueryInterface(IID_PPV_ARGS(&v->video))))
        status = createDecoder(*v, *desc);
    if (status != PrStatus_Ok) {
        videoDestroy(v);
        return status;
    }
    *out = v;
    return PrStatus_Ok;
}

} // namespace pr_impl
