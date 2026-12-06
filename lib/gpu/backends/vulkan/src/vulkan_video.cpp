// The Vulkan backend's video decoding: Vulkan Video's decoding of H.264, on the device's queue of video decoding.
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
constexpr uint32_t kSequenceSets = 32;
constexpr uint32_t kPictureSets = 256;

// The format of the pictures: 8-bit 4:2:0 in two planes, of which lib/gpu adopts each.
constexpr VkFormat kPictureFormat = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;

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

// Session parameters that work in flight may read, which go once the decode timeline reaches `done`.
struct VulkanRetiredParameters {
    VkVideoSessionParametersKHR parameters;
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

    PrUVec2 coded;                      // of the session's pictures
    uint32_t slots;
    uint32_t references;                // the most active reference pictures

    VkVideoDecodeH264ProfileInfoKHR h264Profile;
    VkVideoProfileInfoKHR profile;
    VkVideoProfileListInfoKHR profiles;
    VkDeviceSize bitstreamOffsetAlignment;
    VkDeviceSize bitstreamSizeAlignment;
    VkExtent2D pictureGranularity;
    bool coincide;                      // the decode writes the picture's slot, which a copy then outputs

    VkVideoSessionKHR session;
    RawArray<VkDeviceMemory> sessionMemory;
    bool sessionReset;                  // the session was reset, as its first coding must

    // The session's parameters, and the parameter sets that they hold by id: every set that the pictures named, until a
    // set changes under its id, which makes the parameters again.
    VkVideoSessionParametersKHR parameters;
    uint32_t parametersUpdates;         // of `parameters`, which number their updateSequenceCount
    RawArray<VulkanRetiredParameters> retired;
    PrGpuH264Sps* PR_NULLABLE sequenceSets[kSequenceSets];
    PrGpuH264Pps* PR_NULLABLE pictureSets[kPictureSets];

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

// Makes the session's parameters, of every set that the decoder holds.
PrStatus createParameters(VulkanVideo& v) {
    RawArray<StdSequenceSet> sequences;
    RawArray<StdPictureSet> pictures;
    for (const PrGpuH264Sps* sps : v.sequenceSets) {
        if (sps != nullptr) {
            sequences.push(StdSequenceSet{});
            stdSequenceSet(*sps, &sequences.last());
        }
    }
    for (const PrGpuH264Pps* pps : v.pictureSets) {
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
        .maxStdSPSCount = kSequenceSets,
        .maxStdPPSCount = kPictureSets,
        .pParametersAddInfo = &add,
    };
    VkVideoSessionParametersCreateInfoKHR info{
        .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR,
        .pNext = &h264,
        .videoSession = v.session,
    };
    VkVideoSessionParametersKHR made = VK_NULL_HANDLE;
    VkResult result = v.vk.CreateVideoSessionParametersKHR(v.vkDevice, &info, nullptr, &made);
    sequences.reset();
    pictures.reset();
    spss.reset();
    ppss.reset();
    if (result != VK_SUCCESS)
        return statusOf(result);
    // The parameters that work in flight reads go once it is done.
    if (v.parameters != VK_NULL_HANDLE)
        v.retired.push(VulkanRetiredParameters{.parameters = v.parameters, .done = v.issued});
    v.parameters = made;
    v.parametersUpdates = 0;
    return PrStatus_Ok;
}

// Adds the parameter sets of `picture` to the session's parameters where they lack them. A set that changed under its
// id makes the parameters again, as Vulkan replaces no set.
PrStatus updateParameters(VulkanVideo& v, const PrGpuH264Picture& picture) {
    const PrGpuH264Sps& sps = *picture.sps;
    const PrGpuH264Pps& pps = *picture.pps;
    PR_ASSERT(sps.id < kSequenceSets);
    bool addsSps = v.sequenceSets[sps.id] == nullptr;
    bool addsPps = v.pictureSets[pps.id] == nullptr;
    bool replaced = holdSet(v.sequenceSets[sps.id], sps);
    replaced = holdSet(v.pictureSets[pps.id], pps) || replaced;
    if (v.parameters == VK_NULL_HANDLE || replaced)
        return createParameters(v);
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
    VkVideoSessionParametersUpdateInfoKHR update{
        .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_UPDATE_INFO_KHR,
        .pNext = &add,
        .updateSequenceCount = v.parametersUpdates + 1,
    };
    VkResult result = v.vk.UpdateVideoSessionParametersKHR(v.vkDevice, v.parameters, &update);
    if (result != VK_SUCCESS)
        return statusOf(result);
    ++v.parametersUpdates;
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
        .format = kPictureFormat,
        .extent = VkExtent3D{v.coded.x, v.coded.y, 1},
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
        .format = kPictureFormat,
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

// The std description and the slot of a reference picture, as the coding and the decode take them.
struct VulkanSlot {
    StdVideoDecodeH264ReferenceInfo std;
    VkVideoDecodeH264DpbSlotInfoKHR h264;
    VkVideoPictureResourceInfoKHR resource;
    VkVideoReferenceSlotInfoKHR slot;
};

void describeSlot(const VulkanVideo& v, uint8_t slot, const StdVideoDecodeH264ReferenceInfo& std, VulkanSlot* out) {
    out->std = std;
    out->h264 = VkVideoDecodeH264DpbSlotInfoKHR{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_DPB_SLOT_INFO_KHR,
        .pStdReferenceInfo = &out->std,
    };
    out->resource = VkVideoPictureResourceInfoKHR{
        .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
        .codedExtent = VkExtent2D{v.coded.x, v.coded.y},
        .baseArrayLayer = slot,
        .imageViewBinding = v.dpbView,
    };
    out->slot = VkVideoReferenceSlotInfoKHR{
        .sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR,
        .pNext = &out->h264,
        .slotIndex = slot,
        .pPictureResource = &out->resource,
    };
}

// Records and submits the decode of `picture` into its slot and the output image `out`, with frame `f`, and writes the
// value of the decode timeline that the work ends at to `*done`.
PrStatus decodePicture(VulkanVideo& v, const PrGpuH264Picture& picture, VulkanOutput* out, VulkanFrame& f, uint64_t* done) {
    PrStatus status = updateParameters(v, picture);
    if (status != PrStatus_Ok)
        return status;
    VkDeviceSize size = alignUp(VkDeviceSize(picture.bitstream.size), v.bitstreamSizeAlignment);
    if (!reserveBitstream(v, f, size))
        return PrStatus_Limit;
    prMemCopy(f.mapped, picture.bitstream.data, picture.bitstream.size);
    prMemZero(f.mapped + picture.bitstream.size, size_t(size - picture.bitstream.size));

    // The reference pictures that exist, each in its slot, and the slot of the picture if it is a reference picture.
    VulkanSlot references[kPrGpuH264MaxReferences + 1];
    uint32_t referenceCount = 0;
    for (uint32_t i = 0; i < picture.referenceCount; ++i) {
        const PrGpuH264Reference& r = picture.references[i];
        if (r.nonExisting)
            continue;
        StdVideoDecodeH264ReferenceInfo std{};
        std.flags.used_for_long_term_reference = r.longTerm;
        std.FrameNum = uint16_t(r.frameNum);
        std.PicOrderCnt[0] = r.topFieldOrderCnt;
        std.PicOrderCnt[1] = r.bottomFieldOrderCnt;
        describeSlot(v, r.slot, std, &references[referenceCount++]);
    }
    StdVideoDecodeH264ReferenceInfo currentStd{};
    currentStd.flags.used_for_long_term_reference = picture.longTerm;
    currentStd.FrameNum = uint16_t(picture.frameNum);
    currentStd.PicOrderCnt[0] = picture.topFieldOrderCnt;
    currentStd.PicOrderCnt[1] = picture.bottomFieldOrderCnt;
    VulkanSlot setup{};
    describeSlot(v, picture.slot, currentStd, &setup);
    // Every picture sets up its slot, as a session with slots requires, and the coding activates the slot as one of
    // index -1. The decode deactivates the slot of a picture that is no reference (std is_reference).
    VkVideoReferenceSlotInfoKHR coding[kPrGpuH264MaxReferences + 1];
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
    StdVideoDecodeH264PictureInfo std{};
    std.flags.is_intra = picture.intra;
    std.flags.IdrPicFlag = picture.idr;
    std.flags.is_reference = picture.reference;
    std.seq_parameter_set_id = picture.pps->spsId;
    std.pic_parameter_set_id = picture.pps->id;
    std.frame_num = uint16_t(picture.frameNum);
    std.idr_pic_id = uint16_t(picture.idrPicId);
    std.PicOrderCnt[0] = picture.topFieldOrderCnt;
    std.PicOrderCnt[1] = picture.bottomFieldOrderCnt;
    VkVideoDecodeH264PictureInfoKHR h264{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PICTURE_INFO_KHR,
        .pStdPictureInfo = &std,
        .sliceCount = picture.sliceCount,
        .pSliceOffsets = picture.sliceOffsets,
    };
    VkVideoDecodeInfoKHR decode{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_INFO_KHR,
        .pNext = &h264,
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
    for (PrGpuH264Sps* sps : v->sequenceSets)
        prMemoryFree(sps);
    for (PrGpuH264Pps* pps : v->pictureSets)
        prMemoryFree(pps);
    for (const VulkanRetiredParameters& r : v->retired)
        v->vk.DestroyVideoSessionParametersKHR(v->vkDevice, r.parameters, nullptr);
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
    if (v->session != VK_NULL_HANDLE)
        v->vk.DestroyVideoSessionKHR(v->vkDevice, v->session, nullptr);
    for (VkDeviceMemory memory : v->sessionMemory)
        v->vk.FreeMemory(v->vkDevice, memory, nullptr);
    v->sessionMemory.reset();
    prMemoryFree(v);
}

// Returns the extent of a sequence's pictures as they decode: whole macroblocks, of frames.
PrUVec2 codedExtentOf(const PrGpuH264Sps& sps) {
    return PrUVec2{uint32_t(sps.picWidthInMbs) * 16, uint32_t(sps.picHeightInMapUnits) * 16};
}

PrStatus decodeH264(PrGpuVideoDecoder* decoder, const PrGpuH264Picture* picture, PrGpuTexture* out) {
    VulkanVideo& v = *static_cast<VulkanVideo*>(decoder);
    // A sequence of another extent, or of fields, needs a decoder of its own.
    PrUVec2 coded = codedExtentOf(*picture->sps);
    if (coded.x != v.coded.x || coded.y != v.coded.y || !picture->sps->frameMbsOnly || picture->slot >= v.slots)
        return PrStatus_NotSupported;
    VulkanFrame* frame = nullptr;
    PrStatus status = frameTake(v, &frame);
    if (status != PrStatus_Ok)
        return status;
    VulkanOutput* output = nullptr;
    status = outputTake(v, &output);
    if (status != PrStatus_Ok)
        return status;
    uint64_t done = 0;
    status = decodePicture(v, *picture, output, *frame, &done);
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
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Gbr8Biplanar420, coded, PrGpuTextureUsageFlag_Sampled);
    status = prGpuTextureAdopt(v.device, &native, &desc, outputReleased, output, out);
    if (status != PrStatus_Ok)
        outputDrop(output);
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
            found = formats.data[i].format == kPictureFormat && (formats.data[i].imageCreateFlags & flags) == flags;
    }
    formats.reset();
    return found;
}

// Creates the session for the sequence of `sps`, its decoded picture buffer, and what each decode records with.
PrStatus createSession(VulkanVideo& v, const PrGpuVideoDecoderDesc& desc) {
    const PrGpuVideoProfile& profile = desc.profile;
    if (profile.codec != PrGpuVideoCodec_H264 || profile.chromaFormatIdc != 1 || profile.bitDepth != 8)
        return PrStatus_NotSupported;
    v.h264Profile = VkVideoDecodeH264ProfileInfoKHR{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR,
        .stdProfileIdc = StdVideoH264ProfileIdc(profile.profileIdc),
        .pictureLayout = VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR,
    };
    v.profile = VkVideoProfileInfoKHR{
        .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR,
        .pNext = &v.h264Profile,
        .videoCodecOperation = VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
        .chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
        .lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
        .chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
    };
    v.profiles = VkVideoProfileListInfoKHR{
        .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR,
        .profileCount = 1,
        .pProfiles = &v.profile,
    };
    VkVideoDecodeH264CapabilitiesKHR h264Capabilities{.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_CAPABILITIES_KHR};
    VkVideoDecodeCapabilitiesKHR decodeCapabilities{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR,
        .pNext = &h264Capabilities,
    };
    VkVideoCapabilitiesKHR capabilities{
        .sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR,
        .pNext = &decodeCapabilities,
    };
    if (v.vk.GetPhysicalDeviceVideoCapabilitiesKHR(v.physical, &v.profile, &capabilities) != VK_SUCCESS)
        return PrStatus_NotSupported;
    v.coded = desc.extent;
    v.references = desc.references;
    v.slots = desc.slots;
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
    v.bitstreamOffsetAlignment = capabilities.minBitstreamBufferOffsetAlignment;
    v.bitstreamSizeAlignment = capabilities.minBitstreamBufferSizeAlignment;
    if (v.bitstreamSizeAlignment == 0)
        v.bitstreamSizeAlignment = 1;
    v.pictureGranularity = capabilities.pictureAccessGranularity;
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
        .pictureFormat = kPictureFormat,
        .maxCodedExtent = capabilities.maxCodedExtent,
        .referencePictureFormat = kPictureFormat,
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
    if (d->decodeQueue == VK_NULL_HANDLE || desc->profile.codec != PrGpuVideoCodec_H264 ||
            (d->decodeOperations & VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR) == 0)
        return PrStatus_NotSupported;
    VulkanVideo* v = allocZeroed<VulkanVideo>();
    v->device = device;
    v->destroyFn = videoDestroy;
    v->decodeH264Fn = decodeH264;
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
