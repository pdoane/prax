// H.264 decoding with Vulkan Video, on the decode queue of a lib/gpu device (PrGpuNativeVulkanDevice::decodeQueue).
//
// The decoder holds the decoded picture buffer in the layers of one image, which every implementation takes, and
// decodes each picture into an output image of its own, which it adopts into lib/gpu as the picture's texture. An image
// of the buffer is then never a picture that the media layer holds while it plays, so the buffer has one slot a
// reference frame. The implementation must write outputs apart from the buffer
// (VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_DISTINCT_BIT_KHR). Each decode waits for its work, as a sample decoder's
// decode gives its picture during the call.

#include "media/src/media_vulkan_video.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/media_h264.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"

#include "media/src/media_gpu_picture.h"

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

namespace pr_impl {

namespace {

// The Vulkan functions of the decoder: those of the instance, and those of the device.
#define PR_VULKAN_VIDEO_INSTANCE_FUNCTIONS(X) \
    X(GetDeviceProcAddr) \
    X(GetPhysicalDeviceMemoryProperties) \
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
    X(CmdDecodeVideoKHR) \
    X(CmdEndVideoCodingKHR) \
    X(CmdPipelineBarrier2) \
    X(CreateBuffer) \
    X(CreateCommandPool) \
    X(CreateFence) \
    X(CreateImage) \
    X(CreateImageView) \
    X(CreateVideoSessionKHR) \
    X(CreateVideoSessionParametersKHR) \
    X(DestroyBuffer) \
    X(DestroyCommandPool) \
    X(DestroyFence) \
    X(DestroyImage) \
    X(DestroyImageView) \
    X(DestroyVideoSessionKHR) \
    X(DestroyVideoSessionParametersKHR) \
    X(EndCommandBuffer) \
    X(FreeMemory) \
    X(GetBufferMemoryRequirements) \
    X(GetImageMemoryRequirements) \
    X(GetVideoSessionMemoryRequirementsKHR) \
    X(MapMemory) \
    X(QueueSubmit2) \
    X(ResetCommandBuffer) \
    X(ResetFences) \
    X(WaitForFences)

struct VulkanVideoFunctions {
#define PR_VULKAN_VIDEO_DECLARE(name) PFN_vk##name name;
    PR_VULKAN_VIDEO_INSTANCE_FUNCTIONS(PR_VULKAN_VIDEO_DECLARE)
    PR_VULKAN_VIDEO_DEVICE_FUNCTIONS(PR_VULKAN_VIDEO_DECLARE)
#undef PR_VULKAN_VIDEO_DECLARE
};

// The format of the pictures: 8-bit 4:2:0 in two planes, of which lib/gpu adopts each.
constexpr VkFormat kPictureFormat = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;

// An output image, which the picture's texture holds, and which goes once lib/gpu is done with the texture.
struct VulkanOutput {
    VkDevice device;
    PFN_vkDestroyImage destroyImage;
    PFN_vkFreeMemory freeMemory;
    VkImage image;
    VkDeviceMemory memory;
};

void outputRelease(void* PR_NULLABLE context) {
    VulkanOutput* output = static_cast<VulkanOutput*>(context);
    output->destroyImage(output->device, output->image, nullptr);
    output->freeMemory(output->device, output->memory, nullptr);
    prMemoryFree(output);
}

struct VulkanVideo : PrMediaSampleDecoder {
    PrGpuDevice* gpu;
    VulkanVideoFunctions vk;
    VkPhysicalDevice physical;
    VkDevice device;
    VkQueue queue;
    uint32_t family;                    // of `queue`
    uint32_t graphicsFamily;            // of the device's own queue, which samples the pictures
    PrMutex* lock;                      // held while the decoder submits to the queue
    VkPhysicalDeviceMemoryProperties memoryProperties;

    PrMediaH264Decoder* h264;
    uint32_t lengthSize;
    PrUVec2 coded;                      // of the session's pictures
    uint32_t slots;
    uint32_t references;                // the most active reference pictures

    VkVideoDecodeH264ProfileInfoKHR h264Profile;
    VkVideoProfileInfoKHR profile;
    VkVideoProfileListInfoKHR profiles;
    VkDeviceSize bitstreamOffsetAlignment;
    VkDeviceSize bitstreamSizeAlignment;
    VkExtent2D pictureGranularity;

    VkVideoSessionKHR session;
    RawArray<VkDeviceMemory> sessionMemory;
    bool sessionReset;                  // the session was reset, as its first coding must

    // The session's parameters, made for the parameter sets of the picture that last decoded.
    VkVideoSessionParametersKHR parameters;
    PrMediaH264Sps parametersSps;
    PrMediaH264Pps parametersPps;

    // The decoded picture buffer, a layer a slot, and whether it has left its initial layout.
    VkImage dpb;
    VkDeviceMemory dpbMemory;
    VkImageView dpbView;
    bool dpbReady;

    // The bitstream of a picture, in host memory that the device reads.
    VkBuffer bitstream;
    VkDeviceMemory bitstreamMemory;
    uint8_t* PR_NULLABLE mapped;
    VkDeviceSize bitstreamSize;

    VkCommandPool pool;
    VkCommandBuffer commands;
    VkFence fence;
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
    return v.vk.AllocateMemory(v.device, &info, nullptr, out) == VK_SUCCESS;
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

// The std structures of a pair of parameter sets, which the session's parameters copy.
struct StdParameterSets {
    StdVideoH264SequenceParameterSetVui vui;
    StdVideoH264ScalingLists spsLists;
    StdVideoH264SequenceParameterSet sps;
    StdVideoH264ScalingLists ppsLists;
    StdVideoH264PictureParameterSet pps;
};

void stdScalingLists(uint16_t present, uint16_t useDefault, const PrMediaH264ScalingLists& lists,
        StdVideoH264ScalingLists* out) {
    out->scaling_list_present_mask = present;
    out->use_default_scaling_matrix_mask = useDefault;
    prMemCopy(out->ScalingList4x4, lists.list4x4, sizeof(lists.list4x4));
    prMemCopy(out->ScalingList8x8, lists.list8x8, sizeof(lists.list8x8));
}

void stdParameterSets(const PrMediaH264Sps& s, const PrMediaH264Pps& p, StdParameterSets* out) {
    *out = StdParameterSets{};
    const PrMediaH264Vui& u = s.vui;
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
    stdScalingLists(s.scalingListPresent, s.scalingListDefault, s.scalingLists, &out->spsLists);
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
    out->sps.pScalingLists = s.scalingMatrixPresent ? &out->spsLists : nullptr;
    out->sps.pSequenceParameterSetVui = s.vuiParametersPresent ? &out->vui : nullptr;
    stdScalingLists(p.scalingListPresent, p.scalingListDefault, p.scalingLists, &out->ppsLists);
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
    out->pps.pScalingLists = p.scalingMatrixPresent ? &out->ppsLists : nullptr;
}

// Makes the session's parameters for the parameter sets of `picture`, unless they are those of the last.
bool updateParameters(VulkanVideo& v, const PrMediaH264Picture& picture) {
    if (v.parameters != VK_NULL_HANDLE && prMemEquals(&v.parametersSps, picture.sps, sizeof(PrMediaH264Sps)) &&
            prMemEquals(&v.parametersPps, picture.pps, sizeof(PrMediaH264Pps)))
        return true;
    StdParameterSets sets;
    stdParameterSets(*picture.sps, *picture.pps, &sets);
    VkVideoDecodeH264SessionParametersAddInfoKHR add{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR,
        .stdSPSCount = 1,
        .pStdSPSs = &sets.sps,
        .stdPPSCount = 1,
        .pStdPPSs = &sets.pps,
    };
    VkVideoDecodeH264SessionParametersCreateInfoKHR h264{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_SESSION_PARAMETERS_CREATE_INFO_KHR,
        .maxStdSPSCount = 1,
        .maxStdPPSCount = 1,
        .pParametersAddInfo = &add,
    };
    VkVideoSessionParametersCreateInfoKHR info{
        .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR,
        .pNext = &h264,
        .videoSession = v.session,
    };
    VkVideoSessionParametersKHR made = VK_NULL_HANDLE;
    if (v.vk.CreateVideoSessionParametersKHR(v.device, &info, nullptr, &made) != VK_SUCCESS)
        return false;
    // The last decode is done, so its parameters go.
    if (v.parameters != VK_NULL_HANDLE)
        v.vk.DestroyVideoSessionParametersKHR(v.device, v.parameters, nullptr);
    v.parameters = made;
    v.parametersSps = *picture.sps;
    v.parametersPps = *picture.pps;
    return true;
}

// Makes the bitstream buffer hold at least `size` bytes.
bool reserveBitstream(VulkanVideo& v, VkDeviceSize size) {
    if (v.bitstreamSize >= size)
        return true;
    if (v.bitstream != VK_NULL_HANDLE) {
        v.vk.DestroyBuffer(v.device, v.bitstream, nullptr);
        v.vk.FreeMemory(v.device, v.bitstreamMemory, nullptr);
        v.bitstream = VK_NULL_HANDLE;
        v.bitstreamMemory = VK_NULL_HANDLE;
        v.mapped = nullptr;
        v.bitstreamSize = 0;
    }
    VkDeviceSize reserved = size < 65536 ? 65536 : size * 2;
    reserved = alignUp(reserved, v.bitstreamSizeAlignment);
    VkBufferCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = &v.profiles,
        .size = reserved,
        .usage = VK_BUFFER_USAGE_VIDEO_DECODE_SRC_BIT_KHR,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    if (v.vk.CreateBuffer(v.device, &info, nullptr, &v.bitstream) != VK_SUCCESS)
        return false;
    VkMemoryRequirements requirements{};
    v.vk.GetBufferMemoryRequirements(v.device, v.bitstream, &requirements);
    VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    void* mapped = nullptr;
    if (!allocate(v, requirements, host, 0, &v.bitstreamMemory) ||
            v.vk.BindBufferMemory(v.device, v.bitstream, v.bitstreamMemory, 0) != VK_SUCCESS ||
            v.vk.MapMemory(v.device, v.bitstreamMemory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS)
        return false;
    v.mapped = static_cast<uint8_t*>(mapped);
    v.bitstreamSize = reserved;
    return true;
}

// Creates an image of the pictures' format for `usage`, with `layers` layers, in device memory.
bool createImage(VulkanVideo& v, VkImageUsageFlags usage, uint32_t layers, bool sampled, VkImage* image, VkDeviceMemory* memory) {
    // A picture that lib/gpu samples is read through its planes in their own formats (prGpuTextureAdopt), by the
    // device's own queue as well as the decode queue.
    uint32_t families[2] = {v.family, v.graphicsFamily};
    bool shared = sampled && v.family != v.graphicsFamily;
    VkImageCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = &v.profiles,
        .flags = sampled ? VkImageCreateFlags(VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT) : 0,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = kPictureFormat,
        .extent = VkExtent3D{v.coded.x, v.coded.y, 1},
        .mipLevels = 1,
        .arrayLayers = layers,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage,
        .sharingMode = shared ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = shared ? 2u : 0u,
        .pQueueFamilyIndices = shared ? families : nullptr,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (v.vk.CreateImage(v.device, &info, nullptr, image) != VK_SUCCESS)
        return false;
    VkMemoryRequirements requirements{};
    v.vk.GetImageMemoryRequirements(v.device, *image, &requirements);
    if (!allocate(v, requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, memory)) {
        v.vk.DestroyImage(v.device, *image, nullptr);
        return false;
    }
    if (v.vk.BindImageMemory(v.device, *image, *memory, 0) != VK_SUCCESS) {
        v.vk.DestroyImage(v.device, *image, nullptr);
        v.vk.FreeMemory(v.device, *memory, nullptr);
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
    return v.vk.CreateImageView(v.device, &info, nullptr, out) == VK_SUCCESS;
}

// Returns the barrier of an image's layers from one layout to another.
VkImageMemoryBarrier2 layoutBarrier(VkImage image, uint32_t layers, VkImageLayout from, VkImageLayout to,
        VkPipelineStageFlags2 sourceStages, VkAccessFlags2 source, VkAccessFlags2 target) {
    return VkImageMemoryBarrier2{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = sourceStages,
        .srcAccessMask = source,
        .dstStageMask = VK_PIPELINE_STAGE_2_VIDEO_DECODE_BIT_KHR,
        .dstAccessMask = target,
        .oldLayout = from,
        .newLayout = to,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = VkImageSubresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers},
    };
}

void pipelineBarrier(VulkanVideo& v, const VkImageMemoryBarrier2* barriers, uint32_t count) {
    VkDependencyInfo dependency{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = count,
        .pImageMemoryBarriers = barriers,
    };
    v.vk.CmdPipelineBarrier2(v.commands, &dependency);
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

// Returns true if the picture's own marking makes it a long-term reference picture (itu-t-h264 8.2.5.1).
bool marksLongTerm(const PrMediaH264Picture& picture) {
    if (picture.idr)
        return picture.header.longTermReference;
    for (uint32_t i = 0; i < picture.header.mmcoCount; ++i) {
        if (picture.header.mmcos[i].operation == 6)
            return true;
    }
    return false;
}

// Records, submits and waits for the decode of `picture` into a new output image, which it writes to `out`.
bool decodePicture(VulkanVideo& v, const PrMediaH264Picture& picture, VulkanOutput* out) {
    if (!updateParameters(v, picture))
        return false;
    VkDeviceSize size = alignUp(VkDeviceSize(picture.bitstream.size), v.bitstreamSizeAlignment);
    if (!reserveBitstream(v, size))
        return false;
    prMemCopy(v.mapped, picture.bitstream.data, picture.bitstream.size);
    prMemZero(v.mapped + picture.bitstream.size, size_t(size - picture.bitstream.size));

    VkImageUsageFlags outputUsage = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR | VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!createImage(v, outputUsage, 1, true, &out->image, &out->memory))
        return false;
    VkImageView outputView = VK_NULL_HANDLE;
    if (!createView(v, out->image, VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR, 1, &outputView)) {
        outputRelease(out);
        return false;
    }

    // The reference pictures that exist, each in its slot, and the slot of the picture if it is a reference picture.
    VulkanSlot references[kPrMediaH264MaxReferences + 1];
    uint32_t referenceCount = 0;
    for (uint32_t i = 0; i < picture.referenceCount; ++i) {
        const PrMediaH264Reference& r = picture.references[i];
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
    currentStd.flags.used_for_long_term_reference = marksLongTerm(picture);
    currentStd.FrameNum = uint16_t(picture.header.frameNum);
    currentStd.PicOrderCnt[0] = picture.topFieldOrderCnt;
    currentStd.PicOrderCnt[1] = picture.bottomFieldOrderCnt;
    VulkanSlot setup{};
    describeSlot(v, picture.slot, currentStd, &setup);
    // The coding activates the slot of a picture that becomes a reference, as a slot of index -1.
    VkVideoReferenceSlotInfoKHR coding[kPrMediaH264MaxReferences + 1];
    for (uint32_t i = 0; i < referenceCount; ++i)
        coding[i] = references[i].slot;
    uint32_t codingCount = referenceCount;
    if (picture.reference) {
        coding[codingCount] = setup.slot;
        coding[codingCount].slotIndex = -1;
        ++codingCount;
    }

    v.vk.ResetCommandBuffer(v.commands, 0);
    VkCommandBufferBeginInfo begin{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    v.vk.BeginCommandBuffer(v.commands, &begin);
    VkImageMemoryBarrier2 before[2];
    uint32_t beforeCount = 0;
    before[beforeCount++] = layoutBarrier(out->image, 1, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_VIDEO_DECODE_DST_KHR, VK_PIPELINE_STAGE_2_NONE, 0, VK_ACCESS_2_VIDEO_DECODE_WRITE_BIT_KHR);
    if (!v.dpbReady) {
        before[beforeCount++] = layoutBarrier(v.dpb, v.slots, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR, VK_PIPELINE_STAGE_2_NONE, 0,
            VK_ACCESS_2_VIDEO_DECODE_READ_BIT_KHR | VK_ACCESS_2_VIDEO_DECODE_WRITE_BIT_KHR);
        v.dpbReady = true;
    }
    pipelineBarrier(v, before, beforeCount);

    VkVideoBeginCodingInfoKHR beginCoding{
        .sType = VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR,
        .videoSession = v.session,
        .videoSessionParameters = v.parameters,
        .referenceSlotCount = codingCount,
        .pReferenceSlots = coding,
    };
    v.vk.CmdBeginVideoCodingKHR(v.commands, &beginCoding);
    if (!v.sessionReset) {
        VkVideoCodingControlInfoKHR reset{
            .sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR,
            .flags = VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR,
        };
        v.vk.CmdControlVideoCodingKHR(v.commands, &reset);
        v.sessionReset = true;
    }
    const PrMediaH264SliceHeader& h = picture.header;
    StdVideoDecodeH264PictureInfo std{};
    std.flags.is_intra = h.sliceType == 2 || h.sliceType == 4;
    std.flags.IdrPicFlag = picture.idr;
    std.flags.is_reference = picture.reference;
    std.seq_parameter_set_id = picture.pps->spsId;
    std.pic_parameter_set_id = picture.pps->id;
    std.frame_num = uint16_t(h.frameNum);
    std.idr_pic_id = uint16_t(h.idrPicId);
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
        .srcBuffer = v.bitstream,
        .srcBufferOffset = 0,
        .srcBufferRange = size,
        .dstPictureResource = VkVideoPictureResourceInfoKHR{
            .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
            .codedExtent = VkExtent2D{v.coded.x, v.coded.y},
            .imageViewBinding = outputView,
        },
        .pSetupReferenceSlot = picture.reference ? &setup.slot : nullptr,
        .referenceSlotCount = referenceCount,
        .pReferenceSlots = coding,
    };
    v.vk.CmdDecodeVideoKHR(v.commands, &decode);
    VkVideoEndCodingInfoKHR endCoding{.sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR};
    v.vk.CmdEndVideoCodingKHR(v.commands, &endCoding);
    // The output leaves in the layout of shader reads (prGpuTextureAdopt).
    VkImageMemoryBarrier2 after = layoutBarrier(out->image, 1, VK_IMAGE_LAYOUT_VIDEO_DECODE_DST_KHR,
        VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_VIDEO_DECODE_BIT_KHR,
        VK_ACCESS_2_VIDEO_DECODE_WRITE_BIT_KHR, 0);
    after.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    pipelineBarrier(v, &after, 1);
    v.vk.EndCommandBuffer(v.commands);

    VkCommandBufferSubmitInfo submitCommands{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
        .commandBuffer = v.commands,
    };
    VkSubmitInfo2 submit{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .commandBufferInfoCount = 1,
        .pCommandBufferInfos = &submitCommands,
    };
    v.vk.ResetFences(v.device, 1, &v.fence);
    prMutexLock(v.lock);
    VkResult submitted = v.vk.QueueSubmit2(v.queue, 1, &submit, v.fence);
    prMutexUnlock(v.lock);
    bool done = submitted == VK_SUCCESS && v.vk.WaitForFences(v.device, 1, &v.fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS;
    v.vk.DestroyImageView(v.device, outputView, nullptr);
    if (!done)
        outputRelease(out);
    return done;
}

void videoDestroy(PrMediaSampleDecoder* decoder) {
    VulkanVideo* v = static_cast<VulkanVideo*>(decoder);
    if (v->fence != VK_NULL_HANDLE)
        v->vk.DestroyFence(v->device, v->fence, nullptr);
    if (v->pool != VK_NULL_HANDLE)
        v->vk.DestroyCommandPool(v->device, v->pool, nullptr);
    if (v->bitstream != VK_NULL_HANDLE)
        v->vk.DestroyBuffer(v->device, v->bitstream, nullptr);
    if (v->bitstreamMemory != VK_NULL_HANDLE)
        v->vk.FreeMemory(v->device, v->bitstreamMemory, nullptr);
    if (v->dpbView != VK_NULL_HANDLE)
        v->vk.DestroyImageView(v->device, v->dpbView, nullptr);
    if (v->dpb != VK_NULL_HANDLE)
        v->vk.DestroyImage(v->device, v->dpb, nullptr);
    if (v->dpbMemory != VK_NULL_HANDLE)
        v->vk.FreeMemory(v->device, v->dpbMemory, nullptr);
    if (v->parameters != VK_NULL_HANDLE)
        v->vk.DestroyVideoSessionParametersKHR(v->device, v->parameters, nullptr);
    if (v->session != VK_NULL_HANDLE)
        v->vk.DestroyVideoSessionKHR(v->device, v->session, nullptr);
    for (VkDeviceMemory memory : v->sessionMemory)
        v->vk.FreeMemory(v->device, memory, nullptr);
    v->sessionMemory.reset();
    prMediaH264DecoderDestroy(v->h264);
    prMemoryFree(v);
}

bool videoDecode(PrMediaSampleDecoder* decoder, const PrMediaBufferedFrame* frame, const PrMediaSampleSink* sink) {
    VulkanVideo& v = *static_cast<VulkanVideo*>(decoder);
    PrMediaH264Picture picture{};
    if (prMediaH264DecoderDecode(v.h264, frame->bytes, v.lengthSize, &picture) != PrStatus_Ok)
        return false;
    if (picture.sliceCount == 0)
        return true;
    // A sequence of another extent needs a session of its own, which the decoder of its track makes.
    PrUVec2 coded = prMediaH264CodedExtent(picture.sps);
    if (coded.x != v.coded.x || coded.y != v.coded.y || picture.slots > v.slots)
        return false;
    VulkanOutput* output = allocZeroed<VulkanOutput>();
    *output = VulkanOutput{.device = v.device, .destroyImage = v.vk.DestroyImage, .freeMemory = v.vk.FreeMemory};
    if (!decodePicture(v, picture, output)) {
        prMemoryFree(output);
        return false;
    }
    PrGpuNativeTexture native{
        .kind = PrGpuNativeTextureKind_Vulkan,
        .vulkan = reinterpret_cast<uint64_t>(output->image),
    };
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Gbr8Biplanar420, coded, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    if (prGpuTextureAdopt(v.gpu, &native, &desc, outputRelease, output, &texture) != PrStatus_Ok) {
        outputRelease(output);
        return false;
    }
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
    prMediaH264DecoderReset(static_cast<VulkanVideo*>(decoder)->h264);
}

// Loads the functions, and fails if one is missing.
bool loadFunctions(VulkanVideo& v, const PrGpuNativeVulkanDevice& native) {
    PFN_vkGetInstanceProcAddr getInstance = reinterpret_cast<PFN_vkGetInstanceProcAddr>(native.getInstanceProcAddr);
    VkInstance instance = static_cast<VkInstance>(native.instance);
    bool loaded = true;
#define PR_VULKAN_VIDEO_LOAD_INSTANCE(name) \
    v.vk.name = reinterpret_cast<PFN_vk##name>(getInstance(instance, "vk" #name)); \
    loaded = loaded && v.vk.name != nullptr;
    PR_VULKAN_VIDEO_INSTANCE_FUNCTIONS(PR_VULKAN_VIDEO_LOAD_INSTANCE)
#undef PR_VULKAN_VIDEO_LOAD_INSTANCE
    if (!loaded)
        return false;
#define PR_VULKAN_VIDEO_LOAD_DEVICE(name) \
    v.vk.name = reinterpret_cast<PFN_vk##name>(v.vk.GetDeviceProcAddr(v.device, "vk" #name)); \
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
PrStatus createSession(VulkanVideo& v, const PrMediaH264Sps& sps) {
    if (sps.chromaFormatIdc != 1 || sps.bitDepthLuma != 8 || sps.bitDepthChroma != 8 || !sps.frameMbsOnly)
        return PrStatus_NotSupported;
    v.h264Profile = VkVideoDecodeH264ProfileInfoKHR{
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR,
        .stdProfileIdc = StdVideoH264ProfileIdc(sps.profileIdc),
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
    v.coded = prMediaH264CodedExtent(&sps);
    v.references = sps.maxNumRefFrames > 0 ? sps.maxNumRefFrames : 1;
    v.slots = v.references + 1;
    bool fits = v.coded.x >= capabilities.minCodedExtent.width && v.coded.y >= capabilities.minCodedExtent.height &&
        v.coded.x <= capabilities.maxCodedExtent.width && v.coded.y <= capabilities.maxCodedExtent.height &&
        v.slots <= capabilities.maxDpbSlots && v.references <= capabilities.maxActiveReferencePictures &&
        levelOf(sps.levelIdc) <= h264Capabilities.maxLevelIdc;
    bool distinct = (decodeCapabilities.flags & VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_DISTINCT_BIT_KHR) != 0;
    if (!fits || !distinct)
        return PrStatus_NotSupported;
    v.bitstreamOffsetAlignment = capabilities.minBitstreamBufferOffsetAlignment;
    v.bitstreamSizeAlignment = capabilities.minBitstreamBufferSizeAlignment;
    if (v.bitstreamSizeAlignment == 0)
        v.bitstreamSizeAlignment = 1;
    v.pictureGranularity = capabilities.pictureAccessGranularity;
    VkImageUsageFlags outputUsage = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR | VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImageCreateFlags planes = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    if (!supportsFormat(v, outputUsage, planes) || !supportsFormat(v, VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR, 0))
        return PrStatus_NotSupported;

    VkVideoSessionCreateInfoKHR info{
        .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR,
        .queueFamilyIndex = v.family,
        .pVideoProfile = &v.profile,
        .pictureFormat = kPictureFormat,
        .maxCodedExtent = VkExtent2D{v.coded.x, v.coded.y},
        .referencePictureFormat = kPictureFormat,
        .maxDpbSlots = v.slots,
        .maxActiveReferencePictures = v.references,
        .pStdHeaderVersion = &capabilities.stdHeaderVersion,
    };
    if (v.vk.CreateVideoSessionKHR(v.device, &info, nullptr, &v.session) != VK_SUCCESS)
        return PrStatus_NotSupported;
    uint32_t count = 0;
    v.vk.GetVideoSessionMemoryRequirementsKHR(v.device, v.session, &count, nullptr);
    RawArray<VkVideoSessionMemoryRequirementsKHR> requirements;
    requirements.resize(count);
    for (uint32_t i = 0; i < count; ++i)
        requirements.data[i] = VkVideoSessionMemoryRequirementsKHR{
            .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_MEMORY_REQUIREMENTS_KHR,
        };
    v.vk.GetVideoSessionMemoryRequirementsKHR(v.device, v.session, &count, requirements.data);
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
    if (bound && v.vk.BindVideoSessionMemoryKHR(v.device, v.session, binds.count, binds.data) != VK_SUCCESS)
        bound = false;
    requirements.reset();
    binds.reset();
    if (!bound)
        return PrStatus_Limit;

    if (!createImage(v, VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR, v.slots, false, &v.dpb, &v.dpbMemory) ||
            !createView(v, v.dpb, VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR, v.slots, &v.dpbView))
        return PrStatus_Limit;
    VkCommandPoolCreateInfo poolInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = v.family,
    };
    if (v.vk.CreateCommandPool(v.device, &poolInfo, nullptr, &v.pool) != VK_SUCCESS)
        return PrStatus_Limit;
    VkCommandBufferAllocateInfo bufferInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = v.pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    VkFenceCreateInfo fenceInfo{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (v.vk.AllocateCommandBuffers(v.device, &bufferInfo, &v.commands) != VK_SUCCESS ||
            v.vk.CreateFence(v.device, &fenceInfo, nullptr, &v.fence) != VK_SUCCESS)
        return PrStatus_Limit;
    return PrStatus_Ok;
}

} // namespace

PrStatus mediaVulkanVideoDecoderCreate(const PrMediaTrackInfo* track, PrGpuDevice* device,
        PrMediaSampleDecoder* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrGpuNativeDevice native = prGpuDeviceNative(device);
    const PrGpuNativeVulkanDevice& vulkan = native.vulkan;
    bool h264 = prStringStartsWith(track->codec, "avc1") || prStringStartsWith(track->codec, "avc3");
    if (native.kind != PrGpuNativeDeviceKind_Vulkan || vulkan.decodeQueue == nullptr || !h264 ||
            (vulkan.decodeOperations & VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR) == 0)
        return PrStatus_NotSupported;
    PrMediaH264Config config{};
    if (!prMediaH264ConfigParse(track->config, &config))
        return PrStatus_InvalidData;
    // The session is made for the sequence of the record's first sequence parameter set.
    PrByteView sets[1];
    PrMediaH264Sps sps{};
    if (prMediaH264ConfigParameterSets(track->config, sets, 1) == 0 ||
            prMediaH264SpsParse(sets[0], &sps) != PrStatus_Ok)
        return PrStatus_NotSupported;

    VulkanVideo* v = allocZeroed<VulkanVideo>();
    v->destroyFn = videoDestroy;
    v->decodeFn = videoDecode;
    v->flushFn = videoFlush;
    v->gpu = device;
    v->physical = static_cast<VkPhysicalDevice>(vulkan.physicalDevice);
    v->device = static_cast<VkDevice>(vulkan.device);
    v->queue = static_cast<VkQueue>(vulkan.decodeQueue);
    v->family = vulkan.decodeQueueFamily;
    v->graphicsFamily = vulkan.queueFamily;
    v->lock = vulkan.decodeLock;
    v->lengthSize = config.lengthSize;
    v->h264 = prMediaH264DecoderCreate();
    PrStatus status = loadFunctions(*v, vulkan) ? PrStatus_Ok : PrStatus_NotSupported;
    if (status == PrStatus_Ok) {
        v->vk.GetPhysicalDeviceMemoryProperties(v->physical, &v->memoryProperties);
        status = prMediaH264DecoderConfigure(v->h264, track->config);
    }
    if (status == PrStatus_Ok)
        status = createSession(*v, sps);
    if (status != PrStatus_Ok) {
        videoDestroy(v);
        return status;
    }
    *out = v;
    return PrStatus_Ok;
}

} // namespace pr_impl
