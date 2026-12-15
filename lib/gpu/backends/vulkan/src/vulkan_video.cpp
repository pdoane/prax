// The Vulkan backend's video decoding: Vulkan Video's decoding of H.264, H.265 and AV1, on the device's queue of video
// decoding.
//
// A decoder holds the decoded picture buffer in the layers of one image, which every implementation takes, and each
// picture reaches lib/gpu as an output image of its own, which the decoder adopts as the picture's texture. An image of
// the buffer is then never a picture that the caller holds while it plays. An implementation that writes outputs apart
// from the buffer (VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_DISTINCT_BIT_KHR) decodes into the output. One whose
// outputs are the buffer's pictures (VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_COINCIDE_BIT_KHR) decodes into the
// picture's slot, which the decode queue then copies into the output.
//
// No decode waits for its work. The decoders of a device share its decode queue, and each submission signals the
// device's decode timeline. The decode queue releases the output to the device's queue family, the device's next
// submission waits for the timeline (vulkanWaitForDecode), and a block of device work acquires the output in the layout
// of shader reads, ahead of any work that reads the picture. An output returns to its pool once lib/gpu is done with
// the picture's texture and the device work that acquired it is done. A decoder reuses its command buffers and
// bitstreams in turn, and waits only for those of a picture kFrames pictures back.

#include "gpu/backends/vulkan/src/vulkan_video.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"

#include "gpu/backends/vulkan/src/vulkan_commands.h"

namespace pr_impl {

namespace {

// The Vulkan functions of the decoder: those of the instance, and those of the device.
#define PR_VULKAN_VIDEO_INSTANCE_FUNCTIONS(X) \
    X(GetDeviceProcAddr) \
    X(GetPhysicalDeviceMemoryProperties) \
    X(GetPhysicalDeviceQueueFamilyProperties) \
    X(GetPhysicalDeviceVideoCapabilitiesKHR) \
    X(GetPhysicalDeviceVideoFormatPropertiesKHR)

#define PR_VULKAN_VIDEO_DEVICE_FUNCTIONS(X) \
    X(AllocateCommandBuffers) \
    X(AllocateMemory) \
    X(BeginCommandBuffer) \
    X(BindBufferMemory) \
    X(BindImageMemory) \
    X(BindVideoSessionMemoryKHR) \
    X(CmdBeginVideoCodingKHR) \
    X(CmdControlVideoCodingKHR) \
    X(CmdCopyImage) \
    X(CmdDecodeVideoKHR) \
    X(CmdEndVideoCodingKHR) \
    X(CmdPipelineBarrier2) \
    X(CreateBuffer) \
    X(CreateCommandPool) \
    X(CreateImage) \
    X(CreateImageView) \
    X(CreateVideoSessionKHR) \
    X(CreateVideoSessionParametersKHR) \
    X(DestroyBuffer) \
    X(DestroyCommandPool) \
    X(DestroyImage) \
    X(DestroyImageView) \
    X(DestroyVideoSessionKHR) \
    X(DestroyVideoSessionParametersKHR) \
    X(EndCommandBuffer) \
    X(FreeMemory) \
    X(GetBufferMemoryRequirements) \
    X(GetImageMemoryRequirements) \
    X(GetSemaphoreCounterValue) \
    X(GetVideoSessionMemoryRequirementsKHR) \
    X(MapMemory) \
    X(QueueSubmit2) \
    X(ResetCommandBuffer) \
    X(UpdateVideoSessionParametersKHR) \
    X(WaitSemaphores)

struct VulkanVideoFunctions {
#define PR_VULKAN_VIDEO_DECLARE(name) PFN_vk##name name;
    PR_VULKAN_VIDEO_INSTANCE_FUNCTIONS(PR_VULKAN_VIDEO_DECLARE)
    PR_VULKAN_VIDEO_DEVICE_FUNCTIONS(PR_VULKAN_VIDEO_DECLARE)
#undef PR_VULKAN_VIDEO_DECLARE
};

// The ids of H.264's parameter sets: seq_parameter_set_id is below 32, and pic_parameter_set_id below 256.
constexpr uint32_t kH264SequenceSets = 32;
constexpr uint32_t kH264PictureSets = 256;

// The ids of H.265's: vps_video_parameter_set_id and sps_seq_parameter_set_id are below 16, and
// pps_pic_parameter_set_id below 64.
constexpr uint32_t kH265VideoSets = 16;
constexpr uint32_t kH265SequenceSets = 16;
constexpr uint32_t kH265PictureSets = 64;

// The most reference pictures of a picture of any codec, and slots of its buffer.
constexpr uint32_t kMaxReferences = 16;

struct VulkanOutputPool;

// An output image, which the texture of a picture holds.
struct VulkanOutput {
    VulkanOutputPool* pool;
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;                   // that the decode writes, where it writes outputs apart from its slots

    // What holds the image, under the pool's mutex: the picture's texture, and the device work that acquires it. The
    // image returns to its pool once neither does.
    uint32_t holds;
};

// The output images of a decoder. A picture decodes into an idle image, or a new one where none is idle, so the pool
// holds as many images as the pictures that are held at once. The pool outlives its decoder while textures hold its
// images, and frees each image that returns after the decoder is gone.
struct VulkanOutputPool {
    VkDevice device;
    PFN_vkDestroyImage destroyImage;
    PFN_vkDestroyImageView destroyImageView;
    PFN_vkFreeMemory freeMemory;
    PrMutex mutex;
    RawArray<VulkanOutput*> idle;
    uint32_t held;                      // the images that are out of the pool
    bool closed;                        // the decoder is gone
};

void outputDestroy(VulkanOutput* output) {
    VulkanOutputPool* pool = output->pool;
    if (output->view != VK_NULL_HANDLE)
        pool->destroyImageView(pool->device, output->view, nullptr);
    pool->destroyImage(pool->device, output->image, nullptr);
    pool->freeMemory(pool->device, output->memory, nullptr);
    prMemoryFree(output);
}

void poolFree(VulkanOutputPool* pool) {
    pool->idle.reset();
    prMutexReset(&pool->mutex);
    prMemoryFree(pool);
}

// Drops a hold on an output image, which returns to its pool once nothing holds it.
void outputDrop(VulkanOutput* output) {
    VulkanOutputPool* pool = output->pool;
    prMutexLock(&pool->mutex);
    if (--output->holds != 0) {
        prMutexUnlock(&pool->mutex);
        return;
    }
    --pool->held;
    bool closed = pool->closed;
    bool last = closed && pool->held == 0;
    if (!closed)
        pool->idle.push(output);
    prMutexUnlock(&pool->mutex);
    if (closed)
        outputDestroy(output);
    if (last)
        poolFree(pool);
}

// Drops the texture's hold, as lib/gpu does once it is done with the picture's texture.
void outputReleased(void* PR_NULLABLE context) {
    outputDrop(static_cast<VulkanOutput*>(context));
}

// Drops the hold of the device work that acquired the image, once it is done or cancelled.
void outputAcquired(void* PR_NULLABLE context, PrGpuOutcome, double) {
    outputDrop(static_cast<VulkanOutput*>(context));
}

// Frees the pool's idle images as its decoder goes, and the pool once no image is out.
void poolClose(VulkanOutputPool* pool) {
    prMutexLock(&pool->mutex);
    pool->closed = true;
    // The pool gives up its idle images, which a raw array does by copying its bytes.
    RawArray<VulkanOutput*> idle = pool->idle;
    pool->idle = RawArray<VulkanOutput*>{};
    bool last = pool->held == 0;
    prMutexUnlock(&pool->mutex);
    for (VulkanOutput* output : idle)
        outputDestroy(output);
    idle.reset();
    if (last)
        poolFree(pool);
}

// Returns the status of a Vulkan call's failure: Lost for a lost device, Limit where memory ran out, and InvalidData
// for a call that the implementation refused for what the picture holds.
PrStatus statusOf(VkResult result) {
    switch (result) {
        case VK_ERROR_DEVICE_LOST: return PrStatus_Lost;
        case VK_ERROR_OUT_OF_HOST_MEMORY:
        case VK_ERROR_OUT_OF_DEVICE_MEMORY:
        case VK_ERROR_TOO_MANY_OBJECTS: return PrStatus_Limit;
        default: return PrStatus_InvalidData;
    }
}

// The pictures in flight whose command buffers and bitstreams a decoder keeps apart.
constexpr uint32_t kFrames = 8;

// A picture's command buffer and bitstream, in host memory that the device reads, which the decoder reuses once the
// decode timeline reaches `done`.
struct VulkanFrame {
    VkCommandBuffer commands;
    VkBuffer bitstream;
    VkDeviceMemory bitstreamMemory;
    uint8_t* PR_NULLABLE mapped;
    VkDeviceSize bitstreamSize;
    uint64_t done;
};

// Session parameters that work in flight may read, which go once the decode timeline reaches `done`, with the std
// structures that they were made of.
struct VulkanRetiredParameters {
    VkVideoSessionParametersKHR parameters;
    void* PR_NULLABLE std;
    uint64_t done;
};

struct VulkanVideo : PrGpuVideoDecoder {
    VulkanVideoFunctions vk;
    VkPhysicalDevice physical;
    VkDevice vkDevice;
    VkQueue queue;
    uint32_t family;                    // of `queue`
    uint32_t graphicsFamily;            // of the device's own queue, which samples the pictures
    VulkanDevice* d;                    // whose decode queue and timeline the decoder shares
    VkPhysicalDeviceMemoryProperties memoryProperties;

    PrGpuVideoCodec codec;
    PrUVec2 coded;                      // of the session's pictures
    PrUVec2 allocated;                  // of the images that hold them: the coded extent in whole units of access
    uint32_t slots;
    uint32_t references;                // the most active reference pictures

    // The pictures' format, in two planes of 4:2:0 of the profile's bit depth, of which lib/gpu adopts each.
    VkFormat format;
    PrGpuFormat gpuFormat;

    VkVideoDecodeH264ProfileInfoKHR h264Profile;
    VkVideoDecodeH265ProfileInfoKHR h265Profile;
    VkVideoDecodeAV1ProfileInfoKHR av1Profile;
    VkVideoProfileInfoKHR profile;
    VkVideoProfileListInfoKHR profiles;
    VkDeviceSize bitstreamOffsetAlignment;
    VkDeviceSize bitstreamSizeAlignment;
    bool coincide;                      // the decode writes the picture's slot, which a copy then outputs
    bool filmGrain;                     // the decode applies AV1's film grain to the output

    VkVideoSessionKHR session;
    RawArray<VkDeviceMemory> sessionMemory;
    bool sessionReset;                  // the session was reset, as its first coding must

    // The session's parameters, and the parameter sets that they hold by id: every set that the pictures named, until a
    // set changes under its id, which makes the parameters again.
    VkVideoSessionParametersKHR parameters;
    uint32_t parametersUpdates;         // of `parameters`, which number their updateSequenceCount
    void* PR_NULLABLE parametersStd;    // the std structures that `parameters` were made of (createParameters)
    RawArray<VulkanRetiredParameters> retired;
    PrGpuH264Sps* PR_NULLABLE h264SequenceSets[kH264SequenceSets];
    PrGpuH264Pps* PR_NULLABLE h264PictureSets[kH264PictureSets];
    PrGpuH265Vps* PR_NULLABLE h265VideoSets[kH265VideoSets];
    PrGpuH265Sps* PR_NULLABLE h265SequenceSets[kH265SequenceSets];
    PrGpuH265Pps* PR_NULLABLE h265PictureSets[kH265PictureSets];
    PrGpuAv1SequenceHeader* PR_NULLABLE av1Sequence;    // the AV1 sequence header that the parameters hold

    VulkanOutputPool* outputs;

    // The decoded picture buffer, a layer a slot, and whether it has left its initial layout.
    VkImage dpb;
    VkDeviceMemory dpbMemory;
    VkImageView dpbView;
    bool dpbReady;

    VkCommandPool pool;
    VulkanFrame frames[kFrames];
    uint32_t nextFrame;
    uint64_t issued;                    // the decode timeline's value at the end of the decoder's last picture
};

// Returns the index of a memory type that `bits` allows and that has `wanted`, or UINT32_MAX.
uint32_t memoryTypeOf(const VulkanVideo& v, uint32_t bits, VkMemoryPropertyFlags wanted) {
    for (uint32_t i = 0; i < v.memoryProperties.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) != 0 && (v.memoryProperties.memoryTypes[i].propertyFlags & wanted) == wanted)
            return i;
    }
    return UINT32_MAX;
}

// Allocates memory for `requirements`, preferring `preferred`, of a type that has `required`.
bool allocate(VulkanVideo& v, const VkMemoryRequirements& requirements, VkMemoryPropertyFlags required,
        VkMemoryPropertyFlags preferred, VkDeviceMemory* out) {
    uint32_t type = memoryTypeOf(v, requirements.memoryTypeBits, required | preferred);
    if (type == UINT32_MAX)
        type = memoryTypeOf(v, requirements.memoryTypeBits, required);
    if (type == UINT32_MAX)
        return false;
    VkMemoryAllocateInfo info{
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = requirements.size,
        .memoryTypeIndex = type,
    };
    return v.vk.AllocateMemory(v.vkDevice, &info, nullptr, out) == VK_SUCCESS;
}

// Returns the StdVideoH264LevelIdc of a level_idc, or the highest for one past the table.
StdVideoH264LevelIdc levelOf(uint8_t levelIdc) {
    constexpr uint8_t kLevels[] = {10, 11, 12, 13, 20, 21, 22, 30, 31, 32, 40, 41, 42, 50, 51, 52, 60, 61, 62};
    // Level 1b, level_idc 9, holds what 1.1 holds.
    if (levelIdc == 9)
        return STD_VIDEO_H264_LEVEL_IDC_1_1;
    for (uint32_t i = 0; i < sizeof(kLevels); ++i) {
        if (levelIdc <= kLevels[i])
            return StdVideoH264LevelIdc(i);
    }
    return STD_VIDEO_H264_LEVEL_IDC_6_2;
}

// The std structures of a sequence parameter set, which the session's parameters copy.
struct StdSequenceSet {
    StdVideoH264SequenceParameterSetVui vui;
    StdVideoH264ScalingLists lists;
    StdVideoH264SequenceParameterSet sps;
};

// The std structures of a picture parameter set.
struct StdPictureSet {
    StdVideoH264ScalingLists lists;
    StdVideoH264PictureParameterSet pps;
};

void stdScalingLists(uint16_t present, uint16_t useDefault, const PrGpuH264ScalingLists& lists,
        StdVideoH264ScalingLists* out) {
    out->scaling_list_present_mask = present;
    out->use_default_scaling_matrix_mask = useDefault;
    prMemCopy(out->ScalingList4x4, lists.list4x4, sizeof(lists.list4x4));
    prMemCopy(out->ScalingList8x8, lists.list8x8, sizeof(lists.list8x8));
}

void stdSequenceSet(const PrGpuH264Sps& s, StdSequenceSet* out) {
    *out = StdSequenceSet{};
    const PrGpuH264Vui& u = s.vui;
    // The decoder reads no hypothetical reference decoder, so the sets leave its parameters out.
    out->vui.flags = StdVideoH264SpsVuiFlags{
        .aspect_ratio_info_present_flag = u.aspectRatioInfoPresent,
        .overscan_info_present_flag = u.overscanInfoPresent,
        .overscan_appropriate_flag = u.overscanAppropriate,
        .video_signal_type_present_flag = u.videoSignalTypePresent,
        .video_full_range_flag = u.videoFullRange,
        .color_description_present_flag = u.colourDescriptionPresent,
        .chroma_loc_info_present_flag = u.chromaLocInfoPresent,
        .timing_info_present_flag = u.timingInfoPresent,
        .fixed_frame_rate_flag = u.fixedFrameRate,
        .bitstream_restriction_flag = u.bitstreamRestriction,
    };
    out->vui.aspect_ratio_idc = StdVideoH264AspectRatioIdc(u.aspectRatioIdc);
    out->vui.sar_width = u.sarWidth;
    out->vui.sar_height = u.sarHeight;
    out->vui.video_format = u.videoFormat;
    out->vui.colour_primaries = u.colourPrimaries;
    out->vui.transfer_characteristics = u.transferCharacteristics;
    out->vui.matrix_coefficients = u.matrixCoefficients;
    out->vui.num_units_in_tick = u.numUnitsInTick;
    out->vui.time_scale = u.timeScale;
    out->vui.max_num_reorder_frames = u.maxNumReorderFrames;
    out->vui.max_dec_frame_buffering = u.maxDecFrameBuffering;
    out->vui.chroma_sample_loc_type_top_field = u.chromaSampleLocTypeTopField;
    out->vui.chroma_sample_loc_type_bottom_field = u.chromaSampleLocTypeBottomField;
    stdScalingLists(s.scalingListPresent, s.scalingListDefault, s.scalingLists, &out->lists);
    out->sps.flags = StdVideoH264SpsFlags{
        .constraint_set0_flag = (s.constraintFlags & 0x80) != 0,
        .constraint_set1_flag = (s.constraintFlags & 0x40) != 0,
        .constraint_set2_flag = (s.constraintFlags & 0x20) != 0,
        .constraint_set3_flag = (s.constraintFlags & 0x10) != 0,
        .constraint_set4_flag = (s.constraintFlags & 0x08) != 0,
        .constraint_set5_flag = (s.constraintFlags & 0x04) != 0,
        .direct_8x8_inference_flag = s.direct8x8Inference,
        .mb_adaptive_frame_field_flag = s.mbAdaptiveFrameField,
        .frame_mbs_only_flag = s.frameMbsOnly,
        .delta_pic_order_always_zero_flag = s.deltaPicOrderAlwaysZero,
        .separate_colour_plane_flag = s.separateColourPlane,
        .gaps_in_frame_num_value_allowed_flag = s.gapsInFrameNumAllowed,
        .qpprime_y_zero_transform_bypass_flag = s.qpprimeYZeroTransformBypass,
        .frame_cropping_flag = s.frameCropping,
        .seq_scaling_matrix_present_flag = s.scalingMatrixPresent,
        .vui_parameters_present_flag = s.vuiParametersPresent,
    };
    out->sps.profile_idc = StdVideoH264ProfileIdc(s.profileIdc);
    out->sps.level_idc = levelOf(s.levelIdc);
    out->sps.chroma_format_idc = StdVideoH264ChromaFormatIdc(s.chromaFormatIdc);
    out->sps.seq_parameter_set_id = s.id;
    out->sps.bit_depth_luma_minus8 = uint8_t(s.bitDepthLuma - 8);
    out->sps.bit_depth_chroma_minus8 = uint8_t(s.bitDepthChroma - 8);
    out->sps.log2_max_frame_num_minus4 = uint8_t(s.log2MaxFrameNum - 4);
    out->sps.pic_order_cnt_type = StdVideoH264PocType(s.picOrderCntType);
    out->sps.offset_for_non_ref_pic = s.offsetForNonRefPic;
    out->sps.offset_for_top_to_bottom_field = s.offsetForTopToBottomField;
    out->sps.log2_max_pic_order_cnt_lsb_minus4 = uint8_t(s.picOrderCntType == 0 ? s.log2MaxPicOrderCntLsb - 4 : 0);
    out->sps.num_ref_frames_in_pic_order_cnt_cycle = s.numRefFramesInPicOrderCntCycle;
    out->sps.max_num_ref_frames = s.maxNumRefFrames;
    out->sps.pic_width_in_mbs_minus1 = uint32_t(s.picWidthInMbs - 1);
    out->sps.pic_height_in_map_units_minus1 = uint32_t(s.picHeightInMapUnits - 1);
    out->sps.frame_crop_left_offset = s.frameCropLeftOffset;
    out->sps.frame_crop_right_offset = s.frameCropRightOffset;
    out->sps.frame_crop_top_offset = s.frameCropTopOffset;
    out->sps.frame_crop_bottom_offset = s.frameCropBottomOffset;
    out->sps.pOffsetForRefFrame = s.offsetForRefFrame;
    out->sps.pScalingLists = s.scalingMatrixPresent ? &out->lists : nullptr;
    out->sps.pSequenceParameterSetVui = s.vuiParametersPresent ? &out->vui : nullptr;
}

void stdPictureSet(const PrGpuH264Pps& p, StdPictureSet* out) {
    *out = StdPictureSet{};
    stdScalingLists(p.scalingListPresent, p.scalingListDefault, p.scalingLists, &out->lists);
    out->pps.flags = StdVideoH264PpsFlags{
        .transform_8x8_mode_flag = p.transform8x8Mode,
        .redundant_pic_cnt_present_flag = p.redundantPicCntPresent,
        .constrained_intra_pred_flag = p.constrainedIntraPred,
        .deblocking_filter_control_present_flag = p.deblockingFilterControlPresent,
        .weighted_pred_flag = p.weightedPred,
        .bottom_field_pic_order_in_frame_present_flag = p.bottomFieldPicOrderInFramePresent,
        .entropy_coding_mode_flag = p.entropyCodingMode,
        .pic_scaling_matrix_present_flag = p.scalingMatrixPresent,
    };
    out->pps.seq_parameter_set_id = p.spsId;
    out->pps.pic_parameter_set_id = p.id;
    out->pps.num_ref_idx_l0_default_active_minus1 = uint8_t(p.numRefIdxL0DefaultActive - 1);
    out->pps.num_ref_idx_l1_default_active_minus1 = uint8_t(p.numRefIdxL1DefaultActive - 1);
    out->pps.weighted_bipred_idc = StdVideoH264WeightedBipredIdc(p.weightedBipredIdc);
    out->pps.pic_init_qp_minus26 = p.picInitQpMinus26;
    out->pps.pic_init_qs_minus26 = p.picInitQsMinus26;
    out->pps.chroma_qp_index_offset = p.chromaQpIndexOffset;
    out->pps.second_chroma_qp_index_offset = p.secondChromaQpIndexOffset;
    out->pps.pScalingLists = p.scalingMatrixPresent ? &out->lists : nullptr;
}

// Holds `set` under its id, replacing the set that the id held. Returns true if the id held another set.
template <typename Set>
bool holdSet(Set* PR_NULLABLE& held, const Set& set) {
    bool replaced = held != nullptr && !prMemEquals(held, &set, sizeof(Set));
    if (held == nullptr)
        held = allocZeroed<Set>();
    *held = set;
    return replaced;
}

// Makes the session's parameters, of `codecInfo`, a codec's VkVideoDecode*SessionParametersCreateInfoKHR, and retires
// the parameters before them. `std`, an allocation that holds the std structures that `codecInfo` points to, or null,
// lives as long as the parameters, whether or not they are made: an implementation may read the structures after it
// makes the parameters, as NVIDIA's reads AV1's sequence header when it decodes.
PrStatus createParameters(VulkanVideo& v, const void* codecInfo, void* PR_NULLABLE std = nullptr) {
    VkVideoSessionParametersCreateInfoKHR info{
        .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR,
        .pNext = codecInfo,
        .videoSession = v.session,
    };
    VkVideoSessionParametersKHR made = VK_NULL_HANDLE;
    VkResult result = v.vk.CreateVideoSessionParametersKHR(v.vkDevice, &info, nullptr, &made);
    if (result != VK_SUCCESS) {
        prMemoryFree(std);
        return statusOf(result);
    }
    // The parameters that work in flight reads go once it is done.
    if (v.parameters != VK_NULL_HANDLE)
        v.retired.push(VulkanRetiredParameters{.parameters = v.parameters, .std = v.parametersStd, .done = v.issued});
    v.parameters = made;
    v.parametersStd = std;
    v.parametersUpdates = 0;
    return PrStatus_Ok;
}

// Adds sets to the session's parameters by `codecInfo`, a codec's VkVideoDecode*SessionParametersAddInfoKHR.
PrStatus updateParameters(VulkanVideo& v, const void* codecInfo) {
    VkVideoSessionParametersUpdateInfoKHR update{
        .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_UPDATE_INFO_KHR,
        .pNext = codecInfo,
        .updateSequenceCount = v.parametersUpdates + 1,
    };
    VkResult result = v.vk.UpdateVideoSessionParametersKHR(v.vkDevice, v.parameters, &update);
    if (result != VK_SUCCESS)
        return statusOf(result);
    ++v.parametersUpdates;
    return PrStatus_Ok;
}

// Makes the session's parameters, of every H.264 set that the decoder holds.
PrStatus createParametersH264(VulkanVideo& v) {
    RawArray<StdSequenceSet> sequences;
    RawArray<StdPictureSet> pictures;
    for (const PrGpuH264Sps* sps : v.h264SequenceSets) {
        if (sps != nullptr) {
            sequences.push(StdSequenceSet{});
            stdSequenceSet(*sps, &sequences.last());
        }
    }
    for (const PrGpuH264Pps* pps : v.h264PictureSets) {
        if (pps != nullptr) {
            pictures.push(StdPictureSet{});
            stdPictureSet(*pps, &pictures.last());
        }
    }
    // Each std structure points into its own set, which is in place once the arrays stop growing.
    RawArray<StdVideoH264SequenceParameterSet> spss;
    RawArray<StdVideoH264PictureParameterSet> ppss;
    for (StdSequenceSet& set : sequences) {
        if (set.sps.pScalingLists != nullptr)
            set.sps.pScalingLists = &set.lists;
        if (set.sps.pSequenceParameterSetVui != nullptr)
            set.sps.pSequenceParameterSetVui = &set.vui;
        spss.push(set.sps);
    }
    for (StdPictureSet& set : pictures) {
        if (set.pps.pScalingLists != nullptr)
            set.pps.pScalingLists = &set.lists;
        ppss.push(set.pps);
    }
    VkVideoDecodeH264SessionParametersAddInfoKHR add{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR,
        .stdSPSCount = spss.count,
        .pStdSPSs = spss.data,
        .stdPPSCount = ppss.count,
        .pStdPPSs = ppss.data,
    };
    VkVideoDecodeH264SessionParametersCreateInfoKHR h264{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_SESSION_PARAMETERS_CREATE_INFO_KHR,
        .maxStdSPSCount = kH264SequenceSets,
        .maxStdPPSCount = kH264PictureSets,
        .pParametersAddInfo = &add,
    };
    PrStatus status = createParameters(v, &h264);
    sequences.reset();
    pictures.reset();
    spss.reset();
    ppss.reset();
    return status;
}

// Adds the parameter sets of `picture` to the session's parameters where they lack them. A set that changed under its
// id makes the parameters again, as Vulkan replaces no set.
PrStatus holdParametersH264(VulkanVideo& v, const PrGpuH264Picture& picture) {
    const PrGpuH264Sps& sps = *picture.sps;
    const PrGpuH264Pps& pps = *picture.pps;
    PR_ASSERT(sps.id < kH264SequenceSets);
    bool addsSps = v.h264SequenceSets[sps.id] == nullptr;
    bool addsPps = v.h264PictureSets[pps.id] == nullptr;
    bool replaced = holdSet(v.h264SequenceSets[sps.id], sps);
    replaced = holdSet(v.h264PictureSets[pps.id], pps) || replaced;
    if (v.parameters == VK_NULL_HANDLE || replaced)
        return createParametersH264(v);
    if (!addsSps && !addsPps)
        return PrStatus_Ok;
    StdSequenceSet sequence;
    StdPictureSet pictureSet;
    stdSequenceSet(sps, &sequence);
    stdPictureSet(pps, &pictureSet);
    VkVideoDecodeH264SessionParametersAddInfoKHR add{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR,
        .stdSPSCount = addsSps ? 1u : 0u,
        .pStdSPSs = addsSps ? &sequence.sps : nullptr,
        .stdPPSCount = addsPps ? 1u : 0u,
        .pStdPPSs = addsPps ? &pictureSet.pps : nullptr,
    };
    return updateParameters(v, &add);
}

// Returns the StdVideoH265LevelIdc of a general_level_idc, 30 times the level, or the highest for one past the table.
StdVideoH265LevelIdc levelOf265(uint8_t levelIdc) {
    constexpr uint8_t kLevels[] = {30, 60, 63, 90, 93, 120, 123, 150, 153, 156, 180, 183, 186};
    for (uint32_t i = 0; i < sizeof(kLevels); ++i) {
        if (levelIdc <= kLevels[i])
            return StdVideoH265LevelIdc(i);
    }
    return STD_VIDEO_H265_LEVEL_IDC_6_2;
}

StdVideoH265ProfileTierLevel stdProfileTierLevel(const PrGpuH265ProfileTierLevel& p) {
    StdVideoH265ProfileTierLevel out{};
    out.flags = StdVideoH265ProfileTierLevelFlags{
        .general_tier_flag = p.generalTier,
        .general_progressive_source_flag = p.generalProgressiveSource,
        .general_interlaced_source_flag = p.generalInterlacedSource,
        .general_non_packed_constraint_flag = p.generalNonPackedConstraint,
        .general_frame_only_constraint_flag = p.generalFrameOnlyConstraint,
    };
    out.general_profile_idc = StdVideoH265ProfileIdc(p.generalProfileIdc);
    out.general_level_idc = levelOf265(p.generalLevelIdc);
    return out;
}

StdVideoH265DecPicBufMgr stdDecPicBufMgr(const PrGpuH265DecPicBufMgr& m) {
    StdVideoH265DecPicBufMgr out{};
    for (uint32_t i = 0; i < kPrGpuH265MaxSubLayers; ++i) {
        out.max_latency_increase_plus1[i] = m.maxLatencyIncreasePlus1[i];
        out.max_dec_pic_buffering_minus1[i] = uint8_t(m.maxDecPicBuffering[i] > 0 ? m.maxDecPicBuffering[i] - 1 : 0);
        out.max_num_reorder_pics[i] = m.maxNumReorderPics[i];
    }
    return out;
}

void stdScalingLists265(const PrGpuH265ScalingLists& lists, StdVideoH265ScalingLists* out) {
    prMemCopy(out->ScalingList4x4, lists.list4x4, sizeof(lists.list4x4));
    prMemCopy(out->ScalingList8x8, lists.list8x8, sizeof(lists.list8x8));
    prMemCopy(out->ScalingList16x16, lists.list16x16, sizeof(lists.list16x16));
    prMemCopy(out->ScalingList32x32, lists.list32x32, sizeof(lists.list32x32));
    prMemCopy(out->ScalingListDCCoef16x16, lists.dc16x16, sizeof(lists.dc16x16));
    prMemCopy(out->ScalingListDCCoef32x32, lists.dc32x32, sizeof(lists.dc32x32));
}

// The std structures of a video parameter set, which the session's parameters copy. Their pointers are set by
// linkSet265 once the structures are in place.
struct StdVideoSet265 {
    StdVideoH265ProfileTierLevel ptl;
    StdVideoH265DecPicBufMgr buffering;
    StdVideoH265VideoParameterSet vps;
};

struct StdSequenceSet265 {
    StdVideoH265ProfileTierLevel ptl;
    StdVideoH265DecPicBufMgr buffering;
    StdVideoH265ScalingLists lists;
    StdVideoH265ShortTermRefPicSet sets[kPrGpuH265MaxShortTermRefPicSets];
    StdVideoH265LongTermRefPicsSps longTerms;
    StdVideoH265SequenceParameterSetVui vui;
    StdVideoH265SequenceParameterSet sps;
};

struct StdPictureSet265 {
    StdVideoH265ScalingLists lists;
    StdVideoH265PictureParameterSet pps;
};

void linkSet265(StdVideoSet265& s) {
    s.vps.pProfileTierLevel = &s.ptl;
    s.vps.pDecPicBufMgr = &s.buffering;
}

void linkSet265(StdSequenceSet265& s, const PrGpuH265Sps& sps) {
    s.sps.pProfileTierLevel = &s.ptl;
    s.sps.pDecPicBufMgr = &s.buffering;
    s.sps.pScalingLists = sps.scalingListEnabled ? &s.lists : nullptr;
    s.sps.pShortTermRefPicSet = sps.numShortTermRefPicSets != 0 ? s.sets : nullptr;
    s.sps.pLongTermRefPicsSps = sps.longTermRefPicsPresent ? &s.longTerms : nullptr;
    s.sps.pSequenceParameterSetVui = sps.vuiParametersPresent ? &s.vui : nullptr;
}

void linkSet265(StdPictureSet265& s, const PrGpuH265Pps& pps) {
    s.pps.pScalingLists = pps.scalingListDataPresent ? &s.lists : nullptr;
}

void stdVideoSet265(const PrGpuH265Vps& v, StdVideoSet265* out) {
    *out = StdVideoSet265{};
    out->ptl = stdProfileTierLevel(v.profileTierLevel);
    out->buffering = stdDecPicBufMgr(v.decPicBufMgr);
    out->vps.flags = StdVideoH265VpsFlags{
        .vps_temporal_id_nesting_flag = v.temporalIdNesting,
        .vps_sub_layer_ordering_info_present_flag = v.subLayerOrderingInfoPresent,
        .vps_timing_info_present_flag = v.timingInfoPresent,
        .vps_poc_proportional_to_timing_flag = v.pocProportionalToTiming,
    };
    out->vps.vps_video_parameter_set_id = v.id;
    out->vps.vps_max_sub_layers_minus1 = uint8_t(v.maxSubLayers - 1);
    out->vps.vps_num_units_in_tick = v.numUnitsInTick;
    out->vps.vps_time_scale = v.timeScale;
    out->vps.vps_num_ticks_poc_diff_one_minus1 = v.numTicksPocDiffOne > 0 ? v.numTicksPocDiffOne - 1 : 0;
    linkSet265(*out);
}

// Writes a short-term reference picture set as the std structure holds it: its syntax, and its derived pictures as the
// differences of the syntax that does not predict them.
void stdShortTermSet(const PrGpuH265ShortTermRefPicSet& set, StdVideoH265ShortTermRefPicSet* out) {
    *out = StdVideoH265ShortTermRefPicSet{};
    out->flags = StdVideoH265ShortTermRefPicSetFlags{
        .inter_ref_pic_set_prediction_flag = set.interRefPicSetPrediction,
        .delta_rps_sign = set.deltaRpsSign,
    };
    out->delta_idx_minus1 = set.deltaIdx > 0 ? set.deltaIdx - 1 : 0;
    out->use_delta_flag = uint16_t(set.useDelta);
    out->abs_delta_rps_minus1 = uint16_t(set.absDeltaRps > 0 ? set.absDeltaRps - 1 : 0);
    out->used_by_curr_pic_flag = uint16_t(set.usedByCurrPic);
    out->used_by_curr_pic_s0_flag = set.usedByCurrPicS0;
    out->used_by_curr_pic_s1_flag = set.usedByCurrPicS1;
    out->num_negative_pics = set.numNegativePics;
    out->num_positive_pics = set.numPositivePics;
    for (uint32_t i = 0; i < set.numNegativePics; ++i) {
        int32_t before = i == 0 ? 0 : set.deltaPocS0[i - 1];
        out->delta_poc_s0_minus1[i] = uint16_t(before - set.deltaPocS0[i] - 1);
    }
    for (uint32_t i = 0; i < set.numPositivePics; ++i) {
        int32_t before = i == 0 ? 0 : set.deltaPocS1[i - 1];
        out->delta_poc_s1_minus1[i] = uint16_t(set.deltaPocS1[i] - before - 1);
    }
}

void stdSequenceSet265(const PrGpuH265Sps& s, StdSequenceSet265* out) {
    *out = StdSequenceSet265{};
    out->ptl = stdProfileTierLevel(s.profileTierLevel);
    out->buffering = stdDecPicBufMgr(s.decPicBufMgr);
    stdScalingLists265(s.scalingLists, &out->lists);
    for (uint32_t i = 0; i < s.numShortTermRefPicSets; ++i)
        stdShortTermSet(s.shortTermRefPicSets[i], &out->sets[i]);
    out->longTerms.used_by_curr_pic_lt_sps_flag = s.usedByCurrPicLtSps;
    for (uint32_t i = 0; i < s.numLongTermRefPicsSps; ++i)
        out->longTerms.lt_ref_pic_poc_lsb_sps[i] = s.ltRefPicPocLsbSps[i];
    // The decoder reads no hypothetical reference decoder, so the sets leave its parameters out.
    const PrGpuH265Vui& u = s.vui;
    out->vui.flags = StdVideoH265SpsVuiFlags{
        .aspect_ratio_info_present_flag = u.aspectRatioInfoPresent,
        .overscan_info_present_flag = u.overscanInfoPresent,
        .overscan_appropriate_flag = u.overscanAppropriate,
        .video_signal_type_present_flag = u.videoSignalTypePresent,
        .video_full_range_flag = u.videoFullRange,
        .colour_description_present_flag = u.colourDescriptionPresent,
        .chroma_loc_info_present_flag = u.chromaLocInfoPresent,
        .neutral_chroma_indication_flag = u.neutralChromaIndication,
        .field_seq_flag = u.fieldSeq,
        .frame_field_info_present_flag = u.frameFieldInfoPresent,
        .default_display_window_flag = u.defaultDisplayWindow,
        .vui_timing_info_present_flag = u.timingInfoPresent,
        .vui_poc_proportional_to_timing_flag = u.pocProportionalToTiming,
        .bitstream_restriction_flag = u.bitstreamRestriction,
        .tiles_fixed_structure_flag = u.tilesFixedStructure,
        .motion_vectors_over_pic_boundaries_flag = u.motionVectorsOverPicBoundaries,
        .restricted_ref_pic_lists_flag = u.restrictedRefPicLists,
    };
    out->vui.aspect_ratio_idc = StdVideoH265AspectRatioIdc(u.aspectRatioIdc);
    out->vui.sar_width = u.sarWidth;
    out->vui.sar_height = u.sarHeight;
    out->vui.video_format = u.videoFormat;
    out->vui.colour_primaries = u.colourPrimaries;
    out->vui.transfer_characteristics = u.transferCharacteristics;
    out->vui.matrix_coeffs = u.matrixCoeffs;
    out->vui.chroma_sample_loc_type_top_field = u.chromaSampleLocTypeTopField;
    out->vui.chroma_sample_loc_type_bottom_field = u.chromaSampleLocTypeBottomField;
    out->vui.def_disp_win_left_offset = uint16_t(u.defDispWinLeftOffset);
    out->vui.def_disp_win_right_offset = uint16_t(u.defDispWinRightOffset);
    out->vui.def_disp_win_top_offset = uint16_t(u.defDispWinTopOffset);
    out->vui.def_disp_win_bottom_offset = uint16_t(u.defDispWinBottomOffset);
    out->vui.vui_num_units_in_tick = u.numUnitsInTick;
    out->vui.vui_time_scale = u.timeScale;
    out->vui.vui_num_ticks_poc_diff_one_minus1 = u.numTicksPocDiffOne > 0 ? u.numTicksPocDiffOne - 1 : 0;
    out->vui.min_spatial_segmentation_idc = u.minSpatialSegmentationIdc;
    out->vui.max_bytes_per_pic_denom = u.maxBytesPerPicDenom;
    out->vui.max_bits_per_min_cu_denom = u.maxBitsPerMinCuDenom;
    out->vui.log2_max_mv_length_horizontal = u.log2MaxMvLengthHorizontal;
    out->vui.log2_max_mv_length_vertical = u.log2MaxMvLengthVertical;
    out->sps.flags = StdVideoH265SpsFlags{
        .sps_temporal_id_nesting_flag = s.temporalIdNesting,
        .separate_colour_plane_flag = s.separateColourPlane,
        .conformance_window_flag = s.conformanceWindow,
        .sps_sub_layer_ordering_info_present_flag = s.subLayerOrderingInfoPresent,
        .scaling_list_enabled_flag = s.scalingListEnabled,
        .sps_scaling_list_data_present_flag = s.scalingListDataPresent,
        .amp_enabled_flag = s.ampEnabled,
        .sample_adaptive_offset_enabled_flag = s.sampleAdaptiveOffsetEnabled,
        .pcm_enabled_flag = s.pcmEnabled,
        .pcm_loop_filter_disabled_flag = s.pcmLoopFilterDisabled,
        .long_term_ref_pics_present_flag = s.longTermRefPicsPresent,
        .sps_temporal_mvp_enabled_flag = s.temporalMvpEnabled,
        .strong_intra_smoothing_enabled_flag = s.strongIntraSmoothingEnabled,
        .vui_parameters_present_flag = s.vuiParametersPresent,
        .sps_extension_present_flag = s.extensionPresent,
        .sps_range_extension_flag = s.rangeExtension,
        .transform_skip_rotation_enabled_flag = s.transformSkipRotationEnabled,
        .transform_skip_context_enabled_flag = s.transformSkipContextEnabled,
        .implicit_rdpcm_enabled_flag = s.implicitRdpcmEnabled,
        .explicit_rdpcm_enabled_flag = s.explicitRdpcmEnabled,
        .extended_precision_processing_flag = s.extendedPrecisionProcessing,
        .intra_smoothing_disabled_flag = s.intraSmoothingDisabled,
        .high_precision_offsets_enabled_flag = s.highPrecisionOffsetsEnabled,
        .persistent_rice_adaptation_enabled_flag = s.persistentRiceAdaptationEnabled,
        .cabac_bypass_alignment_enabled_flag = s.cabacBypassAlignmentEnabled,
    };
    out->sps.chroma_format_idc = StdVideoH265ChromaFormatIdc(s.chromaFormatIdc);
    out->sps.pic_width_in_luma_samples = s.picWidthInLumaSamples;
    out->sps.pic_height_in_luma_samples = s.picHeightInLumaSamples;
    out->sps.sps_video_parameter_set_id = s.vpsId;
    out->sps.sps_max_sub_layers_minus1 = uint8_t(s.maxSubLayers - 1);
    out->sps.sps_seq_parameter_set_id = s.id;
    out->sps.bit_depth_luma_minus8 = uint8_t(s.bitDepthLuma - 8);
    out->sps.bit_depth_chroma_minus8 = uint8_t(s.bitDepthChroma - 8);
    out->sps.log2_max_pic_order_cnt_lsb_minus4 = uint8_t(s.log2MaxPicOrderCntLsb - 4);
    out->sps.log2_min_luma_coding_block_size_minus3 = uint8_t(s.log2MinLumaCodingBlockSize - 3);
    out->sps.log2_diff_max_min_luma_coding_block_size = s.log2DiffMaxMinLumaCodingBlockSize;
    out->sps.log2_min_luma_transform_block_size_minus2 = uint8_t(s.log2MinLumaTransformBlockSize - 2);
    out->sps.log2_diff_max_min_luma_transform_block_size = s.log2DiffMaxMinLumaTransformBlockSize;
    out->sps.max_transform_hierarchy_depth_inter = s.maxTransformHierarchyDepthInter;
    out->sps.max_transform_hierarchy_depth_intra = s.maxTransformHierarchyDepthIntra;
    out->sps.num_short_term_ref_pic_sets = s.numShortTermRefPicSets;
    out->sps.num_long_term_ref_pics_sps = s.numLongTermRefPicsSps;
    if (s.pcmEnabled) {
        out->sps.pcm_sample_bit_depth_luma_minus1 = uint8_t(s.pcmSampleBitDepthLuma - 1);
        out->sps.pcm_sample_bit_depth_chroma_minus1 = uint8_t(s.pcmSampleBitDepthChroma - 1);
        out->sps.log2_min_pcm_luma_coding_block_size_minus3 = uint8_t(s.log2MinPcmLumaCodingBlockSize - 3);
        out->sps.log2_diff_max_min_pcm_luma_coding_block_size = s.log2DiffMaxMinPcmLumaCodingBlockSize;
    }
    out->sps.conf_win_left_offset = s.confWinLeftOffset;
    out->sps.conf_win_right_offset = s.confWinRightOffset;
    out->sps.conf_win_top_offset = s.confWinTopOffset;
    out->sps.conf_win_bottom_offset = s.confWinBottomOffset;
    linkSet265(*out, s);
}

void stdPictureSet265(const PrGpuH265Pps& p, uint8_t vpsId, StdPictureSet265* out) {
    *out = StdPictureSet265{};
    stdScalingLists265(p.scalingLists, &out->lists);
    out->pps.flags = StdVideoH265PpsFlags{
        .dependent_slice_segments_enabled_flag = p.dependentSliceSegmentsEnabled,
        .output_flag_present_flag = p.outputFlagPresent,
        .sign_data_hiding_enabled_flag = p.signDataHidingEnabled,
        .cabac_init_present_flag = p.cabacInitPresent,
        .constrained_intra_pred_flag = p.constrainedIntraPred,
        .transform_skip_enabled_flag = p.transformSkipEnabled,
        .cu_qp_delta_enabled_flag = p.cuQpDeltaEnabled,
        .pps_slice_chroma_qp_offsets_present_flag = p.sliceChromaQpOffsetsPresent,
        .weighted_pred_flag = p.weightedPred,
        .weighted_bipred_flag = p.weightedBipred,
        .transquant_bypass_enabled_flag = p.transquantBypassEnabled,
        .tiles_enabled_flag = p.tilesEnabled,
        .entropy_coding_sync_enabled_flag = p.entropyCodingSyncEnabled,
        .uniform_spacing_flag = p.uniformSpacing,
        .loop_filter_across_tiles_enabled_flag = p.loopFilterAcrossTilesEnabled,
        .pps_loop_filter_across_slices_enabled_flag = p.loopFilterAcrossSlicesEnabled,
        .deblocking_filter_control_present_flag = p.deblockingFilterControlPresent,
        .deblocking_filter_override_enabled_flag = p.deblockingFilterOverrideEnabled,
        .pps_deblocking_filter_disabled_flag = p.deblockingFilterDisabled,
        .pps_scaling_list_data_present_flag = p.scalingListDataPresent,
        .lists_modification_present_flag = p.listsModificationPresent,
        .slice_segment_header_extension_present_flag = p.sliceSegmentHeaderExtensionPresent,
        .pps_extension_present_flag = p.extensionPresent,
        .cross_component_prediction_enabled_flag = p.crossComponentPredictionEnabled,
        .chroma_qp_offset_list_enabled_flag = p.chromaQpOffsetListEnabled,
        .pps_range_extension_flag = p.rangeExtension,
    };
    out->pps.pps_pic_parameter_set_id = p.id;
    out->pps.pps_seq_parameter_set_id = p.spsId;
    out->pps.sps_video_parameter_set_id = vpsId;
    out->pps.num_extra_slice_header_bits = p.numExtraSliceHeaderBits;
    out->pps.num_ref_idx_l0_default_active_minus1 = uint8_t(p.numRefIdxL0DefaultActive - 1);
    out->pps.num_ref_idx_l1_default_active_minus1 = uint8_t(p.numRefIdxL1DefaultActive - 1);
    out->pps.init_qp_minus26 = p.initQpMinus26;
    out->pps.diff_cu_qp_delta_depth = p.diffCuQpDeltaDepth;
    out->pps.pps_cb_qp_offset = p.cbQpOffset;
    out->pps.pps_cr_qp_offset = p.crQpOffset;
    out->pps.pps_beta_offset_div2 = p.betaOffsetDiv2;
    out->pps.pps_tc_offset_div2 = p.tcOffsetDiv2;
    out->pps.log2_parallel_merge_level_minus2 = uint8_t(p.log2ParallelMergeLevel - 2);
    out->pps.log2_max_transform_skip_block_size_minus2 =
        uint8_t(p.log2MaxTransformSkipBlockSize >= 2 ? p.log2MaxTransformSkipBlockSize - 2 : 0);
    out->pps.diff_cu_chroma_qp_offset_depth = p.diffCuChromaQpOffsetDepth;
    out->pps.chroma_qp_offset_list_len_minus1 = uint8_t(p.chromaQpOffsetListLen > 0 ? p.chromaQpOffsetListLen - 1 : 0);
    for (uint32_t i = 0; i < 6; ++i) {
        out->pps.cb_qp_offset_list[i] = p.cbQpOffsetList[i];
        out->pps.cr_qp_offset_list[i] = p.crQpOffsetList[i];
    }
    out->pps.log2_sao_offset_scale_luma = p.log2SaoOffsetScaleLuma;
    out->pps.log2_sao_offset_scale_chroma = p.log2SaoOffsetScaleChroma;
    out->pps.num_tile_columns_minus1 = uint8_t(p.numTileColumns - 1);
    out->pps.num_tile_rows_minus1 = uint8_t(p.numTileRows - 1);
    // The std structure has room for the columns and rows of every level, before the last of each, which the syntax
    // does not give.
    for (uint32_t i = 0; i + 1 < p.numTileColumns && i < STD_VIDEO_H265_CHROMA_QP_OFFSET_TILE_COLS_LIST_SIZE; ++i)
        out->pps.column_width_minus1[i] = uint16_t(p.columnWidth[i] - 1);
    for (uint32_t i = 0; i + 1 < p.numTileRows && i < STD_VIDEO_H265_CHROMA_QP_OFFSET_TILE_ROWS_LIST_SIZE; ++i)
        out->pps.row_height_minus1[i] = uint16_t(p.rowHeight[i] - 1);
    linkSet265(*out, p);
}

// Makes the session's parameters, of every H.265 set that the decoder holds. A picture set's video set is that of the
// sequence set that it names.
PrStatus createParametersH265(VulkanVideo& v) {
    RawArray<StdVideoSet265> videos;
    RawArray<StdSequenceSet265> sequences;
    RawArray<StdPictureSet265> pictures;
    for (const PrGpuH265Vps* vps : v.h265VideoSets) {
        if (vps != nullptr) {
            videos.push(StdVideoSet265{});
            stdVideoSet265(*vps, &videos.last());
        }
    }
    for (const PrGpuH265Sps* sps : v.h265SequenceSets) {
        if (sps != nullptr) {
            sequences.push(StdSequenceSet265{});
            stdSequenceSet265(*sps, &sequences.last());
        }
    }
    for (const PrGpuH265Pps* pps : v.h265PictureSets) {
        if (pps != nullptr) {
            const PrGpuH265Sps* sps = v.h265SequenceSets[pps->spsId];
            pictures.push(StdPictureSet265{});
            stdPictureSet265(*pps, sps != nullptr ? sps->vpsId : uint8_t(0), &pictures.last());
        }
    }
    // Each std structure points into its own set, which is in place once the arrays stop growing.
    RawArray<StdVideoH265VideoParameterSet> vpss;
    RawArray<StdVideoH265SequenceParameterSet> spss;
    RawArray<StdVideoH265PictureParameterSet> ppss;
    for (StdVideoSet265& set : videos) {
        linkSet265(set);
        vpss.push(set.vps);
    }
    uint32_t next = 0;
    for (const PrGpuH265Sps* sps : v.h265SequenceSets) {
        if (sps != nullptr) {
            linkSet265(sequences.data[next], *sps);
            spss.push(sequences.data[next++].sps);
        }
    }
    next = 0;
    for (const PrGpuH265Pps* pps : v.h265PictureSets) {
        if (pps != nullptr) {
            linkSet265(pictures.data[next], *pps);
            ppss.push(pictures.data[next++].pps);
        }
    }
    VkVideoDecodeH265SessionParametersAddInfoKHR add{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR,
        .stdVPSCount = vpss.count,
        .pStdVPSs = vpss.data,
        .stdSPSCount = spss.count,
        .pStdSPSs = spss.data,
        .stdPPSCount = ppss.count,
        .pStdPPSs = ppss.data,
    };
    VkVideoDecodeH265SessionParametersCreateInfoKHR h265{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_SESSION_PARAMETERS_CREATE_INFO_KHR,
        .maxStdVPSCount = kH265VideoSets,
        .maxStdSPSCount = kH265SequenceSets,
        .maxStdPPSCount = kH265PictureSets,
        .pParametersAddInfo = &add,
    };
    PrStatus status = createParameters(v, &h265);
    videos.reset();
    sequences.reset();
    pictures.reset();
    vpss.reset();
    spss.reset();
    ppss.reset();
    return status;
}

// Adds the parameter sets of `picture` to the session's parameters where they lack them, as holdParametersH264 does.
PrStatus holdParametersH265(VulkanVideo& v, const PrGpuH265Picture& picture) {
    const PrGpuH265Vps& vps = *picture.vps;
    const PrGpuH265Sps& sps = *picture.sps;
    const PrGpuH265Pps& pps = *picture.pps;
    PR_ASSERT(vps.id < kH265VideoSets && sps.id < kH265SequenceSets && pps.id < kH265PictureSets);
    bool addsVps = v.h265VideoSets[vps.id] == nullptr;
    bool addsSps = v.h265SequenceSets[sps.id] == nullptr;
    bool addsPps = v.h265PictureSets[pps.id] == nullptr;
    bool replaced = holdSet(v.h265VideoSets[vps.id], vps);
    replaced = holdSet(v.h265SequenceSets[sps.id], sps) || replaced;
    replaced = holdSet(v.h265PictureSets[pps.id], pps) || replaced;
    if (v.parameters == VK_NULL_HANDLE || replaced)
        return createParametersH265(v);
    if (!addsVps && !addsSps && !addsPps)
        return PrStatus_Ok;
    // The sets are large, so they live on the heap.
    StdVideoSet265 video;
    stdVideoSet265(vps, &video);
    StdSequenceSet265* sequence = allocZeroed<StdSequenceSet265>();
    stdSequenceSet265(sps, sequence);
    StdPictureSet265 pictureSet;
    stdPictureSet265(pps, sps.vpsId, &pictureSet);
    VkVideoDecodeH265SessionParametersAddInfoKHR add{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR,
        .stdVPSCount = addsVps ? 1u : 0u,
        .pStdVPSs = addsVps ? &video.vps : nullptr,
        .stdSPSCount = addsSps ? 1u : 0u,
        .pStdSPSs = addsSps ? &sequence->sps : nullptr,
        .stdPPSCount = addsPps ? 1u : 0u,
        .pStdPPSs = addsPps ? &pictureSet.pps : nullptr,
    };
    PrStatus status = updateParameters(v, &add);
    prMemoryFree(sequence);
    return status;
}

// An AV1 sequence header as the session's parameters take it.
struct StdSequenceAv1 {
    StdVideoAV1SequenceHeader header;
    StdVideoAV1ColorConfig color;
    StdVideoAV1TimingInfo timing;
};

void stdSequenceAv1(const PrGpuAv1SequenceHeader& s, StdSequenceAv1* out) {
    *out = StdSequenceAv1{};
    out->color.flags.mono_chrome = s.monoChrome;
    out->color.flags.color_range = s.colorRange;
    out->color.flags.separate_uv_delta_q = s.separateUvDeltaQ;
    out->color.flags.color_description_present_flag = s.colorDescriptionPresent;
    out->color.BitDepth = s.bitDepth;
    out->color.subsampling_x = s.subsamplingX;
    out->color.subsampling_y = s.subsamplingY;
    out->color.color_primaries = StdVideoAV1ColorPrimaries(s.colorPrimaries);
    out->color.transfer_characteristics = StdVideoAV1TransferCharacteristics(s.transferCharacteristics);
    out->color.matrix_coefficients = StdVideoAV1MatrixCoefficients(s.matrixCoefficients);
    out->color.chroma_sample_position = StdVideoAV1ChromaSamplePosition(s.chromaSamplePosition);
    out->timing.flags.equal_picture_interval = s.equalPictureInterval;
    out->timing.num_units_in_display_tick = s.numUnitsInDisplayTick;
    out->timing.time_scale = s.timeScale;
    out->timing.num_ticks_per_picture_minus_1 = s.numTicksPerPicture != 0 ? s.numTicksPerPicture - 1 : 0;
    StdVideoAV1SequenceHeader& h = out->header;
    h.flags.still_picture = s.stillPicture;
    h.flags.reduced_still_picture_header = s.reducedStillPictureHeader;
    h.flags.use_128x128_superblock = s.use128x128Superblock;
    h.flags.enable_filter_intra = s.enableFilterIntra;
    h.flags.enable_intra_edge_filter = s.enableIntraEdgeFilter;
    h.flags.enable_interintra_compound = s.enableInterintraCompound;
    h.flags.enable_masked_compound = s.enableMaskedCompound;
    h.flags.enable_warped_motion = s.enableWarpedMotion;
    h.flags.enable_dual_filter = s.enableDualFilter;
    h.flags.enable_order_hint = s.enableOrderHint;
    h.flags.enable_jnt_comp = s.enableJntComp;
    h.flags.enable_ref_frame_mvs = s.enableRefFrameMvs;
    h.flags.frame_id_numbers_present_flag = s.frameIdNumbersPresent;
    h.flags.enable_superres = s.enableSuperres;
    h.flags.enable_cdef = s.enableCdef;
    h.flags.enable_restoration = s.enableRestoration;
    h.flags.film_grain_params_present = s.filmGrainParamsPresent;
    h.flags.timing_info_present_flag = s.timingInfoPresent;
    h.flags.initial_display_delay_present_flag = s.initialDisplayDelayPresent;
    h.seq_profile = StdVideoAV1Profile(s.profile);
    h.frame_width_bits_minus_1 = uint8_t(s.frameWidthBits - 1);
    h.frame_height_bits_minus_1 = uint8_t(s.frameHeightBits - 1);
    h.max_frame_width_minus_1 = uint16_t(s.maxFrameWidth - 1);
    h.max_frame_height_minus_1 = uint16_t(s.maxFrameHeight - 1);
    if (s.frameIdNumbersPresent) {
        h.delta_frame_id_length_minus_2 = uint8_t(s.deltaFrameIdLength - 2);
        h.additional_frame_id_length_minus_1 = uint8_t(s.frameIdLength - s.deltaFrameIdLength - 1);
    }
    h.order_hint_bits_minus_1 = s.orderHintBits != 0 ? uint8_t(s.orderHintBits - 1) : 0;
    h.seq_force_integer_mv = s.forceIntegerMv;
    h.seq_force_screen_content_tools = s.forceScreenContentTools;
    h.pColorConfig = &out->color;
    h.pTimingInfo = &out->timing;
}

// Makes the session's parameters of an AV1 sequence header, unless they hold it. AV1's parameters hold one sequence
// header, and are made again for another.
PrStatus holdParametersAv1(VulkanVideo& v, const PrGpuAv1SequenceHeader& sequence) {
    if (v.parameters != VK_NULL_HANDLE && v.av1Sequence != nullptr &&
            prMemEquals(v.av1Sequence, &sequence, sizeof(sequence)))
        return PrStatus_Ok;
    StdSequenceAv1* std = allocZeroed<StdSequenceAv1>();
    stdSequenceAv1(sequence, std);
    VkVideoDecodeAV1SessionParametersCreateInfoKHR av1{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_SESSION_PARAMETERS_CREATE_INFO_KHR,
        .pStdSequenceHeader = &std->header,
    };
    PrStatus status = createParameters(v, &av1, std);
    if (status != PrStatus_Ok)
        return status;
    if (v.av1Sequence == nullptr)
        v.av1Sequence = allocZeroed<PrGpuAv1SequenceHeader>();
    *v.av1Sequence = sequence;
    return PrStatus_Ok;
}

// Frees a frame's bitstream buffer.
void freeBitstream(VulkanVideo& v, VulkanFrame& f) {
    if (f.bitstream != VK_NULL_HANDLE)
        v.vk.DestroyBuffer(v.vkDevice, f.bitstream, nullptr);
    if (f.bitstreamMemory != VK_NULL_HANDLE)
        v.vk.FreeMemory(v.vkDevice, f.bitstreamMemory, nullptr);
    f.bitstream = VK_NULL_HANDLE;
    f.bitstreamMemory = VK_NULL_HANDLE;
    f.mapped = nullptr;
    f.bitstreamSize = 0;
}

// Makes a frame's bitstream buffer hold at least `size` bytes.
bool reserveBitstream(VulkanVideo& v, VulkanFrame& f, VkDeviceSize size) {
    if (f.bitstreamSize >= size)
        return true;
    freeBitstream(v, f);
    VkDeviceSize reserved = size < 65536 ? 65536 : size * 2;
    reserved = alignUp(reserved, v.bitstreamSizeAlignment);
    VkBufferCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = &v.profiles,
        .size = reserved,
        .usage = VK_BUFFER_USAGE_VIDEO_DECODE_SRC_BIT_KHR,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    if (v.vk.CreateBuffer(v.vkDevice, &info, nullptr, &f.bitstream) != VK_SUCCESS)
        return false;
    VkMemoryRequirements requirements{};
    v.vk.GetBufferMemoryRequirements(v.vkDevice, f.bitstream, &requirements);
    VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    void* mapped = nullptr;
    if (!allocate(v, requirements, host, 0, &f.bitstreamMemory) ||
            v.vk.BindBufferMemory(v.vkDevice, f.bitstream, f.bitstreamMemory, 0) != VK_SUCCESS ||
            v.vk.MapMemory(v.vkDevice, f.bitstreamMemory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
        freeBitstream(v, f);
        return false;
    }
    f.mapped = static_cast<uint8_t*>(mapped);
    f.bitstreamSize = reserved;
    return true;
}

// Waits until the decode timeline reaches `value`.
PrStatus waitDecoded(VulkanVideo& v, uint64_t value) {
    VkSemaphoreWaitInfo info{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
        .semaphoreCount = 1,
        .pSemaphores = &v.d->decodeTimeline,
        .pValues = &value,
    };
    VkResult result = v.vk.WaitSemaphores(v.vkDevice, &info, UINT64_MAX);
    return result == VK_SUCCESS ? PrStatus_Ok : statusOf(result);
}

// Frees the session parameters that no work in flight reads.
void freeRetired(VulkanVideo& v) {
    uint64_t reached = 0;
    if (v.vk.GetSemaphoreCounterValue(v.vkDevice, v.d->decodeTimeline, &reached) != VK_SUCCESS)
        return;
    for (uint32_t i = 0; i < v.retired.count;) {
        if (v.retired.data[i].done <= reached) {
            v.vk.DestroyVideoSessionParametersKHR(v.vkDevice, v.retired.data[i].parameters, nullptr);
            prMemoryFree(v.retired.data[i].std);
            v.retired.erase(i);
        } else {
            ++i;
        }
    }
}

// Takes the next frame, once the work of the picture that last used it is done.
PrStatus frameTake(VulkanVideo& v, VulkanFrame** out) {
    VulkanFrame& f = v.frames[v.nextFrame];
    PrStatus status = f.done != 0 ? waitDecoded(v, f.done) : PrStatus_Ok;
    if (status != PrStatus_Ok)
        return status;
    v.nextFrame = (v.nextFrame + 1) % kFrames;
    freeRetired(v);
    *out = &f;
    return PrStatus_Ok;
}

// The part of `usage` that video coding reads or writes, for which an image is made for the decoder's profile.
VkImageUsageFlags videoUsageOf(VkImageUsageFlags usage) {
    return usage & (VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR | VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR);
}

// The usage of an output image: the decode writes it, or a copy out of the picture's slot does.
VkImageUsageFlags outputUsageOf(const VulkanVideo& v) {
    VkImageUsageFlags sampled =
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    return v.coincide ? sampled : sampled | VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR;
}

// The usage of the decoded picture buffer, which the decode also writes each picture into, for a copy out of it, where
// the outputs are its pictures.
VkImageUsageFlags dpbUsageOf(const VulkanVideo& v) {
    VkImageUsageFlags slots = VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR;
    return v.coincide ? slots | VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_SRC_BIT : slots;
}

// Returns true if the queue family records copies.
bool copiesOn(const VulkanVideo& v, uint32_t family) {
    uint32_t count = 0;
    v.vk.GetPhysicalDeviceQueueFamilyProperties(v.physical, &count, nullptr);
    RawArray<VkQueueFamilyProperties> families;
    families.resize(count);
    v.vk.GetPhysicalDeviceQueueFamilyProperties(v.physical, &count, families.data);
    VkQueueFlags copies = VK_QUEUE_TRANSFER_BIT | VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    bool found = family < count && (families.data[family].queueFlags & copies) != 0;
    families.reset();
    return found;
}

// Creates an image of the pictures' format for `usage`, with `layers` layers, in device memory.
bool createImage(VulkanVideo& v, VkImageUsageFlags usage, uint32_t layers, bool sampled, VkImage* image, VkDeviceMemory* memory) {
    // A picture that lib/gpu samples is read through its planes in their own formats (prGpuTextureAdopt). The decode
    // queue hands each output to the device's queue family (releaseOutput).
    VkImageCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = videoUsageOf(usage) != 0 ? &v.profiles : nullptr,
        .flags = sampled ? VkImageCreateFlags(VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT) : 0,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = v.format,
        .extent = VkExtent3D{v.allocated.x, v.allocated.y, 1},
        .mipLevels = 1,
        .arrayLayers = layers,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (v.vk.CreateImage(v.vkDevice, &info, nullptr, image) != VK_SUCCESS)
        return false;
    VkMemoryRequirements requirements{};
    v.vk.GetImageMemoryRequirements(v.vkDevice, *image, &requirements);
    if (!allocate(v, requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, memory)) {
        v.vk.DestroyImage(v.vkDevice, *image, nullptr);
        return false;
    }
    if (v.vk.BindImageMemory(v.vkDevice, *image, *memory, 0) != VK_SUCCESS) {
        v.vk.DestroyImage(v.vkDevice, *image, nullptr);
        v.vk.FreeMemory(v.vkDevice, *memory, nullptr);
        return false;
    }
    return true;
}

// Creates a view of an image for video coding alone, of all its layers.
bool createView(VulkanVideo& v, VkImage image, VkImageUsageFlags usage, uint32_t layers, VkImageView* out) {
    // The view is not sampled, so it needs no conversion of Y'CbCr.
    VkImageViewUsageCreateInfo viewUsage{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, .usage = usage};
    VkImageViewCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .pNext = &viewUsage,
        .image = image,
        .viewType = layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
        .format = v.format,
        .subresourceRange = VkImageSubresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers},
    };
    return v.vk.CreateImageView(v.vkDevice, &info, nullptr, out) == VK_SUCCESS;
}

// Returns the barrier of the layers `first` to `first + layers` of an image from one layout to another, for the stages
// `targetStages` after it.
VkImageMemoryBarrier2 layoutBarrier(VkImage image, uint32_t first, uint32_t layers, VkImageLayout from,
        VkImageLayout to, VkPipelineStageFlags2 sourceStages, VkAccessFlags2 source, VkPipelineStageFlags2 targetStages,
        VkAccessFlags2 target) {
    return VkImageMemoryBarrier2{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = sourceStages,
        .srcAccessMask = source,
        .dstStageMask = targetStages,
        .dstAccessMask = target,
        .oldLayout = from,
        .newLayout = to,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = VkImageSubresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, first, layers},
    };
}

// Takes an idle output image of the decoder's pool, or makes one if none is idle.
PrStatus outputTake(VulkanVideo& v, VulkanOutput** out) {
    VulkanOutputPool* pool = v.outputs;
    VulkanOutput* output = nullptr;
    prMutexLock(&pool->mutex);
    if (pool->idle.count != 0) {
        output = pool->idle.last();
        pool->idle.pop();
    }
    ++pool->held;
    prMutexUnlock(&pool->mutex);
    if (output == nullptr) {
        output = allocZeroed<VulkanOutput>();
        output->pool = pool;
        if (!createImage(v, outputUsageOf(v), 1, true, &output->image, &output->memory)) {
            prMemoryFree(output);
            output = nullptr;
        } else if (!v.coincide &&
                !createView(v, output->image, VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR, 1, &output->view)) {
            outputDestroy(output);
            output = nullptr;
        }
    }
    if (output == nullptr) {
        prMutexLock(&pool->mutex);
        --pool->held;
        prMutexUnlock(&pool->mutex);
        return PrStatus_Limit;
    }
    // The decoder holds the output until it hands it to the texture and the device work.
    output->holds = 1;
    *out = output;
    return PrStatus_Ok;
}

void pipelineBarrier(VulkanVideo& v, VkCommandBuffer commands, const VkImageMemoryBarrier2* barriers, uint32_t count) {
    VkDependencyInfo dependency{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = count,
        .pImageMemoryBarriers = barriers,
    };
    v.vk.CmdPipelineBarrier2(commands, &dependency);
}

// The layout that the decode leaves an output in: that of the decode's writes, or of the copy's out of the slot.
VkImageLayout writtenLayoutOf(const VulkanVideo& v) {
    return v.coincide ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_VIDEO_DECODE_DST_KHR;
}

// Records, on the decode queue, the release of an output to the device's queue family, where it is another family. The
// release and the acquire (acquireOutput) move the output into the layout of shader reads.
void releaseOutput(VulkanVideo& v, VkCommandBuffer commands, VkImage image) {
    if (v.family == v.graphicsFamily)
        return;
    VkImageMemoryBarrier2 release = layoutBarrier(image, 0, 1, writtenLayoutOf(v), VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
        v.coincide ? VK_PIPELINE_STAGE_2_COPY_BIT : VK_PIPELINE_STAGE_2_VIDEO_DECODE_BIT_KHR,
        v.coincide ? VK_ACCESS_2_TRANSFER_WRITE_BIT : VK_ACCESS_2_VIDEO_DECODE_WRITE_BIT_KHR, VK_PIPELINE_STAGE_2_NONE, 0);
    release.srcQueueFamilyIndex = v.family;
    release.dstQueueFamilyIndex = v.graphicsFamily;
    pipelineBarrier(v, commands, &release, 1);
}

// Records, into a block of device work on the device's queue, the acquire of an output that the decode queue released,
// or where the families are one, the move into the layout of shader reads. The submission that runs it waits for the
// decode timeline, which makes the decode's writes visible.
void acquireOutput(VulkanVideo& v, VkCommandBuffer commands, VkImage image) {
    bool transfers = v.family != v.graphicsFamily;
    VkImageMemoryBarrier2 acquire = layoutBarrier(image, 0, 1, writtenLayoutOf(v), VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
        transfers ? VK_PIPELINE_STAGE_2_NONE : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
        VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
    if (transfers) {
        acquire.srcQueueFamilyIndex = v.family;
        acquire.dstQueueFamilyIndex = v.graphicsFamily;
    }
    pipelineBarrier(v, commands, &acquire, 1);
}

// Records the copy of the picture that the decode wrote into slot `slot` of the decoded picture buffer into the output
// image, which stays in the layout of the copy's writes, and returns the slot to the layout of the buffer.
void copyOut(VulkanVideo& v, VkCommandBuffer commands, uint32_t slot, VkImage output) {
    constexpr VkAccessFlags2 kDecodes = VK_ACCESS_2_VIDEO_DECODE_READ_BIT_KHR | VK_ACCESS_2_VIDEO_DECODE_WRITE_BIT_KHR;
    VkImageMemoryBarrier2 toCopy[2] = {
        layoutBarrier(v.dpb, slot, 1, VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_PIPELINE_STAGE_2_VIDEO_DECODE_BIT_KHR, VK_ACCESS_2_VIDEO_DECODE_WRITE_BIT_KHR,
            VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT),
        layoutBarrier(output, 0, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT),
    };
    pipelineBarrier(v, commands, toCopy, 2);
    // Each plane copies on its own, the chroma plane at half the extent.
    VkImageCopy regions[2];
    for (uint32_t plane = 0; plane < 2; ++plane) {
        VkImageAspectFlags aspect = plane == 0 ? VK_IMAGE_ASPECT_PLANE_0_BIT : VK_IMAGE_ASPECT_PLANE_1_BIT;
        regions[plane] = VkImageCopy{
            .srcSubresource = VkImageSubresourceLayers{aspect, 0, slot, 1},
            .dstSubresource = VkImageSubresourceLayers{aspect, 0, 0, 1},
            .extent = VkExtent3D{v.coded.x >> plane, v.coded.y >> plane, 1},
        };
    }
    v.vk.CmdCopyImage(commands, v.dpb, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, output,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2, regions);
    VkImageMemoryBarrier2 back = layoutBarrier(v.dpb, slot, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR, VK_PIPELINE_STAGE_2_COPY_BIT, 0, VK_PIPELINE_STAGE_2_VIDEO_DECODE_BIT_KHR,
        kDecodes);
    pipelineBarrier(v, commands, &back, 1);
}

// The std description of a reference picture of either codec, as its slot takes it.
union VulkanStdReference {
    StdVideoDecodeH264ReferenceInfo h264;
    StdVideoDecodeH265ReferenceInfo h265;
    StdVideoDecodeAV1ReferenceInfo av1;
};

// The std description and the slot of a reference picture, as the coding and the decode take them.
struct VulkanSlot {
    VulkanStdReference std;
    union {
        VkVideoDecodeH264DpbSlotInfoKHR h264;
        VkVideoDecodeH265DpbSlotInfoKHR h265;
        VkVideoDecodeAV1DpbSlotInfoKHR av1;
    } info;
    VkVideoPictureResourceInfoKHR resource;
    VkVideoReferenceSlotInfoKHR slot;
};

void describeSlot(const VulkanVideo& v, uint8_t slot, const VulkanStdReference& std, VulkanSlot* out) {
    out->std = std;
    if (v.codec == PrGpuVideoCodec_H264) {
        out->info.h264 = VkVideoDecodeH264DpbSlotInfoKHR{
            .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_DPB_SLOT_INFO_KHR,
            .pStdReferenceInfo = &out->std.h264,
        };
    } else if (v.codec == PrGpuVideoCodec_H265) {
        out->info.h265 = VkVideoDecodeH265DpbSlotInfoKHR{
            .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_DPB_SLOT_INFO_KHR,
            .pStdReferenceInfo = &out->std.h265,
        };
    } else {
        out->info.av1 = VkVideoDecodeAV1DpbSlotInfoKHR{
            .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_DPB_SLOT_INFO_KHR,
            .pStdReferenceInfo = &out->std.av1,
        };
    }
    out->resource = VkVideoPictureResourceInfoKHR{
        .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
        .codedExtent = VkExtent2D{v.coded.x, v.coded.y},
        .baseArrayLayer = slot,
        .imageViewBinding = v.dpbView,
    };
    out->slot = VkVideoReferenceSlotInfoKHR{
        .sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR,
        .pNext = &out->info,
        .slotIndex = slot,
        .pPictureResource = &out->resource,
    };
}

// What a codec gives the decode of a picture: its slices, the slot that it decodes into and its std description there,
// the reference pictures that it predicts from in their slots, and the codec's picture information, which the decode's
// information chains.
struct VulkanPicture {
    PrByteView bitstream;
    uint8_t slot;
    VulkanStdReference setup;
    uint32_t referenceCount;
    uint8_t referenceSlots[kMaxReferences];
    VulkanStdReference references[kMaxReferences];
    const void* codecInfo;
};

// Records and submits the decode of `picture` into its slot and the output image `out`, with frame `f`, and writes the
// value of the decode timeline that the work ends at to `*done`.
PrStatus decodePicture(VulkanVideo& v, const VulkanPicture& picture, VulkanOutput* out, VulkanFrame& f, uint64_t* done) {
    VkDeviceSize size = alignUp(VkDeviceSize(picture.bitstream.size), v.bitstreamSizeAlignment);
    if (!reserveBitstream(v, f, size))
        return PrStatus_Limit;
    prMemCopy(f.mapped, picture.bitstream.data, picture.bitstream.size);
    prMemZero(f.mapped + picture.bitstream.size, size_t(size - picture.bitstream.size));

    // The reference pictures, each in its slot, and the slot of the picture.
    VulkanSlot references[kMaxReferences + 1];
    for (uint32_t i = 0; i < picture.referenceCount; ++i)
        describeSlot(v, picture.referenceSlots[i], picture.references[i], &references[i]);
    uint32_t referenceCount = picture.referenceCount;
    VulkanSlot setup{};
    describeSlot(v, picture.slot, picture.setup, &setup);
    // Every picture sets up its slot, as a session with slots requires, and the coding activates the slot as one of
    // index -1. The decode deactivates the slot of a picture that is no reference (std is_reference).
    VkVideoReferenceSlotInfoKHR coding[kMaxReferences + 1];
    for (uint32_t i = 0; i < referenceCount; ++i)
        coding[i] = references[i].slot;
    coding[referenceCount] = setup.slot;
    coding[referenceCount].slotIndex = -1;
    uint32_t codingCount = referenceCount + 1;

    VkCommandBuffer commands = f.commands;
    v.vk.ResetCommandBuffer(commands, 0);
    VkCommandBufferBeginInfo begin{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    v.vk.BeginCommandBuffer(commands, &begin);
    VkImageMemoryBarrier2 before[2];
    uint32_t beforeCount = 0;
    if (!v.coincide) {
        before[beforeCount++] = layoutBarrier(out->image, 0, 1, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_VIDEO_DECODE_DST_KHR, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_VIDEO_DECODE_BIT_KHR,
            VK_ACCESS_2_VIDEO_DECODE_WRITE_BIT_KHR);
    }
    if (!v.dpbReady) {
        before[beforeCount++] = layoutBarrier(v.dpb, 0, v.slots, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_VIDEO_DECODE_BIT_KHR,
            VK_ACCESS_2_VIDEO_DECODE_READ_BIT_KHR | VK_ACCESS_2_VIDEO_DECODE_WRITE_BIT_KHR);
        v.dpbReady = true;
    }
    pipelineBarrier(v, commands, before, beforeCount);

    VkVideoBeginCodingInfoKHR beginCoding{
        .sType = VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR,
        .videoSession = v.session,
        .videoSessionParameters = v.parameters,
        .referenceSlotCount = codingCount,
        .pReferenceSlots = coding,
    };
    v.vk.CmdBeginVideoCodingKHR(commands, &beginCoding);
    if (!v.sessionReset) {
        VkVideoCodingControlInfoKHR reset{
            .sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR,
            .flags = VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR,
        };
        v.vk.CmdControlVideoCodingKHR(commands, &reset);
        v.sessionReset = true;
    }
    VkVideoDecodeInfoKHR decode{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_INFO_KHR,
        .pNext = picture.codecInfo,
        .srcBuffer = f.bitstream,
        .srcBufferOffset = 0,
        .srcBufferRange = size,
        .dstPictureResource = setup.resource,
        .pSetupReferenceSlot = &setup.slot,
        .referenceSlotCount = referenceCount,
        .pReferenceSlots = coding,
    };
    // The decode writes the output, unless the outputs are the buffer's pictures.
    if (!v.coincide) {
        decode.dstPictureResource.baseArrayLayer = 0;
        decode.dstPictureResource.imageViewBinding = out->view;
    }
    v.vk.CmdDecodeVideoKHR(commands, &decode);
    VkVideoEndCodingInfoKHR endCoding{.sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR};
    v.vk.CmdEndVideoCodingKHR(commands, &endCoding);
    if (v.coincide)
        copyOut(v, commands, picture.slot, out->image);
    releaseOutput(v, commands, out->image);
    // An implementation that refuses what the commands decode fails their recording.
    VkResult result = v.vk.EndCommandBuffer(commands);
    if (result != VK_SUCCESS)
        return statusOf(result);

    // The submissions of the device's decoders signal its timeline in the order that they take its values.
    VulkanDevice* d = v.d;
    prMutexLock(&d->decodeLock);
    uint64_t value = d->decodeIssued + 1;
    VkCommandBufferSubmitInfo submitCommands{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
        .commandBuffer = commands,
    };
    VkSemaphoreSubmitInfo signal{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = d->decodeTimeline,
        .value = value,
        .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
    };
    VkSubmitInfo2 submit{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .commandBufferInfoCount = 1,
        .pCommandBufferInfos = &submitCommands,
        .signalSemaphoreInfoCount = 1,
        .pSignalSemaphoreInfos = &signal,
    };
    result = v.vk.QueueSubmit2(v.queue, 1, &submit, VK_NULL_HANDLE);
    if (result == VK_SUCCESS)
        d->decodeIssued = value;
    prMutexUnlock(&d->decodeLock);
    if (result != VK_SUCCESS)
        return statusOf(result);
    *done = value;
    return PrStatus_Ok;
}

void videoDestroy(PrGpuVideoDecoder* decoder) {
    VulkanVideo* v = static_cast<VulkanVideo*>(decoder);
    // The decoder's work goes once it is done. The outputs that pictures hold stay with their pool.
    if (v->issued != 0)
        waitDecoded(*v, v->issued);
    if (v->outputs != nullptr)
        poolClose(v->outputs);
    for (PrGpuH264Sps* sps : v->h264SequenceSets)
        prMemoryFree(sps);
    for (PrGpuH264Pps* pps : v->h264PictureSets)
        prMemoryFree(pps);
    for (PrGpuH265Vps* vps : v->h265VideoSets)
        prMemoryFree(vps);
    for (PrGpuH265Sps* sps : v->h265SequenceSets)
        prMemoryFree(sps);
    for (PrGpuH265Pps* pps : v->h265PictureSets)
        prMemoryFree(pps);
    prMemoryFree(v->av1Sequence);
    for (const VulkanRetiredParameters& r : v->retired) {
        v->vk.DestroyVideoSessionParametersKHR(v->vkDevice, r.parameters, nullptr);
        prMemoryFree(r.std);
    }
    v->retired.reset();
    for (VulkanFrame& f : v->frames)
        freeBitstream(*v, f);
    if (v->pool != VK_NULL_HANDLE)
        v->vk.DestroyCommandPool(v->vkDevice, v->pool, nullptr);
    if (v->dpbView != VK_NULL_HANDLE)
        v->vk.DestroyImageView(v->vkDevice, v->dpbView, nullptr);
    if (v->dpb != VK_NULL_HANDLE)
        v->vk.DestroyImage(v->vkDevice, v->dpb, nullptr);
    if (v->dpbMemory != VK_NULL_HANDLE)
        v->vk.FreeMemory(v->vkDevice, v->dpbMemory, nullptr);
    if (v->parameters != VK_NULL_HANDLE)
        v->vk.DestroyVideoSessionParametersKHR(v->vkDevice, v->parameters, nullptr);
    prMemoryFree(v->parametersStd);
    if (v->session != VK_NULL_HANDLE)
        v->vk.DestroyVideoSessionKHR(v->vkDevice, v->session, nullptr);
    for (VkDeviceMemory memory : v->sessionMemory)
        v->vk.FreeMemory(v->vkDevice, memory, nullptr);
    v->sessionMemory.reset();
    prMemoryFree(v);
}

// Decodes `picture` with a frame and an output of the decoder's, and adopts the output as the picture's texture.
PrStatus decodeAndAdopt(VulkanVideo& v, const VulkanPicture& picture, PrGpuTexture* out) {
    VulkanFrame* frame = nullptr;
    PrStatus status = frameTake(v, &frame);
    if (status != PrStatus_Ok)
        return status;
    VulkanOutput* output = nullptr;
    status = outputTake(v, &output);
    if (status != PrStatus_Ok)
        return status;
    uint64_t done = 0;
    status = decodePicture(v, picture, output, *frame, &done);
    if (status != PrStatus_Ok) {
        outputDrop(output);
        return status;
    }
    frame->done = done;
    v.issued = done;

    // The device's next submission waits for the decode, and runs the device work that acquires the output ahead of any
    // work that reads the picture. The texture and the device work each hold the output.
    vulkanWaitForDecode(v.d, done);
    output->holds = 2;
    PrGpuCommands* commands = prGpuCommandsBeginDeviceWork(v.device);
    if (commands != nullptr) {
        acquireOutput(v, vulkanCommandBuffer(commands), output->image);
        prGpuCommandsOnDone(commands, outputAcquired, output);
        prGpuCommandsEndDeviceWork(commands);
    } else {
        outputDrop(output);
    }
    PrGpuNativeTexture native{
        .kind = PrGpuNativeTextureKind_Vulkan,
        .vulkan = reinterpret_cast<uint64_t>(output->image),
    };
    PrGpuTextureDesc desc = prGpuTextureDesc2d(v.gpuFormat, v.allocated, PrGpuTextureUsageFlag_Sampled);
    status = prGpuTextureAdopt(v.device, &native, &desc, outputReleased, output, out);
    if (status != PrStatus_Ok)
        outputDrop(output);
    return status;
}

PrStatus decodeH264(PrGpuVideoDecoder* decoder, const PrGpuH264Picture* picture, PrGpuTexture* out) {
    VulkanVideo& v = *static_cast<VulkanVideo*>(decoder);
    // A sequence of another extent, or of fields, needs a decoder of its own.
    const PrGpuH264Sps& sps = *picture->sps;
    PrUVec2 coded{uint32_t(sps.picWidthInMbs) * 16, uint32_t(sps.picHeightInMapUnits) * 16};
    if (coded.x != v.coded.x || coded.y != v.coded.y || !sps.frameMbsOnly || picture->slot >= v.slots)
        return PrStatus_NotSupported;
    PrStatus status = holdParametersH264(v, *picture);
    if (status != PrStatus_Ok)
        return status;
    VulkanPicture p{.bitstream = picture->bitstream, .slot = picture->slot};
    p.setup.h264 = StdVideoDecodeH264ReferenceInfo{};
    p.setup.h264.flags.used_for_long_term_reference = picture->longTerm;
    p.setup.h264.FrameNum = uint16_t(picture->frameNum);
    p.setup.h264.PicOrderCnt[0] = picture->topFieldOrderCnt;
    p.setup.h264.PicOrderCnt[1] = picture->bottomFieldOrderCnt;
    // The reference pictures that exist, each in its slot.
    for (uint32_t i = 0; i < picture->referenceCount; ++i) {
        const PrGpuH264Reference& r = picture->references[i];
        if (r.nonExisting)
            continue;
        StdVideoDecodeH264ReferenceInfo& std = p.references[p.referenceCount].h264;
        std = StdVideoDecodeH264ReferenceInfo{};
        std.flags.used_for_long_term_reference = r.longTerm;
        std.FrameNum = uint16_t(r.frameNum);
        std.PicOrderCnt[0] = r.topFieldOrderCnt;
        std.PicOrderCnt[1] = r.bottomFieldOrderCnt;
        p.referenceSlots[p.referenceCount++] = r.slot;
    }
    StdVideoDecodeH264PictureInfo std{};
    std.flags.is_intra = picture->intra;
    std.flags.IdrPicFlag = picture->idr;
    std.flags.is_reference = picture->reference;
    std.seq_parameter_set_id = picture->pps->spsId;
    std.pic_parameter_set_id = picture->pps->id;
    std.frame_num = uint16_t(picture->frameNum);
    std.idr_pic_id = uint16_t(picture->idrPicId);
    std.PicOrderCnt[0] = picture->topFieldOrderCnt;
    std.PicOrderCnt[1] = picture->bottomFieldOrderCnt;
    VkVideoDecodeH264PictureInfoKHR h264{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PICTURE_INFO_KHR,
        .pStdPictureInfo = &std,
        .sliceCount = picture->sliceCount,
        .pSliceOffsets = picture->sliceOffsets,
    };
    p.codecInfo = &h264;
    return decodeAndAdopt(v, p, out);
}

PrStatus decodeH265(PrGpuVideoDecoder* decoder, const PrGpuH265Picture* picture, PrGpuTexture* out) {
    VulkanVideo& v = *static_cast<VulkanVideo*>(decoder);
    // A sequence of another extent needs a decoder of its own.
    const PrGpuH265Sps& sps = *picture->sps;
    if (sps.picWidthInLumaSamples != v.coded.x || sps.picHeightInLumaSamples != v.coded.y || picture->slot >= v.slots)
        return PrStatus_NotSupported;
    PrStatus status = holdParametersH265(v, *picture);
    if (status != PrStatus_Ok)
        return status;
    VulkanPicture p{.bitstream = picture->bitstream, .slot = picture->slot};
    p.setup.h265 = StdVideoDecodeH265ReferenceInfo{};
    p.setup.h265.PicOrderCntVal = picture->picOrderCnt;
    for (uint32_t i = 0; i < picture->referenceCount; ++i) {
        const PrGpuH265Reference& r = picture->references[i];
        StdVideoDecodeH265ReferenceInfo& std = p.references[p.referenceCount].h265;
        std = StdVideoDecodeH265ReferenceInfo{};
        std.flags.used_for_long_term_reference = r.longTerm;
        std.PicOrderCntVal = r.picOrderCnt;
        p.referenceSlots[p.referenceCount++] = r.slot;
    }
    // Every picture is a reference picture until a reference picture set after it leaves it out. The sets' entries are
    // slots.
    StdVideoDecodeH265PictureInfo std{};
    std.flags.IrapPicFlag = picture->irap;
    std.flags.IdrPicFlag = picture->idr;
    std.flags.IsReference = 1;
    std.flags.short_term_ref_pic_set_sps_flag = picture->shortTermRefPicSetSps;
    std.sps_video_parameter_set_id = sps.vpsId;
    std.pps_seq_parameter_set_id = sps.id;
    std.pps_pic_parameter_set_id = picture->pps->id;
    std.NumDeltaPocsOfRefRpsIdx = picture->numDeltaPocsOfRefRpsIdx;
    std.PicOrderCntVal = picture->picOrderCnt;
    std.NumBitsForSTRefPicSetInSlice = picture->numBitsForShortTermRefPicSetInSlice;
    auto slotOf = [&](uint8_t index) {
        if (index == kPrGpuH265NoReference)
            return uint8_t(STD_VIDEO_H265_NO_REFERENCE_PICTURE);
        return picture->references[index].slot;
    };
    for (uint32_t i = 0; i < STD_VIDEO_DECODE_H265_REF_PIC_SET_LIST_SIZE; ++i) {
        std.RefPicSetStCurrBefore[i] = slotOf(picture->stCurrBefore[i]);
        std.RefPicSetStCurrAfter[i] = slotOf(picture->stCurrAfter[i]);
        std.RefPicSetLtCurr[i] = slotOf(picture->ltCurr[i]);
    }
    VkVideoDecodeH265PictureInfoKHR h265{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PICTURE_INFO_KHR,
        .pStdPictureInfo = &std,
        .sliceSegmentCount = picture->sliceCount,
        .pSliceSegmentOffsets = picture->sliceOffsets,
    };
    p.codecInfo = &h265;
    return decodeAndAdopt(v, p, out);
}

// Returns the std description of an AV1 reference frame.
StdVideoDecodeAV1ReferenceInfo stdReferenceAv1(const PrGpuAv1Reference& r) {
    StdVideoDecodeAV1ReferenceInfo std{};
    std.flags.disable_frame_end_update_cdf = r.disableFrameEndUpdateCdf;
    std.flags.segmentation_enabled = r.segmentationEnabled;
    std.frame_type = r.frameType;
    std.RefFrameSignBias = r.refFrameSignBias;
    std.OrderHint = r.orderHint;
    for (uint32_t i = 0; i < uint32_t(kPrGpuAv1TotalRefsPerFrame); ++i)
        std.SavedOrderHints[i] = r.savedOrderHints[i];
    return std;
}

// An AV1 frame's std picture information and the structures that it points to.
struct StdPictureAv1 {
    StdVideoDecodeAV1PictureInfo picture;
    StdVideoAV1TileInfo tileInfo;
    uint16_t miColStarts[kPrGpuAv1MaxTileCols + 1];
    uint16_t miRowStarts[kPrGpuAv1MaxTileRows + 1];
    uint16_t widthInSbsMinus1[kPrGpuAv1MaxTileCols];
    uint16_t heightInSbsMinus1[kPrGpuAv1MaxTileRows];
    StdVideoAV1Quantization quantization;
    StdVideoAV1Segmentation segmentation;
    StdVideoAV1LoopFilter loopFilter;
    StdVideoAV1CDEF cdef;
    StdVideoAV1LoopRestoration restoration;
    StdVideoAV1GlobalMotion globalMotion;
    StdVideoAV1FilmGrain filmGrain;
};

// Returns the code of a size of loop restoration unit: its log2 less 5 (Vulkan's LoopRestorationSize).
uint16_t restorationSizeCode(uint16_t size) {
    uint16_t code = 0;
    while (size > 32) {
        size = uint16_t(size >> 1);
        ++code;
    }
    return code;
}

// Writes the std picture information of `p`, which applies its film grain if `grain`.
void stdPictureAv1(const PrGpuAv1Picture& p, bool grain, StdPictureAv1* out) {
    prMemZero(out, sizeof(*out));
    StdVideoDecodeAV1PictureInfo& std = out->picture;
    std.flags.error_resilient_mode = p.errorResilientMode;
    std.flags.disable_cdf_update = p.disableCdfUpdate;
    std.flags.use_superres = p.useSuperres;
    std.flags.render_and_frame_size_different = p.renderAndFrameSizeDifferent;
    std.flags.allow_screen_content_tools = p.allowScreenContentTools;
    std.flags.is_filter_switchable = p.interpolationFilter == STD_VIDEO_AV1_INTERPOLATION_FILTER_SWITCHABLE;
    std.flags.force_integer_mv = p.forceIntegerMv;
    std.flags.frame_size_override_flag = p.frameSizeOverride;
    std.flags.buffer_removal_time_present_flag = p.bufferRemovalTimePresent;
    std.flags.allow_intrabc = p.allowIntrabc;
    std.flags.frame_refs_short_signaling = p.frameRefsShortSignaling;
    std.flags.allow_high_precision_mv = p.allowHighPrecisionMv;
    std.flags.is_motion_mode_switchable = p.isMotionModeSwitchable;
    std.flags.use_ref_frame_mvs = p.useRefFrameMvs;
    std.flags.disable_frame_end_update_cdf = p.disableFrameEndUpdateCdf;
    std.flags.allow_warped_motion = p.allowWarpedMotion;
    std.flags.reduced_tx_set = p.reducedTxSet;
    std.flags.reference_select = p.referenceSelect;
    std.flags.skip_mode_present = p.skipModePresent;
    std.flags.delta_q_present = p.deltaQPresent;
    std.flags.delta_lf_present = p.deltaLfPresent;
    std.flags.delta_lf_multi = p.deltaLfMulti;
    std.flags.segmentation_enabled = p.segmentation.enabled;
    std.flags.segmentation_update_map = p.segmentation.updateMap;
    std.flags.segmentation_temporal_update = p.segmentation.temporalUpdate;
    std.flags.segmentation_update_data = p.segmentation.updateData;
    const PrGpuAv1LoopRestoration& lr = p.loopRestoration;
    std.flags.UsesLr = lr.type[0] != 0 || lr.type[1] != 0 || lr.type[2] != 0;
    std.flags.usesChromaLr = lr.type[1] != 0 || lr.type[2] != 0;
    std.flags.apply_grain = grain;
    std.frame_type = StdVideoAV1FrameType(p.frameType);
    std.current_frame_id = p.currentFrameId;
    std.OrderHint = p.orderHint;
    std.primary_ref_frame = p.primaryRefFrame;
    std.refresh_frame_flags = p.refreshFrameFlags;
    std.interpolation_filter = StdVideoAV1InterpolationFilter(p.interpolationFilter);
    std.TxMode = StdVideoAV1TxMode(p.txMode);
    std.delta_q_res = p.deltaQRes;
    std.delta_lf_res = p.deltaLfRes;
    std.SkipModeFrame[0] = p.skipModeFrame[0];
    std.SkipModeFrame[1] = p.skipModeFrame[1];
    // coded_denom is SuperresDenom less SUPERRES_DENOM_MIN.
    std.coded_denom = p.useSuperres ? uint8_t(p.superresDenom - 9) : 0;
    for (uint32_t i = 0; i < uint32_t(kPrGpuAv1TotalRefsPerFrame); ++i)
        std.OrderHints[i] = p.orderHints[i];
    for (uint32_t i = 0; i < uint32_t(kPrGpuAv1RefsPerFrame); ++i)
        std.expectedFrameId[i] = p.expectedFrameId[i];

    // The tiles, whose starts are in mode info units, and whose extents in superblocks.
    const PrGpuAv1TileInfo& t = p.tileInfo;
    const uint32_t sbMi = p.sequence->use128x128Superblock ? 32 : 16;
    out->tileInfo.flags.uniform_tile_spacing_flag = t.uniformTileSpacing;
    out->tileInfo.TileCols = t.cols;
    out->tileInfo.TileRows = t.rows;
    out->tileInfo.context_update_tile_id = t.contextUpdateTileId;
    out->tileInfo.tile_size_bytes_minus_1 = uint8_t(t.tileSizeBytes - 1);
    for (uint32_t i = 0; i <= t.cols; ++i)
        out->miColStarts[i] = t.miColStarts[i];
    for (uint32_t i = 0; i <= t.rows; ++i)
        out->miRowStarts[i] = t.miRowStarts[i];
    for (uint32_t i = 0; i < t.cols; ++i)
        out->widthInSbsMinus1[i] = uint16_t((t.miColStarts[i + 1] - t.miColStarts[i] + sbMi - 1) / sbMi - 1);
    for (uint32_t i = 0; i < t.rows; ++i)
        out->heightInSbsMinus1[i] = uint16_t((t.miRowStarts[i + 1] - t.miRowStarts[i] + sbMi - 1) / sbMi - 1);
    out->tileInfo.pMiColStarts = out->miColStarts;
    out->tileInfo.pMiRowStarts = out->miRowStarts;
    out->tileInfo.pWidthInSbsMinus1 = out->widthInSbsMinus1;
    out->tileInfo.pHeightInSbsMinus1 = out->heightInSbsMinus1;

    const PrGpuAv1Quantization& q = p.quantization;
    out->quantization.flags.using_qmatrix = q.usingQmatrix;
    out->quantization.flags.diff_uv_delta = q.diffUvDelta;
    out->quantization.base_q_idx = q.baseQIdx;
    out->quantization.DeltaQYDc = q.deltaQYDc;
    out->quantization.DeltaQUDc = q.deltaQUDc;
    out->quantization.DeltaQUAc = q.deltaQUAc;
    out->quantization.DeltaQVDc = q.deltaQVDc;
    out->quantization.DeltaQVAc = q.deltaQVAc;
    out->quantization.qm_y = q.qmY;
    out->quantization.qm_u = q.qmU;
    out->quantization.qm_v = q.qmV;

    for (uint32_t i = 0; i < uint32_t(kPrGpuAv1MaxSegments); ++i) {
        out->segmentation.FeatureEnabled[i] = p.segmentation.featureEnabled[i];
        for (uint32_t j = 0; j < uint32_t(kPrGpuAv1SegLvlMax); ++j)
            out->segmentation.FeatureData[i][j] = p.segmentation.featureData[i][j];
    }

    const PrGpuAv1LoopFilter& lf = p.loopFilter;
    out->loopFilter.flags.loop_filter_delta_enabled = lf.deltaEnabled;
    out->loopFilter.flags.loop_filter_delta_update = lf.deltaUpdate;
    for (uint32_t i = 0; i < 4; ++i)
        out->loopFilter.loop_filter_level[i] = lf.level[i];
    out->loopFilter.loop_filter_sharpness = lf.sharpness;
    out->loopFilter.update_ref_delta = lf.updateRefDelta;
    for (uint32_t i = 0; i < uint32_t(kPrGpuAv1TotalRefsPerFrame); ++i)
        out->loopFilter.loop_filter_ref_deltas[i] = lf.refDeltas[i];
    out->loopFilter.update_mode_delta = lf.updateModeDelta;
    out->loopFilter.loop_filter_mode_deltas[0] = lf.modeDeltas[0];
    out->loopFilter.loop_filter_mode_deltas[1] = lf.modeDeltas[1];

    const PrGpuAv1Cdef& cdef = p.cdef;
    out->cdef.cdef_damping_minus_3 = uint8_t(cdef.damping - 3);
    out->cdef.cdef_bits = cdef.bits;
    for (uint32_t i = 0; i < 8; ++i) {
        out->cdef.cdef_y_pri_strength[i] = cdef.yPriStrength[i];
        out->cdef.cdef_y_sec_strength[i] = cdef.ySecStrength[i];
        out->cdef.cdef_uv_pri_strength[i] = cdef.uvPriStrength[i];
        out->cdef.cdef_uv_sec_strength[i] = cdef.uvSecStrength[i];
    }

    for (uint32_t plane = 0; plane < 3; ++plane) {
        out->restoration.FrameRestorationType[plane] = StdVideoAV1FrameRestorationType(lr.type[plane]);
        out->restoration.LoopRestorationSize[plane] = restorationSizeCode(lr.size[plane]);
    }

    for (uint32_t i = 0; i < uint32_t(kPrGpuAv1TotalRefsPerFrame); ++i) {
        out->globalMotion.GmType[i] = p.globalMotion[i].type;
        for (uint32_t j = 0; j < 6; ++j)
            out->globalMotion.gm_params[i][j] = p.globalMotion[i].params[j];
    }

    // The autoregressive coefficients are coded plus 128.
    const PrGpuAv1FilmGrain& g = p.filmGrain;
    StdVideoAV1FilmGrain& fg = out->filmGrain;
    fg.flags.chroma_scaling_from_luma = g.chromaScalingFromLuma;
    fg.flags.overlap_flag = g.overlap;
    fg.flags.clip_to_restricted_range = g.clipToRestrictedRange;
    fg.flags.update_grain = g.updateGrain;
    fg.grain_scaling_minus_8 = g.grainScalingMinus8;
    fg.ar_coeff_lag = g.arCoeffLag;
    fg.ar_coeff_shift_minus_6 = g.arCoeffShiftMinus6;
    fg.grain_scale_shift = g.grainScaleShift;
    fg.grain_seed = g.grainSeed;
    fg.film_grain_params_ref_idx = g.filmGrainParamsRefIdx;
    fg.num_y_points = g.numYPoints;
    for (uint32_t i = 0; i < 14; ++i) {
        fg.point_y_value[i] = g.pointYValue[i];
        fg.point_y_scaling[i] = g.pointYScaling[i];
    }
    fg.num_cb_points = g.numCbPoints;
    fg.num_cr_points = g.numCrPoints;
    for (uint32_t i = 0; i < 10; ++i) {
        fg.point_cb_value[i] = g.pointCbValue[i];
        fg.point_cb_scaling[i] = g.pointCbScaling[i];
        fg.point_cr_value[i] = g.pointCrValue[i];
        fg.point_cr_scaling[i] = g.pointCrScaling[i];
    }
    for (uint32_t i = 0; i < 24; ++i)
        fg.ar_coeffs_y_plus_128[i] = int8_t(uint8_t(g.arCoeffsY[i] + 128));
    for (uint32_t i = 0; i < 25; ++i) {
        fg.ar_coeffs_cb_plus_128[i] = int8_t(uint8_t(g.arCoeffsCb[i] + 128));
        fg.ar_coeffs_cr_plus_128[i] = int8_t(uint8_t(g.arCoeffsCr[i] + 128));
    }
    fg.cb_mult = g.cbMult;
    fg.cb_luma_mult = g.cbLumaMult;
    fg.cb_offset = g.cbOffset;
    fg.cr_mult = g.crMult;
    fg.cr_luma_mult = g.crLumaMult;
    fg.cr_offset = g.crOffset;

    std.pTileInfo = &out->tileInfo;
    std.pQuantization = &out->quantization;
    std.pSegmentation = &out->segmentation;
    std.pLoopFilter = &out->loopFilter;
    std.pCDEF = &out->cdef;
    std.pLoopRestoration = &out->restoration;
    std.pGlobalMotion = &out->globalMotion;
    std.pFilmGrain = grain ? &out->filmGrain : nullptr;
}

PrStatus decodeAv1(PrGpuVideoDecoder* decoder, const PrGpuAv1Picture* picture, PrGpuTexture* out) {
    VulkanVideo& v = *static_cast<VulkanVideo*>(decoder);
    const PrGpuAv1Picture& pic = *picture;
    const PrGpuAv1SequenceHeader& sequence = *pic.sequence;
    // A frame past the decoder's extent, or of another depth, needs a decoder of its own.
    const bool deep = v.gpuFormat == PrGpuFormat_Gbr10Biplanar420;
    if (pic.upscaledWidth > v.coded.x || pic.frameHeight > v.coded.y || pic.slot >= v.slots || (sequence.bitDepth == 10) != deep)
        return PrStatus_NotSupported;
    PrStatus status = holdParametersAv1(v, sequence);
    if (status != PrStatus_Ok)
        return status;

    // The frame sets up its slot with what the frames after it read of it there.
    VulkanPicture p{.bitstream = pic.bitstream, .slot = pic.slot};
    p.setup.av1 = StdVideoDecodeAV1ReferenceInfo{};
    p.setup.av1.flags.disable_frame_end_update_cdf = pic.disableFrameEndUpdateCdf;
    p.setup.av1.flags.segmentation_enabled = pic.segmentation.enabled;
    p.setup.av1.frame_type = pic.frameType;
    p.setup.av1.RefFrameSignBias = pic.refFrameSignBias;
    p.setup.av1.OrderHint = pic.orderHint;
    for (uint32_t i = 0; i < uint32_t(kPrGpuAv1TotalRefsPerFrame); ++i)
        p.setup.av1.SavedOrderHints[i] = pic.orderHints[i];

    // The reference frames of an inter frame, each slot of the buffer once, which its references name.
    VkVideoDecodeAV1PictureInfoKHR av1{.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PICTURE_INFO_KHR};
    for (uint32_t i = 0; i < uint32_t(kPrGpuAv1RefsPerFrame); ++i) {
        av1.referenceNameSlotIndices[i] = -1;
        if (pic.frameIsIntra)
            continue;
        const PrGpuAv1Reference& reference = pic.references[pic.refFrameIdx[i]];
        if (reference.slot == kPrGpuAv1NoSlot || reference.slot >= v.slots)
            return PrStatus_InvalidData;
        av1.referenceNameSlotIndices[i] = reference.slot;
        bool listed = false;
        for (uint32_t j = 0; j < p.referenceCount && !listed; ++j)
            listed = p.referenceSlots[j] == reference.slot;
        if (listed)
            continue;
        p.references[p.referenceCount].av1 = stdReferenceAv1(reference);
        p.referenceSlots[p.referenceCount++] = reference.slot;
    }

    StdPictureAv1* std = allocZeroed<StdPictureAv1>();
    stdPictureAv1(pic, v.filmGrain && pic.filmGrain.applyGrain, std);
    av1.pStdPictureInfo = &std->picture;
    av1.frameHeaderOffset = pic.frameHeaderOffset;
    av1.tileCount = pic.tileCount;
    av1.pTileOffsets = pic.tileOffsets;
    av1.pTileSizes = pic.tileSizes;
    p.codecInfo = &av1;
    status = decodeAndAdopt(v, p, out);
    prMemoryFree(std);
    return status;
}

// Loads the functions, and fails if one is missing.
bool loadFunctions(VulkanVideo& v, const VulkanDevice& d) {
    PFN_vkGetInstanceProcAddr getInstance = d.vk.GetInstanceProcAddr;
    VkInstance instance = d.instance;
    bool loaded = true;
#define PR_VULKAN_VIDEO_LOAD_INSTANCE(name) \
    v.vk.name = reinterpret_cast<PFN_vk##name>(getInstance(instance, "vk" #name)); \
    loaded = loaded && v.vk.name != nullptr;
    PR_VULKAN_VIDEO_INSTANCE_FUNCTIONS(PR_VULKAN_VIDEO_LOAD_INSTANCE)
#undef PR_VULKAN_VIDEO_LOAD_INSTANCE
    if (!loaded)
        return false;
#define PR_VULKAN_VIDEO_LOAD_DEVICE(name) \
    v.vk.name = reinterpret_cast<PFN_vk##name>(v.vk.GetDeviceProcAddr(v.vkDevice, "vk" #name)); \
    loaded = loaded && v.vk.name != nullptr;
    PR_VULKAN_VIDEO_DEVICE_FUNCTIONS(PR_VULKAN_VIDEO_LOAD_DEVICE)
#undef PR_VULKAN_VIDEO_LOAD_DEVICE
    return loaded;
}

// Returns true if the profile decodes pictures and buffer images of the pictures' format for `usage`, with the creation
// flags `flags`.
bool supportsFormat(VulkanVideo& v, VkImageUsageFlags usage, VkImageCreateFlags flags) {
    VkPhysicalDeviceVideoFormatInfoKHR info{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_FORMAT_INFO_KHR,
        .pNext = &v.profiles,
        .imageUsage = usage,
    };
    uint32_t count = 0;
    if (v.vk.GetPhysicalDeviceVideoFormatPropertiesKHR(v.physical, &info, &count, nullptr) != VK_SUCCESS)
        return false;
    RawArray<VkVideoFormatPropertiesKHR> formats;
    formats.resize(count);
    for (uint32_t i = 0; i < count; ++i)
        formats.data[i] = VkVideoFormatPropertiesKHR{.sType = VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR};
    bool found = false;
    if (v.vk.GetPhysicalDeviceVideoFormatPropertiesKHR(v.physical, &info, &count, formats.data) == VK_SUCCESS) {
        for (uint32_t i = 0; i < count && !found; ++i)
            found = formats.data[i].format == v.format && (formats.data[i].imageCreateFlags & flags) == flags;
    }
    formats.reset();
    return found;
}

// Returns the codec operation of a codec.
VkVideoCodecOperationFlagBitsKHR operationOf(PrGpuVideoCodec codec) {
    if (codec == PrGpuVideoCodec_H264)
        return VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR;
    if (codec == PrGpuVideoCodec_H265)
        return VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR;
    return VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR;
}

// Creates the session for the sequence of `desc`, its decoded picture buffer, and what each decode records with.
PrStatus createSession(VulkanVideo& v, const PrGpuVideoDecoderDesc& desc) {
    const PrGpuVideoProfile& profile = desc.profile;
    if (profile.chromaFormatIdc != 1 || (profile.bitDepth != 8 && profile.bitDepth != 10) ||
            (profile.codec == PrGpuVideoCodec_H264 && profile.bitDepth != 8))
        return PrStatus_NotSupported;
    v.codec = profile.codec;
    bool deep = profile.bitDepth == 10;
    v.format = deep ? VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16 : VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
    v.gpuFormat = deep ? PrGpuFormat_Gbr10Biplanar420 : PrGpuFormat_Gbr8Biplanar420;
    VkVideoComponentBitDepthFlagBitsKHR depth =
        deep ? VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR : VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
    v.h264Profile = VkVideoDecodeH264ProfileInfoKHR{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR,
        .stdProfileIdc = StdVideoH264ProfileIdc(profile.profileIdc),
        .pictureLayout = VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR,
    };
    v.h265Profile = VkVideoDecodeH265ProfileInfoKHR{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PROFILE_INFO_KHR,
        .stdProfileIdc = StdVideoH265ProfileIdc(profile.profileIdc),
    };
    // AV1's profile applies film grain where the implementation does, and the decoder asks for it first.
    v.av1Profile = VkVideoDecodeAV1ProfileInfoKHR{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PROFILE_INFO_KHR,
        .stdProfile = StdVideoAV1Profile(profile.profileIdc),
        .filmGrainSupport = VK_TRUE,
    };
    const void* codecProfile = &v.av1Profile;
    if (v.codec == PrGpuVideoCodec_H264)
        codecProfile = &v.h264Profile;
    else if (v.codec == PrGpuVideoCodec_H265)
        codecProfile = &v.h265Profile;
    v.profile = VkVideoProfileInfoKHR{
        .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR,
        .pNext = codecProfile,
        .videoCodecOperation = operationOf(v.codec),
        .chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
        .lumaBitDepth = VkVideoComponentBitDepthFlagsKHR(depth),
        .chromaBitDepth = VkVideoComponentBitDepthFlagsKHR(depth),
    };
    v.profiles = VkVideoProfileListInfoKHR{
        .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR,
        .profileCount = 1,
        .pProfiles = &v.profile,
    };
    VkVideoDecodeH264CapabilitiesKHR h264Capabilities{.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_CAPABILITIES_KHR};
    VkVideoDecodeH265CapabilitiesKHR h265Capabilities{.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_CAPABILITIES_KHR};
    VkVideoDecodeAV1CapabilitiesKHR av1Capabilities{.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_CAPABILITIES_KHR};
    void* codecCapabilities = &av1Capabilities;
    if (v.codec == PrGpuVideoCodec_H264)
        codecCapabilities = &h264Capabilities;
    else if (v.codec == PrGpuVideoCodec_H265)
        codecCapabilities = &h265Capabilities;
    VkVideoDecodeCapabilitiesKHR decodeCapabilities{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR,
        .pNext = codecCapabilities,
    };
    VkVideoCapabilitiesKHR capabilities{
        .sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR,
        .pNext = &decodeCapabilities,
    };
    VkResult queried = v.vk.GetPhysicalDeviceVideoCapabilitiesKHR(v.physical, &v.profile, &capabilities);
    // An implementation that does not apply AV1's film grain decodes the profile without it.
    if (queried != VK_SUCCESS && v.codec == PrGpuVideoCodec_Av1) {
        v.av1Profile.filmGrainSupport = VK_FALSE;
        queried = v.vk.GetPhysicalDeviceVideoCapabilitiesKHR(v.physical, &v.profile, &capabilities);
    }
    if (queried != VK_SUCCESS)
        return PrStatus_NotSupported;
    v.coded = desc.extent;
    v.references = desc.references;
    v.slots = desc.slots;
    // The images hold whole units of the implementation's access to pictures.
    VkExtent2D granularity = capabilities.pictureAccessGranularity;
    v.allocated = PrUVec2{
        granularity.width > 1 ? alignUp(v.coded.x, granularity.width) : v.coded.x,
        granularity.height > 1 ? alignUp(v.coded.y, granularity.height) : v.coded.y,
    };
    bool fits = v.coded.x >= capabilities.minCodedExtent.width && v.coded.y >= capabilities.minCodedExtent.height &&
        v.coded.x <= capabilities.maxCodedExtent.width && v.coded.y <= capabilities.maxCodedExtent.height &&
        v.slots <= capabilities.maxDpbSlots && v.references <= capabilities.maxActiveReferencePictures;
    // Outputs apart from the buffer are preferred, as they save a copy. Outputs that are the buffer's pictures need a
    // queue that copies them out.
    bool distinct = (decodeCapabilities.flags & VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_DISTINCT_BIT_KHR) != 0;
    bool coincide = (decodeCapabilities.flags & VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_COINCIDE_BIT_KHR) != 0 &&
        copiesOn(v, v.family);
    if (!fits || (!distinct && !coincide))
        return PrStatus_NotSupported;
    v.coincide = !distinct;
    // Film grain goes into an output apart from the buffer, whose picture keeps the frame without it.
    v.filmGrain = v.codec == PrGpuVideoCodec_Av1 && v.av1Profile.filmGrainSupport && !v.coincide;
    v.bitstreamOffsetAlignment = capabilities.minBitstreamBufferOffsetAlignment;
    v.bitstreamSizeAlignment = capabilities.minBitstreamBufferSizeAlignment;
    if (v.bitstreamSizeAlignment == 0)
        v.bitstreamSizeAlignment = 1;
    // An output that the decode writes is a video image too, which lib/gpu samples through its planes.
    VkImageCreateFlags planes = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    if ((!v.coincide && !supportsFormat(v, outputUsageOf(v), planes)) || !supportsFormat(v, dpbUsageOf(v), 0))
        return PrStatus_NotSupported;

    // The session holds pictures of the implementation's largest extent, as other decoders' sessions do, rather than
    // the sequence's. NVIDIA's sizes the session's memory too small for some small extents, such as 64 x 48 and 128 x
    // 128, and then refuses a sequence of four or more reference frames.
    VkVideoSessionCreateInfoKHR info{
        .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR,
        .queueFamilyIndex = v.family,
        .pVideoProfile = &v.profile,
        .pictureFormat = v.format,
        .maxCodedExtent = capabilities.maxCodedExtent,
        .referencePictureFormat = v.format,
        .maxDpbSlots = v.slots,
        .maxActiveReferencePictures = v.references,
        .pStdHeaderVersion = &capabilities.stdHeaderVersion,
    };
    if (v.vk.CreateVideoSessionKHR(v.vkDevice, &info, nullptr, &v.session) != VK_SUCCESS)
        return PrStatus_NotSupported;
    uint32_t count = 0;
    v.vk.GetVideoSessionMemoryRequirementsKHR(v.vkDevice, v.session, &count, nullptr);
    RawArray<VkVideoSessionMemoryRequirementsKHR> requirements;
    requirements.resize(count);
    for (uint32_t i = 0; i < count; ++i)
        requirements.data[i] = VkVideoSessionMemoryRequirementsKHR{
            .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_MEMORY_REQUIREMENTS_KHR,
        };
    v.vk.GetVideoSessionMemoryRequirementsKHR(v.vkDevice, v.session, &count, requirements.data);
    RawArray<VkBindVideoSessionMemoryInfoKHR> binds;
    bool bound = true;
    for (uint32_t i = 0; i < count && bound; ++i) {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        bound = allocate(v, requirements.data[i].memoryRequirements, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &memory);
        if (!bound)
            break;
        v.sessionMemory.push(memory);
        binds.push(VkBindVideoSessionMemoryInfoKHR{
            .sType = VK_STRUCTURE_TYPE_BIND_VIDEO_SESSION_MEMORY_INFO_KHR,
            .memoryBindIndex = requirements.data[i].memoryBindIndex,
            .memory = memory,
            .memorySize = requirements.data[i].memoryRequirements.size,
        });
    }
    if (bound && v.vk.BindVideoSessionMemoryKHR(v.vkDevice, v.session, binds.count, binds.data) != VK_SUCCESS)
        bound = false;
    requirements.reset();
    binds.reset();
    if (!bound)
        return PrStatus_Limit;

    if (!createImage(v, dpbUsageOf(v), v.slots, false, &v.dpb, &v.dpbMemory) ||
            !createView(v, v.dpb, videoUsageOf(dpbUsageOf(v)), v.slots, &v.dpbView))
        return PrStatus_Limit;
    VkCommandPoolCreateInfo poolInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = v.family,
    };
    if (v.vk.CreateCommandPool(v.vkDevice, &poolInfo, nullptr, &v.pool) != VK_SUCCESS)
        return PrStatus_Limit;
    VkCommandBufferAllocateInfo bufferInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = v.pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    for (VulkanFrame& f : v.frames) {
        if (v.vk.AllocateCommandBuffers(v.vkDevice, &bufferInfo, &f.commands) != VK_SUCCESS)
            return PrStatus_Limit;
    }
    return PrStatus_Ok;
}

PrStatus videoDecoderCreate(PrGpuDevice* device, const PrGpuVideoDecoderDesc* desc,
        PrGpuVideoDecoder* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    VulkanDevice* d = vulkanDevice(device);
    bool known = desc->profile.codec == PrGpuVideoCodec_H264 || desc->profile.codec == PrGpuVideoCodec_H265 ||
        desc->profile.codec == PrGpuVideoCodec_Av1;
    if (d->decodeQueue == VK_NULL_HANDLE || !known || (d->decodeOperations & operationOf(desc->profile.codec)) == 0)
        return PrStatus_NotSupported;
    VulkanVideo* v = allocZeroed<VulkanVideo>();
    v->device = device;
    v->destroyFn = videoDestroy;
    v->decodeH264Fn = decodeH264;
    v->decodeH265Fn = decodeH265;
    v->decodeAv1Fn = decodeAv1;
    v->physical = d->physical;
    v->vkDevice = d->device;
    v->queue = d->decodeQueue;
    v->family = d->decodeQueueFamily;
    v->graphicsFamily = d->queueFamily;
    v->d = d;
    PrStatus status = loadFunctions(*v, *d) ? PrStatus_Ok : PrStatus_NotSupported;
    if (status == PrStatus_Ok) {
        v->vk.GetPhysicalDeviceMemoryProperties(v->physical, &v->memoryProperties);
        v->outputs = allocZeroed<VulkanOutputPool>();
        v->outputs->device = v->vkDevice;
        v->outputs->destroyImage = v->vk.DestroyImage;
        v->outputs->destroyImageView = v->vk.DestroyImageView;
        v->outputs->freeMemory = v->vk.FreeMemory;
        prMutexInit(&v->outputs->mutex);
        status = createSession(*v, *desc);
    }
    if (status != PrStatus_Ok) {
        videoDestroy(v);
        return status;
    }
    *out = v;
    return PrStatus_Ok;
}

} // namespace

void vulkanVideoFunctions(VulkanDevice* d) {
    d->videoDecoderCreateFn = videoDecoderCreate;
}

} // namespace pr_impl
