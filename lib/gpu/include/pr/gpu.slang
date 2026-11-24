// The shaders' side of pr/gpu.h: handles to resources, the root data of a draw or a dispatch, and reading a pass's
// target. A shader includes this file (`#include "pr/gpu.slang"`), which cmake/shader_library.cmake compiles once for
// each backend with PR_GPU_METAL, PR_GPU_VULKAN, PR_GPU_D3D12, PR_GPU_D3D11 or PR_GPU_WEBGPU defined to 1.
//
// A shader declares its root data as structures of its own, with the macros below:
//
//     PR_GPU_PUSH(Push, push);                // at most kPrGpuMaxPushBytes, set by prGpuCommandsSetPush
//     PR_GPU_UNIFORMS(Uniforms, uniforms);    // at most kPrGpuMaxUniformBytes, set by prGpuCommandsSetUniforms
//
// A field that names a resource is a u32 handle: a buffer's or a texture's id, a sampler's id, or a storage handle
// (prGpuBufferStorageHandle, prGpuTextureStorageHandle). A shader reads handles from any data that it can read,
// including another resource, and turns one into its resource with prGpuGet<T>(handle).
//
// A buffer holds data of any type at byte offsets. A shader reads a value of type T with prGpuLoad<T>(buffer, offset),
// and writes through RWByteAddressBuffer. T lays out as a C structure does when each of its fields lies at a multiple
// of its alignment (16 bytes for a 4-vector, 8 for a 2-vector, 4 for a scalar) with no 3-vectors, and its size is a
// multiple of its largest alignment. `offset` is a multiple of T's alignment. The loads of the fields that a shader
// uses are then as wide as the hardware allows.

#pragma once

#if !defined(PR_GPU_METAL) && !defined(PR_GPU_VULKAN) && !defined(PR_GPU_D3D12) && !defined(PR_GPU_D3D11) && \
    !defined(PR_GPU_WEBGPU)
#error "pr/gpu.slang is compiled for one backend, which PR_GPU_<BACKEND> names"
#endif

// The root data. Push data is push constants on Vulkan, root constants on Direct3D 12, and a buffer of the command
// buffer's stream on Metal and WebGPU, which WebGPU binds at group 0. Uniforms are a uniform buffer in the stream
// everywhere, which the hardware reads through its constant path. Vulkan and WebGPU bind them at binding 0 of the
// slots' set (PR_GPU_SLOT_SET).
//
// Root data lays out as C lays it out under the rules of buffers above, and also under the constant buffer packing of
// Direct3D 12 and Vulkan's std140: an array's elements, and a structure, start at multiples of 16 bytes, and a field
// does not straddle one. So an array is of 4-vectors, or of structures whose size is a multiple of 16 bytes, and a
// structure inside root data starts at a multiple of 16 bytes. cmake/shader_library.cmake checks each library's root
// data against that rule.
#if defined(PR_GPU_WEBGPU)
#define PR_GPU_PUSH(Type, name) [[vk::binding(0, 0)]] ConstantBuffer<Type> name : register(b0)
#else
#define PR_GPU_PUSH(Type, name) [[vk::push_constant]] ConstantBuffer<Type> name : register(b0)
#endif
#define PR_GPU_UNIFORMS(Type, name) [[vk::binding(0, PR_GPU_SLOT_SET)]] ConstantBuffer<Type> name : register(b1)

// A vertex attribute: a field of the structure that a vertex shader takes, at the location `at`, which the pipeline's
// vertex layout fills from vertex buffers (PrGpuVertexLayout). `at` is a literal number below
// kPrGpuMaxVertexAttributes. Every target reads the location, and Direct3D 12 reads the semantic ATTRIBUTE<at> as well.
//
//     struct Vertex {
//         PR_GPU_ATTRIBUTE(float2, position, 0);
//         PR_GPU_ATTRIBUTE(float4, color, 1);
//     };
#define PR_GPU_ATTRIBUTE(Type, name, at) [[vk::location(at)]] Type name : ATTRIBUTE##at

// The slots, which every device has: the resources bound to a command buffer's slots (prGpuCommandsSetBuffer and the
// others), declared as globals of the shader at a slot of each kind. `slot` is the slot's number in the pipeline, below
// the device's limit of the kind (pr/gpu.h's PrGpuSlotLimits). It is a literal, or a macro that expands to one, because
// each target pastes it into a register's name.
//
//     PR_GPU_BUFFER(ByteAddressBuffer, vertices, 0);          // a Buffer slot, read
//     PR_GPU_RW_BUFFER(RWByteAddressBuffer, counts, 0);       // an RwBuffer slot, read and written
//     PR_GPU_TEXTURE(Texture2D<float4>, image, 0);            // a Texture slot, and its sampler as imageSampler
//     PR_GPU_RW_TEXTURE(WTexture2D<float4>, written, 0);      // an RwTexture slot, written
//
// A Buffer slot is a ByteAddressBuffer, and an RwBuffer slot is a RWByteAddressBuffer. Direct3D 11 views a buffer as
// structured only if the buffer was created for one stride, which a buffer of pr/gpu.h is not. A texture is any texture
// type. An RwTexture slot that a shader only writes is of a write-only type, such as WTexture2D, which every format
// that a device stores allows. One that a shader reads and writes, such as RWTexture2D, takes only the formats that the
// device reads and writes in place, which WebGPU and Metal without bindless limit to single 32-bit channels.
//
// Vulkan and WebGPU interleave the kinds in one set, PR_GPU_SLOT_SET, after the uniforms and the target. Slot n has the
// five bindings from 2 + 5n: a Buffer, an RwBuffer, a Texture's image and its sampler, and an RwTexture. A pipeline's
// layout holds only the bindings that its shaders declare. Every other target gives each kind a range of registers as
// long as the backend's limit of the kind, which the tables below list. A number past its table names no register, and
// a source that declares it does not compile for that target.
#define PR_GPU_PASTE_(a, b) a##b
#define PR_GPU_PASTE(a, b) PR_GPU_PASTE_(a, b)

#if defined(PR_GPU_WEBGPU)
#define PR_GPU_SLOT_SET 1
#else
#define PR_GPU_SLOT_SET 3
#endif

#define PR_GPU_BUFFER(Type, name, slot) \
    [[vk::binding(2 + 5 * (slot), PR_GPU_SLOT_SET)]] Type name PR_GPU_BUFFER_REGISTER(slot)
#define PR_GPU_RW_BUFFER(Type, name, slot) \
    [[vk::binding(3 + 5 * (slot), PR_GPU_SLOT_SET)]] Type name PR_GPU_RW_BUFFER_REGISTER(slot)
#define PR_GPU_TEXTURE(Type, name, slot)                                                      \
    [[vk::binding(4 + 5 * (slot), PR_GPU_SLOT_SET)]] Type name PR_GPU_TEXTURE_REGISTER(slot); \
    [[vk::binding(5 + 5 * (slot), PR_GPU_SLOT_SET)]] SamplerState name##Sampler PR_GPU_SAMPLER_REGISTER(slot)
#define PR_GPU_RW_TEXTURE(Type, name, slot)                                                     \
    [[vk::binding(6 + 5 * (slot), PR_GPU_SLOT_SET)]] PR_GPU_RW_TEXTURE_ATTRIBUTE(slot) Type name \
        PR_GPU_RW_TEXTURE_REGISTER(slot)

#if defined(PR_GPU_METAL)

// Metal binds every buffer in one table of 31, and every texture in another, which Slang chooses by the resource's type
// and numbers by the register. The tables below give each slot its index, as gpu_shared_metal.h's GpuMetalBinding and
// GpuMetalTextureBinding place them. Buffer slots take buffer indices 4 to 13 and RwBuffer slots 14 to 21, between the
// root data and heaps and the view base and vertex buffers. Texture slots take texture and sampler indices 0 to 15, and
// RwTexture slots texture indices 16 to 31. Metal ignores the spaces, which only keep Slang from taking a texture's
// index for a buffer's. Slang numbers read-write textures in the order of their declarations instead, so an RwTexture
// slot also names its index in an attribute, which the reflection keeps and cmake/shader_library.cmake moves the
// texture to.
[__AttributeUsage(_AttributeTargets.Var)]
struct PrGpuMetalTextureAttribute {
    int index;
};

#define PR_GPU_BUFFER_INDEX_0 4
#define PR_GPU_BUFFER_INDEX_1 5
#define PR_GPU_BUFFER_INDEX_2 6
#define PR_GPU_BUFFER_INDEX_3 7
#define PR_GPU_BUFFER_INDEX_4 8
#define PR_GPU_BUFFER_INDEX_5 9
#define PR_GPU_BUFFER_INDEX_6 10
#define PR_GPU_BUFFER_INDEX_7 11
#define PR_GPU_BUFFER_INDEX_8 12
#define PR_GPU_BUFFER_INDEX_9 13
#define PR_GPU_RW_BUFFER_INDEX_0 14
#define PR_GPU_RW_BUFFER_INDEX_1 15
#define PR_GPU_RW_BUFFER_INDEX_2 16
#define PR_GPU_RW_BUFFER_INDEX_3 17
#define PR_GPU_RW_BUFFER_INDEX_4 18
#define PR_GPU_RW_BUFFER_INDEX_5 19
#define PR_GPU_RW_BUFFER_INDEX_6 20
#define PR_GPU_RW_BUFFER_INDEX_7 21
#define PR_GPU_TEXTURE_INDEX_0 0
#define PR_GPU_TEXTURE_INDEX_1 1
#define PR_GPU_TEXTURE_INDEX_2 2
#define PR_GPU_TEXTURE_INDEX_3 3
#define PR_GPU_TEXTURE_INDEX_4 4
#define PR_GPU_TEXTURE_INDEX_5 5
#define PR_GPU_TEXTURE_INDEX_6 6
#define PR_GPU_TEXTURE_INDEX_7 7
#define PR_GPU_TEXTURE_INDEX_8 8
#define PR_GPU_TEXTURE_INDEX_9 9
#define PR_GPU_TEXTURE_INDEX_10 10
#define PR_GPU_TEXTURE_INDEX_11 11
#define PR_GPU_TEXTURE_INDEX_12 12
#define PR_GPU_TEXTURE_INDEX_13 13
#define PR_GPU_TEXTURE_INDEX_14 14
#define PR_GPU_TEXTURE_INDEX_15 15
#define PR_GPU_RW_TEXTURE_INDEX_0 16
#define PR_GPU_RW_TEXTURE_INDEX_1 17
#define PR_GPU_RW_TEXTURE_INDEX_2 18
#define PR_GPU_RW_TEXTURE_INDEX_3 19
#define PR_GPU_RW_TEXTURE_INDEX_4 20
#define PR_GPU_RW_TEXTURE_INDEX_5 21
#define PR_GPU_RW_TEXTURE_INDEX_6 22
#define PR_GPU_RW_TEXTURE_INDEX_7 23
#define PR_GPU_RW_TEXTURE_INDEX_8 24
#define PR_GPU_RW_TEXTURE_INDEX_9 25
#define PR_GPU_RW_TEXTURE_INDEX_10 26
#define PR_GPU_RW_TEXTURE_INDEX_11 27
#define PR_GPU_RW_TEXTURE_INDEX_12 28
#define PR_GPU_RW_TEXTURE_INDEX_13 29
#define PR_GPU_RW_TEXTURE_INDEX_14 30
#define PR_GPU_RW_TEXTURE_INDEX_15 31
#define PR_GPU_BUFFER_REGISTER(slot) : register(PR_GPU_PASTE(t, PR_GPU_BUFFER_INDEX_##slot), space1)
#define PR_GPU_RW_BUFFER_REGISTER(slot) : register(PR_GPU_PASTE(u, PR_GPU_RW_BUFFER_INDEX_##slot), space1)
#define PR_GPU_TEXTURE_REGISTER(slot) : register(PR_GPU_PASTE(t, PR_GPU_TEXTURE_INDEX_##slot), space2)
#define PR_GPU_SAMPLER_REGISTER(slot) : register(PR_GPU_PASTE(s, PR_GPU_TEXTURE_INDEX_##slot), space2)
#define PR_GPU_RW_TEXTURE_REGISTER(slot) : register(PR_GPU_PASTE(u, PR_GPU_RW_TEXTURE_INDEX_##slot), space2)
#define PR_GPU_RW_TEXTURE_ATTRIBUTE(slot) [PrGpuMetalTexture(PR_GPU_RW_TEXTURE_INDEX_##slot)]

#elif defined(PR_GPU_D3D11)

// Direct3D 11 has one space of registers of each kind, which the slots split. Buffer slots take t0 to t15, and Texture
// slots t16 to t31 with their samplers at s0 to s15. RwBuffer slots take u8 to u15, and RwTexture slots u16 to u23. A
// fragment shader shares the u registers with the pass's color attachments, which take u0 to u7. Feature level 11_0 has
// only those 8 u registers, so a device of that level has no RwBuffer or RwTexture slots.
#define PR_GPU_BUFFER_INDEX_0 0
#define PR_GPU_BUFFER_INDEX_1 1
#define PR_GPU_BUFFER_INDEX_2 2
#define PR_GPU_BUFFER_INDEX_3 3
#define PR_GPU_BUFFER_INDEX_4 4
#define PR_GPU_BUFFER_INDEX_5 5
#define PR_GPU_BUFFER_INDEX_6 6
#define PR_GPU_BUFFER_INDEX_7 7
#define PR_GPU_BUFFER_INDEX_8 8
#define PR_GPU_BUFFER_INDEX_9 9
#define PR_GPU_BUFFER_INDEX_10 10
#define PR_GPU_BUFFER_INDEX_11 11
#define PR_GPU_BUFFER_INDEX_12 12
#define PR_GPU_BUFFER_INDEX_13 13
#define PR_GPU_BUFFER_INDEX_14 14
#define PR_GPU_BUFFER_INDEX_15 15
#define PR_GPU_TEXTURE_INDEX_0 16
#define PR_GPU_TEXTURE_INDEX_1 17
#define PR_GPU_TEXTURE_INDEX_2 18
#define PR_GPU_TEXTURE_INDEX_3 19
#define PR_GPU_TEXTURE_INDEX_4 20
#define PR_GPU_TEXTURE_INDEX_5 21
#define PR_GPU_TEXTURE_INDEX_6 22
#define PR_GPU_TEXTURE_INDEX_7 23
#define PR_GPU_TEXTURE_INDEX_8 24
#define PR_GPU_TEXTURE_INDEX_9 25
#define PR_GPU_TEXTURE_INDEX_10 26
#define PR_GPU_TEXTURE_INDEX_11 27
#define PR_GPU_TEXTURE_INDEX_12 28
#define PR_GPU_TEXTURE_INDEX_13 29
#define PR_GPU_TEXTURE_INDEX_14 30
#define PR_GPU_TEXTURE_INDEX_15 31
#define PR_GPU_SAMPLER_INDEX_0 0
#define PR_GPU_SAMPLER_INDEX_1 1
#define PR_GPU_SAMPLER_INDEX_2 2
#define PR_GPU_SAMPLER_INDEX_3 3
#define PR_GPU_SAMPLER_INDEX_4 4
#define PR_GPU_SAMPLER_INDEX_5 5
#define PR_GPU_SAMPLER_INDEX_6 6
#define PR_GPU_SAMPLER_INDEX_7 7
#define PR_GPU_SAMPLER_INDEX_8 8
#define PR_GPU_SAMPLER_INDEX_9 9
#define PR_GPU_SAMPLER_INDEX_10 10
#define PR_GPU_SAMPLER_INDEX_11 11
#define PR_GPU_SAMPLER_INDEX_12 12
#define PR_GPU_SAMPLER_INDEX_13 13
#define PR_GPU_SAMPLER_INDEX_14 14
#define PR_GPU_SAMPLER_INDEX_15 15
#define PR_GPU_RW_BUFFER_INDEX_0 8
#define PR_GPU_RW_BUFFER_INDEX_1 9
#define PR_GPU_RW_BUFFER_INDEX_2 10
#define PR_GPU_RW_BUFFER_INDEX_3 11
#define PR_GPU_RW_BUFFER_INDEX_4 12
#define PR_GPU_RW_BUFFER_INDEX_5 13
#define PR_GPU_RW_BUFFER_INDEX_6 14
#define PR_GPU_RW_BUFFER_INDEX_7 15
#define PR_GPU_RW_TEXTURE_INDEX_0 16
#define PR_GPU_RW_TEXTURE_INDEX_1 17
#define PR_GPU_RW_TEXTURE_INDEX_2 18
#define PR_GPU_RW_TEXTURE_INDEX_3 19
#define PR_GPU_RW_TEXTURE_INDEX_4 20
#define PR_GPU_RW_TEXTURE_INDEX_5 21
#define PR_GPU_RW_TEXTURE_INDEX_6 22
#define PR_GPU_RW_TEXTURE_INDEX_7 23
#define PR_GPU_BUFFER_REGISTER(slot) : register(PR_GPU_PASTE(t, PR_GPU_BUFFER_INDEX_##slot))
#define PR_GPU_RW_BUFFER_REGISTER(slot) : register(PR_GPU_PASTE(u, PR_GPU_RW_BUFFER_INDEX_##slot))
#define PR_GPU_TEXTURE_REGISTER(slot) : register(PR_GPU_PASTE(t, PR_GPU_TEXTURE_INDEX_##slot))
#define PR_GPU_SAMPLER_REGISTER(slot) : register(PR_GPU_PASTE(s, PR_GPU_SAMPLER_INDEX_##slot))
#define PR_GPU_RW_TEXTURE_REGISTER(slot) : register(PR_GPU_PASTE(u, PR_GPU_RW_TEXTURE_INDEX_##slot))
#define PR_GPU_RW_TEXTURE_ATTRIBUTE(slot)

#elif defined(PR_GPU_VULKAN) || defined(PR_GPU_WEBGPU)

// Vulkan and WebGPU bind the slots at their bindings alone.
#define PR_GPU_BUFFER_REGISTER(slot)
#define PR_GPU_RW_BUFFER_REGISTER(slot)
#define PR_GPU_TEXTURE_REGISTER(slot)
#define PR_GPU_SAMPLER_REGISTER(slot)
#define PR_GPU_RW_TEXTURE_REGISTER(slot)
#define PR_GPU_RW_TEXTURE_ATTRIBUTE(slot)

#else

// Direct3D 12 binds shader resources (t), unordered access (u) and samplers (s) at the slot's number, in the root
// signature's tables: space 1 for buffers and space 2 for textures. A number past a table's size compiles, and the
// device refuses its pipeline with Limit (PrGpuSlotLimits).
#define PR_GPU_BUFFER_REGISTER(slot) : register(PR_GPU_PASTE(t, slot), space1)
#define PR_GPU_RW_BUFFER_REGISTER(slot) : register(PR_GPU_PASTE(u, slot), space1)
#define PR_GPU_TEXTURE_REGISTER(slot) : register(PR_GPU_PASTE(t, slot), space2)
#define PR_GPU_SAMPLER_REGISTER(slot) : register(PR_GPU_PASTE(s, slot), space2)
#define PR_GPU_RW_TEXTURE_REGISTER(slot) : register(PR_GPU_PASTE(u, slot), space2)
#define PR_GPU_RW_TEXTURE_ATTRIBUTE(slot)

#endif

#if defined(PR_GPU_METAL)

// Metal has no descriptor heap. The device's heaps are buffers of 8-byte entries, a texture's or a sampler's
// MTLResourceID or a buffer's GPU address, which a handle indexes. Their Vulkan bindings are never used.
[[vk::binding(0, 3)]] ByteAddressBuffer prGpuResourceHeap : register(t2);
[[vk::binding(1, 3)]] ByteAddressBuffer prGpuSamplerHeap : register(t3);

T prGpuHeapLoad<T : IOpaqueDescriptor>(ByteAddressBuffer heap, uint index) {
    __target_switch {
    case metal:
        __intrinsic_asm "(reinterpret_cast<$TR const device*>($0))[$1]";
    }
}

// Returns the resource that a handle names.
T prGpuGet<T : IOpaqueDescriptor>(uint handle) {
    return prGpuHeapLoad<T>(T.kind == DescriptorKind.Sampler ? prGpuSamplerHeap : prGpuResourceHeap, handle);
}

// A typed read through the buffer's address, which the heap holds.
T prGpuLoadFrom<T>(ByteAddressBuffer heap, uint buffer, uint offset) {
    __target_switch {
    case metal:
        __intrinsic_asm "(*reinterpret_cast<$TR const device*>(reinterpret_cast<const device uchar* const device*>($0)[$1] + $2))";
    }
}

// Returns the value of type T at `offset` bytes into `buffer`.
T prGpuLoad<T>(uint buffer, uint offset) {
    return prGpuLoadFrom<T>(prGpuResourceHeap, buffer, offset);
}

#else

// Returns the resource that a handle names, from the device's descriptor heap: on Vulkan, the bindless set at set 2,
// which the backend lays out as Slang's default mapping of handles reads it (cmake/shader_library.cmake pins the set),
// and on Direct3D 12, the heaps of shader model 6.6. WebGPU and Direct3D 11 have no bindless, so an entry point that
// reaches a resource by handle reads a binding array in space 2, which cmake/shader_library.cmake compiles to no code
// for Direct3D 11 and the WebGPU device refuses.
T prGpuGet<T : IOpaqueDescriptor>(uint handle) {
    return defaultGetDescriptorFromHandle(DescriptorHandle<T>(uint2(handle, 0)));
}

// Returns the value of type T at `offset` bytes into `buffer`.
T prGpuLoad<T>(uint buffer, uint offset) {
    return prGpuGet<ByteAddressBuffer>(buffer).Load<T>(offset);
}

#endif

// The derivatives of a value across a fragment's neighbors, computed for each pixel of a quad where the API tells fine
// derivatives from coarse ones. Metal's are computed for each pixel. A shader may take them in control flow that every
// pixel of a quad takes alike, as one that depends only on a primitive's flat values does, on every target. WGSL's own
// analysis cannot see that, and its modules turn that check off (cmake/shader_library.cmake).
#if defined(PR_GPU_METAL)
#define prGpuDdxFine(x) ddx(x)
#define prGpuDdyFine(x) ddy(x)
#else
#define prGpuDdxFine(x) ddx_fine(x)
#define prGpuDdyFine(x) ddy_fine(x)
#endif

// Reading the target. A fragment shader of a pipeline created with `readsTarget` reads what the pass's first color
// attachment holds at its pixel, as the draws before it left it. Fragments of one draw that cover the same pixel read
// an undefined value, unless the device has PrGpuFeatureFlag_OrderedTargetReads. The entry point declares
// PR_GPU_TARGET_PARAM after its last parameter, and reads the target with prGpuTarget(position) in its own body, where
// `position` is its SV_Position. Only a device with PrGpuFeatureFlag_TargetReads creates such a pipeline. On a target
// that has no target reads, prGpuTarget reads zero, so that the source compiles for every target.
#if defined(PR_GPU_METAL)

// Framebuffer fetch.
#define PR_GPU_TARGET_PARAM , float4 prGpuTargetColor : SV_Target0
#define prGpuTarget(position) prGpuTargetColor

#elif defined(PR_GPU_VULKAN) && defined(PR_GPU_LOCAL_READ)

// An input attachment, read locally in a dynamic rendering pass. It is pushed beside the uniforms and the slots,
// because a pipeline layout has one set of push descriptors.
[[vk::input_attachment_index(0)]] [[vk::binding(1, PR_GPU_SLOT_SET)]] SubpassInput<float4> prGpuTargetInput;
#define PR_GPU_TARGET_PARAM
#define prGpuTarget(position) prGpuTargetInput.SubpassLoad()

#else

#define PR_GPU_TARGET_PARAM
#define prGpuTarget(position) float4(0, 0, 0, 0)

#endif

// Views. A pass of several views (PrGpuPassDesc::viewCount) draws each draw once for each view, into the view's layer
// of the attachments. A vertex shader that draws for several views declares PR_GPU_VIEW_PARAM after its last parameter,
// reads its view, from zero, with prGpuView() in its own body, and declares PR_GPU_VIEW_OUTPUT after the last field of
// its output, which it fills with prGpuViewOutput(output). Such a shader draws in a pass of one view too, where its
// view is zero.
//
//     struct VertexOut {
//         float4 position : SV_Position;
//         PR_GPU_VIEW_OUTPUT
//     };
//
//     VertexOut vertexMain(uint vertex : SV_VertexID PR_GPU_VIEW_PARAM) {
//         VertexOut out;
//         out.position = mul(views[prGpuView()].viewProjection, ...);
//         prGpuViewOutput(out);
//         return out;
//     }
#if defined(PR_GPU_METAL)

// Metal amplifies each vertex for each view where the device can, and the view mapping chooses each view's layer. Where
// it cannot, the device draws each draw once for each view, and the shader writes the layer. The view's base, in a
// buffer at gpu_shared_metal.h's GpuMetalBinding_View, is what the amplification adds to: zero where Metal amplifies,
// and the view and its layer where the device draws each view.
struct PrGpuViewBase {
    uint view;
    uint layer;
};
[[vk::binding(0, 4)]] ConstantBuffer<PrGpuViewBase> prGpuViewBase : register(b22);
#define PR_GPU_VIEW_PARAM , uint prGpuAmplification : SV_ViewID
#define PR_GPU_VIEW_OUTPUT uint prGpuLayer : SV_RenderTargetArrayIndex;
#define prGpuView() (prGpuAmplification + prGpuViewBase.view)
#define prGpuViewOutput(output) (output).prGpuLayer = prGpuViewBase.layer

#elif defined(PR_GPU_D3D11) || defined(PR_GPU_WEBGPU)

// Direct3D 11 and WebGPU draw passes of one view, which is zero.
#define PR_GPU_VIEW_PARAM
#define PR_GPU_VIEW_OUTPUT
#define prGpuView() 0u
#define prGpuViewOutput(output)

#else

// Vulkan's multiview and Direct3D 12's view instancing draw each view into its layer.
#define PR_GPU_VIEW_PARAM , uint prGpuViewId : SV_ViewID
#define PR_GPU_VIEW_OUTPUT
#define prGpuView() prGpuViewId
#define prGpuViewOutput(output)

#endif
