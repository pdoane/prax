// The Direct3D 12 backend's video decoding: Direct3D 12 Video's decoding of H.264 and H.265, through the DXVA
// structures of each (dxva-h264, dxva-hevc).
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

// The most reference pictures of a picture of any codec, and slots of its buffer.
constexpr uint32_t kMaxReferences = 16;

struct D3d12Video : PrGpuVideoDecoder {
    ID3D12Device10* d3d12;
    ID3D12VideoDevice* video;
    ID3D12VideoDecoder* decoder;
    ID3D12VideoDecoderHeap* heap;
    D3d12VideoQueues* queues;           // the video queues of the device, which its decoders share

    PrGpuVideoCodec codec;
    PrUVec2 coded;                      // of the sequence's pictures
    PrUVec2 allocated;                  // of the textures that hold them, as the hardware aligns them
    DXGI_FORMAT format;                 // of the pictures: NV12 for 8 bits, and P010 for 10
    PrGpuFormat gpuFormat;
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
    desc.Format = v.format;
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

// What a codec gives the decode of a picture: its slices, the slot that it decodes into, the slots of the reference
// pictures that it predicts from, and the codec's DXVA arguments.
struct D3d12Picture {
    PrByteView bitstream;
    uint8_t slot;
    uint32_t referenceCount;
    uint8_t referenceSlots[kMaxReferences];
    UINT argumentCount;
    D3D12_VIDEO_DECODE_FRAME_ARGUMENT arguments[3];
};

// Records and submits the decode of `picture` into its slot and the output texture `output`, with frame `f`, and the
// copy into the output where the decode writes the slot alone. The output then rests in the common layout, once the
// fence that it writes to `*fence` reaches `*value`.
PrStatus decodePicture(D3d12Video& v, const D3d12Picture& picture, ID3D12Resource* output, D3d12Frame& f,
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

    // Each slot of the buffer is a slice of the array of references.
    ID3D12Resource* textures[kMaxReferences + 1];
    UINT subresources[kMaxReferences + 1];
    for (uint32_t i = 0; i < v.slots; ++i) {
        textures[i] = v.references;
        subresources[i] = i;
    }
    D3D12_VIDEO_DECODE_INPUT_STREAM_ARGUMENTS input{};
    input.NumFrameArguments = picture.argumentCount;
    for (UINT i = 0; i < picture.argumentCount; ++i)
        input.FrameArguments[i] = picture.arguments[i];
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

    D3D12_TEXTURE_BARRIER into[kMaxReferences + 2];
    D3D12_TEXTURE_BARRIER back[kMaxReferences + 2];
    UINT count = 0;
    for (uint32_t i = 0; i < picture.referenceCount; ++i) {
        into[count] = intoDecode(v.references, picture.referenceSlots[i], false);
        back[count++] = outOfDecode(v.references, picture.referenceSlots[i], false);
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

// Decodes `picture` with a frame and an output of the decoder's, and adopts the output as the picture's texture.
PrStatus decodeAndAdopt(D3d12Video& v, const D3d12Picture& picture, PrGpuTexture* out) {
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
    status = decodePicture(v, picture, output->resource, *frame, &fence, &value);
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
    PrGpuTextureDesc desc = prGpuTextureDesc2d(v.gpuFormat, v.allocated, PrGpuTextureUsageFlag_Sampled);
    status = prGpuTextureAdopt(v.device, &native, &desc, outputReleased, output, out);
    if (status != PrStatus_Ok)
        outputDrop(v.outputs, output);
    return status;
}

PrStatus decodeH264(PrGpuVideoDecoder* decoder, const PrGpuH264Picture* picture, PrGpuTexture* out) {
    D3d12Video& v = *static_cast<D3d12Video*>(decoder);
    // A sequence of another extent, or of fields, needs a decoder of its own.
    const PrGpuH264Sps& sps = *picture->sps;
    PrUVec2 coded{uint32_t(sps.picWidthInMbs) * 16, uint32_t(sps.picHeightInMapUnits) * 16};
    if (coded.x != v.coded.x || coded.y != v.coded.y || !sps.frameMbsOnly || picture->slot >= v.slots)
        return PrStatus_NotSupported;
    DXVA_PicParams_H264 parameters;
    pictureParameters(v, *picture, &parameters);
    DXVA_Qmatrix_H264 matrices{};
    PrGpuH264ScalingLists lists;
    prGpuH264ScalingListsResolve(picture->sps, picture->pps, &lists);
    prMemCopy(matrices.bScalingLists4x4, lists.list4x4, sizeof(matrices.bScalingLists4x4));
    prMemCopy(matrices.bScalingLists8x8[0], lists.list8x8[0], 64);
    prMemCopy(matrices.bScalingLists8x8[1], lists.list8x8[1], 64);
    RawArray<DXVA_Slice_H264_Short> slices;
    for (uint32_t i = 0; i < picture->sliceCount; ++i) {
        uint32_t end = i + 1 < picture->sliceCount ? picture->sliceOffsets[i + 1] : uint32_t(picture->bitstream.size);
        slices.push(DXVA_Slice_H264_Short{picture->sliceOffsets[i], end - picture->sliceOffsets[i], 0});
    }
    D3d12Picture p{
        .bitstream = picture->bitstream,
        .slot = picture->slot,
        .argumentCount = 3,
        .arguments = {
            {D3D12_VIDEO_DECODE_ARGUMENT_TYPE_PICTURE_PARAMETERS, sizeof(parameters), &parameters},
            {D3D12_VIDEO_DECODE_ARGUMENT_TYPE_INVERSE_QUANTIZATION_MATRIX, sizeof(matrices), &matrices},
            {
                D3D12_VIDEO_DECODE_ARGUMENT_TYPE_SLICE_CONTROL,
                UINT(sizeof(DXVA_Slice_H264_Short) * slices.count), slices.data,
            },
        },
    };
    // A frame that a gap left out holds nothing that the decode reads.
    for (uint32_t i = 0; i < picture->referenceCount; ++i) {
        if (!picture->references[i].nonExisting)
            p.referenceSlots[p.referenceCount++] = picture->references[i].slot;
    }
    PrStatus status = decodeAndAdopt(v, p, out);
    slices.reset();
    return status;
}

// Fills the picture parameters of DXVA's H.265 (dxva-hevc 4.0). The reference picture sets index RefPicList, which
// holds the picture's reference pictures in the order of `picture`.
void pictureParameters265(D3d12Video& v, const PrGpuH265Picture& picture, DXVA_PicParams_HEVC* out) {
    const PrGpuH265Sps& s = *picture.sps;
    const PrGpuH265Pps& p = *picture.pps;
    DXVA_PicParams_HEVC& pp = *out;
    pp = DXVA_PicParams_HEVC{};
    uint32_t minCb = 1u << s.log2MinLumaCodingBlockSize;
    pp.PicWidthInMinCbsY = USHORT(s.picWidthInLumaSamples / minCb);
    pp.PicHeightInMinCbsY = USHORT(s.picHeightInLumaSamples / minCb);
    pp.chroma_format_idc = USHORT(s.chromaFormatIdc & 3);
    pp.separate_colour_plane_flag = s.separateColourPlane;
    pp.bit_depth_luma_minus8 = USHORT(s.bitDepthLuma - 8);
    pp.bit_depth_chroma_minus8 = USHORT(s.bitDepthChroma - 8);
    pp.log2_max_pic_order_cnt_lsb_minus4 = USHORT(s.log2MaxPicOrderCntLsb - 4);
    pp.NoPicReorderingFlag = s.decPicBufMgr.maxNumReorderPics[s.maxSubLayers - 1] == 0;
    pp.NoBiPredFlag = 0;
    pp.CurrPic.Index7Bits = UCHAR(picture.slot & 0x7f);
    pp.sps_max_dec_pic_buffering_minus1 = UCHAR(s.decPicBufMgr.maxDecPicBuffering[s.maxSubLayers - 1] - 1);
    pp.log2_min_luma_coding_block_size_minus3 = UCHAR(s.log2MinLumaCodingBlockSize - 3);
    pp.log2_diff_max_min_luma_coding_block_size = s.log2DiffMaxMinLumaCodingBlockSize;
    pp.log2_min_transform_block_size_minus2 = UCHAR(s.log2MinLumaTransformBlockSize - 2);
    pp.log2_diff_max_min_transform_block_size = s.log2DiffMaxMinLumaTransformBlockSize;
    pp.max_transform_hierarchy_depth_inter = s.maxTransformHierarchyDepthInter;
    pp.max_transform_hierarchy_depth_intra = s.maxTransformHierarchyDepthIntra;
    pp.num_short_term_ref_pic_sets = s.numShortTermRefPicSets;
    pp.num_long_term_ref_pics_sps = s.numLongTermRefPicsSps;
    pp.num_ref_idx_l0_default_active_minus1 = UCHAR(p.numRefIdxL0DefaultActive - 1);
    pp.num_ref_idx_l1_default_active_minus1 = UCHAR(p.numRefIdxL1DefaultActive - 1);
    pp.init_qp_minus26 = CHAR(p.initQpMinus26);
    pp.ucNumDeltaPocsOfRefRpsIdx = picture.numDeltaPocsOfRefRpsIdx;
    pp.wNumBitsForShortTermRPSInSlice = picture.numBitsForShortTermRefPicSetInSlice;

    pp.scaling_list_enabled_flag = s.scalingListEnabled;
    pp.amp_enabled_flag = s.ampEnabled;
    pp.sample_adaptive_offset_enabled_flag = s.sampleAdaptiveOffsetEnabled;
    pp.pcm_enabled_flag = s.pcmEnabled;
    if (s.pcmEnabled) {
        pp.pcm_sample_bit_depth_luma_minus1 = UINT32(s.pcmSampleBitDepthLuma - 1);
        pp.pcm_sample_bit_depth_chroma_minus1 = UINT32(s.pcmSampleBitDepthChroma - 1);
        pp.log2_min_pcm_luma_coding_block_size_minus3 = UINT32(s.log2MinPcmLumaCodingBlockSize - 3);
        pp.log2_diff_max_min_pcm_luma_coding_block_size = s.log2DiffMaxMinPcmLumaCodingBlockSize;
    }
    pp.pcm_loop_filter_disabled_flag = s.pcmLoopFilterDisabled;
    pp.long_term_ref_pics_present_flag = s.longTermRefPicsPresent;
    pp.sps_temporal_mvp_enabled_flag = s.temporalMvpEnabled;
    pp.strong_intra_smoothing_enabled_flag = s.strongIntraSmoothingEnabled;
    pp.dependent_slice_segments_enabled_flag = p.dependentSliceSegmentsEnabled;
    pp.output_flag_present_flag = p.outputFlagPresent;
    pp.num_extra_slice_header_bits = p.numExtraSliceHeaderBits;
    pp.sign_data_hiding_enabled_flag = p.signDataHidingEnabled;
    pp.cabac_init_present_flag = p.cabacInitPresent;

    pp.constrained_intra_pred_flag = p.constrainedIntraPred;
    pp.transform_skip_enabled_flag = p.transformSkipEnabled;
    pp.cu_qp_delta_enabled_flag = p.cuQpDeltaEnabled;
    pp.pps_slice_chroma_qp_offsets_present_flag = p.sliceChromaQpOffsetsPresent;
    pp.weighted_pred_flag = p.weightedPred;
    pp.weighted_bipred_flag = p.weightedBipred;
    pp.transquant_bypass_enabled_flag = p.transquantBypassEnabled;
    pp.tiles_enabled_flag = p.tilesEnabled;
    pp.entropy_coding_sync_enabled_flag = p.entropyCodingSyncEnabled;
    pp.uniform_spacing_flag = p.uniformSpacing;
    pp.loop_filter_across_tiles_enabled_flag = p.loopFilterAcrossTilesEnabled;
    pp.pps_loop_filter_across_slices_enabled_flag = p.loopFilterAcrossSlicesEnabled;
    pp.deblocking_filter_override_enabled_flag = p.deblockingFilterOverrideEnabled;
    pp.pps_deblocking_filter_disabled_flag = p.deblockingFilterDisabled;
    pp.lists_modification_present_flag = p.listsModificationPresent;
    pp.slice_segment_header_extension_present_flag = p.sliceSegmentHeaderExtensionPresent;
    pp.IrapPicFlag = picture.irap;
    pp.IdrPicFlag = picture.idr;
    pp.IntraPicFlag = picture.intra;

    pp.pps_cb_qp_offset = CHAR(p.cbQpOffset);
    pp.pps_cr_qp_offset = CHAR(p.crQpOffset);
    if (p.tilesEnabled) {
        pp.num_tile_columns_minus1 = UCHAR(p.numTileColumns - 1);
        pp.num_tile_rows_minus1 = UCHAR(p.numTileRows - 1);
        if (!p.uniformSpacing) {
            for (uint32_t i = 0; i + 1 < p.numTileColumns && i < 19; ++i)
                pp.column_width_minus1[i] = USHORT(p.columnWidth[i] - 1);
            for (uint32_t i = 0; i + 1 < p.numTileRows && i < 21; ++i)
                pp.row_height_minus1[i] = USHORT(p.rowHeight[i] - 1);
        }
    }
    pp.diff_cu_qp_delta_depth = p.diffCuQpDeltaDepth;
    pp.pps_beta_offset_div2 = CHAR(p.betaOffsetDiv2);
    pp.pps_tc_offset_div2 = CHAR(p.tcOffsetDiv2);
    pp.log2_parallel_merge_level_minus2 = UCHAR(p.log2ParallelMergeLevel - 2);
    pp.CurrPicOrderCntVal = picture.picOrderCnt;
    for (uint32_t i = 0; i < 15; ++i)
        pp.RefPicList[i].bPicEntry = 0xff;
    for (uint32_t i = 0; i < picture.referenceCount; ++i) {
        const PrGpuH265Reference& r = picture.references[i];
        pp.RefPicList[i].Index7Bits = UCHAR(r.slot & 0x7f);
        pp.RefPicList[i].AssociatedFlag = r.longTerm;
        pp.PicOrderCntValList[i] = r.picOrderCnt;
    }
    for (uint32_t i = 0; i < 8; ++i) {
        pp.RefPicSetStCurrBefore[i] = picture.stCurrBefore[i];
        pp.RefPicSetStCurrAfter[i] = picture.stCurrAfter[i];
        pp.RefPicSetLtCurr[i] = picture.ltCurr[i];
    }
    pp.StatusReportFeedbackNumber = ++v.feedback;
}

PrStatus decodeH265(PrGpuVideoDecoder* decoder, const PrGpuH265Picture* picture, PrGpuTexture* out) {
    D3d12Video& v = *static_cast<D3d12Video*>(decoder);
    // A sequence of another extent needs a decoder of its own.
    const PrGpuH265Sps& sps = *picture->sps;
    if (sps.picWidthInLumaSamples != v.coded.x || sps.picHeightInLumaSamples != v.coded.y || picture->slot >= v.slots)
        return PrStatus_NotSupported;
    DXVA_PicParams_HEVC parameters;
    pictureParameters265(v, *picture, &parameters);
    // The matrices are the picture set's lists where it has them, and otherwise the sequence's, which are the defaults
    // where the sequence codes none.
    DXVA_Qmatrix_HEVC matrices{};
    const PrGpuH265ScalingLists& lists =
        picture->pps->scalingListDataPresent ? picture->pps->scalingLists : sps.scalingLists;
    prMemCopy(matrices.ucScalingLists0, lists.list4x4, sizeof(matrices.ucScalingLists0));
    prMemCopy(matrices.ucScalingLists1, lists.list8x8, sizeof(matrices.ucScalingLists1));
    prMemCopy(matrices.ucScalingLists2, lists.list16x16, sizeof(matrices.ucScalingLists2));
    prMemCopy(matrices.ucScalingLists3, lists.list32x32, sizeof(matrices.ucScalingLists3));
    prMemCopy(matrices.ucScalingListDCCoefSizeID2, lists.dc16x16, sizeof(matrices.ucScalingListDCCoefSizeID2));
    prMemCopy(matrices.ucScalingListDCCoefSizeID3, lists.dc32x32, sizeof(matrices.ucScalingListDCCoefSizeID3));
    RawArray<DXVA_Slice_HEVC_Short> slices;
    for (uint32_t i = 0; i < picture->sliceCount; ++i) {
        uint32_t end = i + 1 < picture->sliceCount ? picture->sliceOffsets[i + 1] : uint32_t(picture->bitstream.size);
        slices.push(DXVA_Slice_HEVC_Short{picture->sliceOffsets[i], end - picture->sliceOffsets[i], 0});
    }
    D3d12Picture p{.bitstream = picture->bitstream, .slot = picture->slot};
    p.arguments[p.argumentCount++] =
        {D3D12_VIDEO_DECODE_ARGUMENT_TYPE_PICTURE_PARAMETERS, sizeof(parameters), &parameters};
    // A sequence without scaling lists takes no matrices.
    if (sps.scalingListEnabled) {
        p.arguments[p.argumentCount++] =
            {D3D12_VIDEO_DECODE_ARGUMENT_TYPE_INVERSE_QUANTIZATION_MATRIX, sizeof(matrices), &matrices};
    }
    p.arguments[p.argumentCount++] = {
        D3D12_VIDEO_DECODE_ARGUMENT_TYPE_SLICE_CONTROL,
        UINT(sizeof(DXVA_Slice_HEVC_Short) * slices.count), slices.data,
    };
    for (uint32_t i = 0; i < picture->referenceCount; ++i)
        p.referenceSlots[p.referenceCount++] = picture->references[i].slot;
    PrStatus status = decodeAndAdopt(v, p, out);
    slices.reset();
    return status;
}

// Returns the log2 of a size of loop restoration unit.
UCHAR log2Of(uint32_t size) {
    UCHAR log2 = 0;
    while (size > 1) {
        size >>= 1;
        ++log2;
    }
    return log2;
}

// Writes DXVA's picture parameters of an AV1 frame (dxva-av1 3.1).
void pictureParametersAv1(const PrGpuAv1Picture& p, DXVA_PicParams_AV1* out) {
    const PrGpuAv1SequenceHeader& s = *p.sequence;
    DXVA_PicParams_AV1& pp = *out;
    pp = DXVA_PicParams_AV1{};
    pp.width = p.upscaledWidth;
    pp.height = p.frameHeight;
    pp.max_width = s.maxFrameWidth;
    pp.max_height = s.maxFrameHeight;
    pp.CurrPicTextureIndex = p.slot;
    pp.superres_denom = p.superresDenom;
    pp.bitdepth = s.bitDepth;
    pp.seq_profile = s.profile;

    // The tiles' extents are in superblocks.
    const PrGpuAv1TileInfo& t = p.tileInfo;
    const uint32_t sbMi = s.use128x128Superblock ? 32 : 16;
    pp.tiles.cols = t.cols;
    pp.tiles.rows = t.rows;
    pp.tiles.context_update_id = t.contextUpdateTileId;
    for (uint32_t i = 0; i < t.cols; ++i)
        pp.tiles.widths[i] = USHORT((t.miColStarts[i + 1] - t.miColStarts[i] + sbMi - 1) / sbMi);
    for (uint32_t i = 0; i < t.rows; ++i)
        pp.tiles.heights[i] = USHORT((t.miRowStarts[i + 1] - t.miRowStarts[i] + sbMi - 1) / sbMi);

    pp.coding.use_128x128_superblock = s.use128x128Superblock;
    pp.coding.intra_edge_filter = s.enableIntraEdgeFilter;
    pp.coding.interintra_compound = s.enableInterintraCompound;
    pp.coding.masked_compound = s.enableMaskedCompound;
    pp.coding.warped_motion = p.allowWarpedMotion;
    pp.coding.dual_filter = s.enableDualFilter;
    pp.coding.jnt_comp = s.enableJntComp;
    pp.coding.screen_content_tools = p.allowScreenContentTools;
    pp.coding.integer_mv = p.forceIntegerMv;
    pp.coding.cdef = s.enableCdef;
    pp.coding.restoration = s.enableRestoration;
    pp.coding.film_grain = s.filmGrainParamsPresent;
    pp.coding.intrabc = p.allowIntrabc;
    pp.coding.high_precision_mv = p.allowHighPrecisionMv;
    pp.coding.switchable_motion_mode = p.isMotionModeSwitchable;
    pp.coding.filter_intra = s.enableFilterIntra;
    pp.coding.disable_frame_end_update_cdf = p.disableFrameEndUpdateCdf;
    pp.coding.disable_cdf_update = p.disableCdfUpdate;
    pp.coding.reference_mode = p.referenceSelect;
    pp.coding.skip_mode = p.skipModePresent;
    pp.coding.reduced_tx_set = p.reducedTxSet;
    pp.coding.superres = p.useSuperres;
    pp.coding.tx_mode = p.txMode;
    pp.coding.use_ref_frame_mvs = p.useRefFrameMvs;
    pp.coding.enable_ref_frame_mvs = s.enableRefFrameMvs;
    pp.coding.reference_frame_update = 1;

    pp.format.frame_type = p.frameType;
    pp.format.show_frame = p.showFrame;
    pp.format.showable_frame = p.showableFrame;
    pp.format.subsampling_x = s.subsamplingX;
    pp.format.subsampling_y = s.subsamplingY;
    pp.format.mono_chrome = s.monoChrome;

    // The reference frames by AV1 slot, and each slot's surface. Intra frames have none.
    pp.primary_ref_frame = p.primaryRefFrame;
    pp.order_hint = p.orderHint;
    pp.order_hint_bits = s.orderHintBits;
    for (uint32_t i = 0; i < uint32_t(kPrGpuAv1RefsPerFrame); ++i) {
        DXVA_PicEntry_AV1& entry = pp.frame_refs[i];
        entry.Index = 0xff;
        const PrGpuAv1GlobalMotion& gm = p.globalMotion[1 + i];     // LAST_FRAME + i
        entry.wminvalid = !gm.valid;
        entry.wmtype = gm.type;
        for (uint32_t j = 0; j < 6; ++j)
            entry.wmmat[j] = gm.params[j];
        if (p.frameIsIntra)
            continue;
        const uint8_t index = p.refFrameIdx[i];
        entry.width = p.references[index].upscaledWidth;
        entry.height = p.references[index].frameHeight;
        entry.Index = index;
    }
    for (uint32_t i = 0; i < uint32_t(kPrGpuAv1NumRefFrames); ++i)
        pp.RefFrameMapTextureIndex[i] = p.references[i].slot;

    const PrGpuAv1LoopFilter& lf = p.loopFilter;
    pp.loop_filter.filter_level[0] = lf.level[0];
    pp.loop_filter.filter_level[1] = lf.level[1];
    pp.loop_filter.filter_level_u = lf.level[2];
    pp.loop_filter.filter_level_v = lf.level[3];
    pp.loop_filter.sharpness_level = lf.sharpness;
    pp.loop_filter.mode_ref_delta_enabled = lf.deltaEnabled;
    pp.loop_filter.mode_ref_delta_update = lf.deltaUpdate;
    pp.loop_filter.delta_lf_multi = p.deltaLfMulti;
    pp.loop_filter.delta_lf_present = p.deltaLfPresent;
    pp.loop_filter.delta_lf_res = p.deltaLfRes;
    for (uint32_t i = 0; i < uint32_t(kPrGpuAv1TotalRefsPerFrame); ++i)
        pp.loop_filter.ref_deltas[i] = CHAR(lf.refDeltas[i]);
    pp.loop_filter.mode_deltas[0] = CHAR(lf.modeDeltas[0]);
    pp.loop_filter.mode_deltas[1] = CHAR(lf.modeDeltas[1]);
    // A frame that restores no plane has units of 256 samples.
    const PrGpuAv1LoopRestoration& lr = p.loopRestoration;
    const bool usesLr = lr.type[0] != 0 || lr.type[1] != 0 || lr.type[2] != 0;
    for (uint32_t plane = 0; plane < 3; ++plane) {
        pp.loop_filter.frame_restoration_type[plane] = lr.type[plane];
        pp.loop_filter.log2_restoration_unit_size[plane] = usesLr ? log2Of(lr.size[plane]) : 8;
    }

    const PrGpuAv1Quantization& q = p.quantization;
    pp.quantization.delta_q_present = p.deltaQPresent;
    pp.quantization.delta_q_res = p.deltaQRes;
    pp.quantization.base_qindex = q.baseQIdx;
    pp.quantization.y_dc_delta_q = CHAR(q.deltaQYDc);
    pp.quantization.u_dc_delta_q = CHAR(q.deltaQUDc);
    pp.quantization.v_dc_delta_q = CHAR(q.deltaQVDc);
    pp.quantization.u_ac_delta_q = CHAR(q.deltaQUAc);
    pp.quantization.v_ac_delta_q = CHAR(q.deltaQVAc);
    pp.quantization.qm_y = q.usingQmatrix ? q.qmY : 0xff;
    pp.quantization.qm_u = q.usingQmatrix ? q.qmU : 0xff;
    pp.quantization.qm_v = q.usingQmatrix ? q.qmV : 0xff;

    const PrGpuAv1Cdef& cdef = p.cdef;
    pp.cdef.damping = UCHAR(cdef.damping - 3);
    pp.cdef.bits = cdef.bits;
    for (uint32_t i = 0; i < 8; ++i) {
        pp.cdef.y_strengths[i].primary = cdef.yPriStrength[i];
        pp.cdef.y_strengths[i].secondary = cdef.ySecStrength[i];
        pp.cdef.uv_strengths[i].primary = cdef.uvPriStrength[i];
        pp.cdef.uv_strengths[i].secondary = cdef.uvSecStrength[i];
    }

    pp.interp_filter = p.interpolationFilter;

    const PrGpuAv1Segmentation& seg = p.segmentation;
    pp.segmentation.enabled = seg.enabled;
    pp.segmentation.update_map = seg.updateMap;
    pp.segmentation.update_data = seg.updateData;
    pp.segmentation.temporal_update = seg.temporalUpdate;
    for (uint32_t i = 0; i < uint32_t(kPrGpuAv1MaxSegments); ++i) {
        pp.segmentation.feature_mask[i].mask = seg.featureEnabled[i];
        for (uint32_t j = 0; j < uint32_t(kPrGpuAv1SegLvlMax); ++j)
            pp.segmentation.feature_data[i][j] = SHORT(seg.featureData[i][j]);
    }

    // The autoregressive coefficients are coded plus 128.
    const PrGpuAv1FilmGrain& g = p.filmGrain;
    if (g.applyGrain) {
        pp.film_grain.apply_grain = 1;
        pp.film_grain.scaling_shift_minus8 = g.grainScalingMinus8;
        pp.film_grain.chroma_scaling_from_luma = g.chromaScalingFromLuma;
        pp.film_grain.ar_coeff_lag = g.arCoeffLag;
        pp.film_grain.ar_coeff_shift_minus6 = g.arCoeffShiftMinus6;
        pp.film_grain.grain_scale_shift = g.grainScaleShift;
        pp.film_grain.overlap_flag = g.overlap;
        pp.film_grain.clip_to_restricted_range = g.clipToRestrictedRange;
        pp.film_grain.matrix_coeff_is_identity = s.matrixCoefficients == 0;
        pp.film_grain.grain_seed = g.grainSeed;
        pp.film_grain.num_y_points = g.numYPoints;
        for (uint32_t i = 0; i < g.numYPoints; ++i) {
            pp.film_grain.scaling_points_y[i][0] = g.pointYValue[i];
            pp.film_grain.scaling_points_y[i][1] = g.pointYScaling[i];
        }
        pp.film_grain.num_cb_points = g.numCbPoints;
        for (uint32_t i = 0; i < g.numCbPoints; ++i) {
            pp.film_grain.scaling_points_cb[i][0] = g.pointCbValue[i];
            pp.film_grain.scaling_points_cb[i][1] = g.pointCbScaling[i];
        }
        pp.film_grain.num_cr_points = g.numCrPoints;
        for (uint32_t i = 0; i < g.numCrPoints; ++i) {
            pp.film_grain.scaling_points_cr[i][0] = g.pointCrValue[i];
            pp.film_grain.scaling_points_cr[i][1] = g.pointCrScaling[i];
        }
        for (uint32_t i = 0; i < 24; ++i)
            pp.film_grain.ar_coeffs_y[i] = UCHAR(g.arCoeffsY[i] + 128);
        for (uint32_t i = 0; i < 25; ++i) {
            pp.film_grain.ar_coeffs_cb[i] = UCHAR(g.arCoeffsCb[i] + 128);
            pp.film_grain.ar_coeffs_cr[i] = UCHAR(g.arCoeffsCr[i] + 128);
        }
        pp.film_grain.cb_mult = g.cbMult;
        pp.film_grain.cb_luma_mult = g.cbLumaMult;
        pp.film_grain.cr_mult = g.crMult;
        pp.film_grain.cr_luma_mult = g.crLumaMult;
        pp.film_grain.cb_offset = SHORT(g.cbOffset);
        pp.film_grain.cr_offset = SHORT(g.crOffset);
    }
    // NVIDIA's drivers fail to decode with a StatusReportFeedbackNumber (FFmpeg's dxva2_av1.c), and the decoder reads
    // no status reports, so it stays zero.
}

PrStatus decodeAv1(PrGpuVideoDecoder* decoder, const PrGpuAv1Picture* picture, PrGpuTexture* out) {
    D3d12Video& v = *static_cast<D3d12Video*>(decoder);
    const PrGpuAv1Picture& pic = *picture;
    // A frame past the decoder's extent, or of another depth, needs a decoder of its own.
    const bool deep = v.format == DXGI_FORMAT_P010;
    if (pic.upscaledWidth > v.coded.x || pic.frameHeight > v.coded.y || pic.slot >= v.slots ||
            (pic.sequence->bitDepth == 10) != deep)
        return PrStatus_NotSupported;
    DXVA_PicParams_AV1 parameters;
    pictureParametersAv1(pic, &parameters);
    RawArray<DXVA_Tile_AV1> tiles;
    for (uint32_t i = 0; i < pic.tileCount; ++i) {
        DXVA_Tile_AV1 tile{};
        tile.DataOffset = pic.tileOffsets[i];
        tile.DataSize = pic.tileSizes[i];
        tile.row = USHORT(i / pic.tileInfo.cols);
        tile.column = USHORT(i % pic.tileInfo.cols);
        tile.anchor_frame = 0xff;
        tiles.push(tile);
    }
    D3d12Picture p{.bitstream = pic.bitstream, .slot = pic.slot};
    p.arguments[p.argumentCount++] =
        {D3D12_VIDEO_DECODE_ARGUMENT_TYPE_PICTURE_PARAMETERS, sizeof(parameters), &parameters};
    p.arguments[p.argumentCount++] = {
        D3D12_VIDEO_DECODE_ARGUMENT_TYPE_SLICE_CONTROL, UINT(sizeof(DXVA_Tile_AV1) * tiles.count), tiles.data,
    };
    // The decode may read any slot that holds a reference frame: its primary reference frame's state, and the motion of
    // the frames that it predicts from.
    for (uint32_t i = 0; i < uint32_t(kPrGpuAv1NumRefFrames); ++i) {
        const uint8_t slot = pic.references[i].slot;
        if (slot == kPrGpuAv1NoSlot || slot >= v.slots || slot == pic.slot)
            continue;
        bool listed = false;
        for (uint32_t j = 0; j < p.referenceCount && !listed; ++j)
            listed = p.referenceSlots[j] == slot;
        if (!listed)
            p.referenceSlots[p.referenceCount++] = slot;
    }
    PrStatus status = decodeAndAdopt(v, p, out);
    tiles.reset();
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

// The PCI vendor ID of NVIDIA's adapters.
constexpr uint32_t kVendorNvidia = 0x10de;

// Returns the smallest extent of pictures that the device's hardware decodes of `codec`, as far as is known. D3D12 has
// no query for it: a driver answers that it decodes a smaller extent, and then fails, or removes the device, when the
// decoder's heap is made. The extents are those that the same hardware gives through Vulkan Video (minCodedExtent).
PrUVec2 minimumExtent(PrGpuDevice* device, PrGpuVideoCodec codec) {
    if (d3d12Vendor(device) == kVendorNvidia)
        return codec == PrGpuVideoCodec_H265 ? PrUVec2{144, 144} : PrUVec2{48, 16};
    return PrUVec2{1, 1};
}

// Creates the decoder, its heap and what each decode records with, for the sequence of `desc`.
PrStatus createDecoder(D3d12Video& v, const PrGpuVideoDecoderDesc& desc) {
    const PrGpuVideoProfile& profile = desc.profile;
    bool h264 = profile.codec == PrGpuVideoCodec_H264 && profile.bitDepth == 8;
    bool h265 = profile.codec == PrGpuVideoCodec_H265 && (profile.bitDepth == 8 || profile.bitDepth == 10);
    // AV1's main profile, of 4:2:0 at 8 and 10 bits.
    bool av1 = profile.codec == PrGpuVideoCodec_Av1 && profile.profileIdc == 0 &&
        (profile.bitDepth == 8 || profile.bitDepth == 10);
    if ((!h264 && !h265 && !av1) || profile.chromaFormatIdc != 1)
        return PrStatus_NotSupported;
    PrUVec2 minimum = minimumExtent(v.device, profile.codec);
    if (desc.extent.x < minimum.x || desc.extent.y < minimum.y)
        return PrStatus_NotSupported;
    v.codec = profile.codec;
    v.coded = desc.extent;
    v.slots = desc.slots;
    bool deep = profile.bitDepth == 10;
    v.format = deep ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    v.gpuFormat = deep ? PrGpuFormat_Gbr10Biplanar420 : PrGpuFormat_Gbr8Biplanar420;
    GUID decodeProfile = D3D12_VIDEO_DECODE_PROFILE_H264;
    if (h265)
        decodeProfile = deep ? D3D12_VIDEO_DECODE_PROFILE_HEVC_MAIN10 : D3D12_VIDEO_DECODE_PROFILE_HEVC_MAIN;
    if (av1)
        decodeProfile = D3D12_VIDEO_DECODE_PROFILE_AV1_PROFILE0;
    D3D12_VIDEO_DECODE_CONFIGURATION configuration{
        decodeProfile, D3D12_BITSTREAM_ENCRYPTION_TYPE_NONE, D3D12_VIDEO_FRAME_CODED_INTERLACE_TYPE_NONE,
    };
    D3D12_FEATURE_DATA_VIDEO_DECODE_SUPPORT support{};
    support.Configuration = configuration;
    support.Width = v.coded.x;
    support.Height = v.coded.y;
    support.DecodeFormat = v.format;
    support.FrameRate = DXGI_RATIONAL{0, 1};
    if (FAILED(v.video->CheckFeatureSupport(D3D12_FEATURE_VIDEO_DECODE_SUPPORT, &support, sizeof(support))) ||
            (support.SupportFlags & D3D12_VIDEO_DECODE_SUPPORT_FLAG_SUPPORTED) == 0)
        return PrStatus_NotSupported;
    bool align32 =
        (support.ConfigurationFlags & D3D12_VIDEO_DECODE_CONFIGURATION_FLAG_HEIGHT_ALIGNMENT_MULTIPLE_32_REQUIRED) != 0;
    v.referenceOnly =
        (support.ConfigurationFlags & D3D12_VIDEO_DECODE_CONFIGURATION_FLAG_REFERENCE_ONLY_ALLOCATIONS_REQUIRED) != 0;
    // H.265's pictures are of whole coding blocks, which its DXVA asks to have room for whole blocks of 128 (dxva-hevc
    // 3.0), and AV1's of superblocks of up to 128. H.264's are of whole macroblocks.
    bool blocks128 = h265 || av1;
    uint32_t align = blocks128 ? 128 : (align32 ? 32 : 1);
    v.allocated = PrUVec2{blocks128 ? alignUp(v.coded.x, align) : v.coded.x, alignUp(v.coded.y, align)};

    D3D12_VIDEO_DECODER_DESC decoderDesc{0, configuration};
    if (FAILED(v.video->CreateVideoDecoder(&decoderDesc, IID_PPV_ARGS(&v.decoder))))
        return PrStatus_NotSupported;
    D3D12_VIDEO_DECODER_HEAP_DESC heapDesc{};
    heapDesc.Configuration = configuration;
    heapDesc.DecodeWidth = v.allocated.x;
    heapDesc.DecodeHeight = v.allocated.y;
    heapDesc.Format = v.format;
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
    if (desc->profile.codec != PrGpuVideoCodec_H264 && desc->profile.codec != PrGpuVideoCodec_H265 &&
            desc->profile.codec != PrGpuVideoCodec_Av1)
        return PrStatus_NotSupported;
    PrGpuNativeDevice native = prGpuDeviceNative(device);
    D3d12Video* v = allocZeroed<D3d12Video>();
    v->device = device;
    v->destroyFn = videoDestroy;
    v->decodeH264Fn = decodeH264;
    v->decodeH265Fn = decodeH265;
    v->decodeAv1Fn = decodeAv1;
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
