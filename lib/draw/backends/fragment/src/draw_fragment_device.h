// The fragment renderer's work on a GPU device: the textures that frames request, the layers that they draw into, and
// the passes that draw their instances.

#pragma once

#include "pr/base.h"
#include "pr/draw_renderer.h"
#include "pr/gpu.h"

#include "draw/backends/fragment/src/draw_fragment_frame.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// What the renderer keeps on a device: its pipelines and samplers, the textures that frames requested, the textures of
// kept layers, the pool of layers, and the resources of each prepared frame.
struct FragmentDevice;

// Creates the renderer's state on `device`. Returns NotSupported if the device cannot run the renderer's shaders, and
// Lost if it is lost.
PrStatus fragmentDeviceCreate(PrGpuDevice* device, FragmentDevice* PR_NULLABLE* PR_NONNULL out);

// Frees the state. The device may still be executing work that reads it.
void fragmentDeviceDestroy(FragmentDevice* PR_NULLABLE device);

// Returns true if the device reads the target, so that instances that read the destination read it there rather than
// from snapshots of their layers (FragmentPass).
bool fragmentDeviceReadsTarget(const FragmentDevice* device);

// Returns true if the device's samplers read transparent black past a texture's edge (PrGpuFeatureFlag_BorderAddress).
// On a device without it, the samplers of FragmentAddress_Zero clamp, an Image paint that needs one reads its texels in
// the shader instead (FragmentImageRead_Texels), and a filter step reads a layer's texels past the texture's edge
// itself (FragmentReach_Texture).
bool fragmentDeviceAddressesBorder(const FragmentDevice* device);

// Returns true if the device reaches textures through slots, so that a draw's instances read one texture and one
// sampler in each slot (FragmentSlotTextures).
bool fragmentDeviceHasSlots(const FragmentDevice* device);

// Fills the counts of the device's work for the frame: its passes, its layers, its draws, and what each pipeline drew,
// as the device draws the frame, and the bytes of the layer textures in the pool. The other counts of `out` are left as
// they are.
void fragmentDeviceStats(const FragmentDevice* d, const FragmentFrame* frame, PrDrawStats* out);

// Frees the kept layers' textures that the frame releases, and carries out the frame's requests and its passes into
// layers, recording into `commands`, outside any pass. The texture of each of the frame's kept layers stays with the
// state for later frames once the frame has drawn it (FragmentLayer::kept). The render's pass draws into a texture of
// `format`. `beneath` gives the texture of the frame's beneath layer, or the function that draws into the layers of
// passes marked beneath. The frame's data lives in the command buffer's stream, so the frame renders into a pass of the
// same command buffer.
void fragmentDevicePrepare(FragmentDevice* d, const FragmentFrame* frame, PrGpuCommands* commands,
    PrPixelFormat format, const PrDrawBeneath* PR_NULLABLE beneath);

// Draws the frame's passes into the target, with the frame's pixel (0, 0) at `origin` of the host pass's attachments.
// Leaves the pass's viewport and scissor over the whole attachments.
void fragmentDeviceRender(FragmentDevice* d, const FragmentFrame* frame, PrGpuPass* pass, PrIVec2 origin);

// Frees the textures of the kept layers of the `count` texture numbers in `ids`, which a frame that is being destroyed
// kept.
void fragmentDeviceReleaseKept(FragmentDevice* d, const uint32_t* ids, uint32_t count);

// Releases what the state keeps for a frame that is being destroyed, which may never have been prepared.
void fragmentDeviceReleaseFrame(FragmentDevice* d, const FragmentFrame* frame);

// Releases the textures and layers that the state created for frames. No frame is alive when it is called.
void fragmentDeviceDropResources(FragmentDevice* d);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
