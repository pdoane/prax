# GPU

`lib/gpu` is the interface that every Prax renderer is written against: `lib/draw`'s device backends, `lib/render`,
canvas, the examples and the tools. A renderer is written once, in C++ against `pr/gpu.h` and in Slang against
`pr/gpu.slang`, and each backend runs it on one graphics API.

| backend | API | on by default |
| --- | --- | --- |
| `metal` | Metal 3, the default on macOS | macOS (`PR_GPU_METAL`) |
| `metal4` | Metal 4, kept for experiments | macOS (`PR_GPU_METAL4`) |
| `d3d12` | Direct3D 12, shader model 6.6, resource binding tier 3, enhanced barriers | Windows (`PR_GPU_D3D12`) |
| `d3d11` | Direct3D 11.1 on feature level 11_0 or later, with slots and no bindless | Windows (`PR_GPU_D3D11`) |
| `vulkan` | Vulkan 1.3, with mutable descriptors and push descriptors | Linux and Android (`PR_GPU_VULKAN`) |
| `webgpu` | the page's WebGPU, with slots and no bindless | the web (`PR_GPU_WEBGPU`) |
| `memory` | memory, with no shaders, for renderers that draw on the CPU | every platform (`PR_GPU_MEMORY`) |
| `canvas2d` | memory and a web page's canvases, with no shaders | the web (`PR_GPU_CANVAS2D`) |

The library holds the backends that the build turns on. It builds with none of them for an application that brings
its own (`pr/gpu_backend.h`). `prGpuDeviceCreate` creates a device by a backend, or by `PrGpuBackend_Default`. Default
is the backend that the environment variable `PR_BACKEND_GPU` names, such as `metal` or `vulkan`, so a program and its
tests run on any backend in the build. Otherwise Default tries the build's backends in order, the platform's own first
and the memory backend last, and passes over a backend once a creation by it fails with NotSupported. A creation that
fails on a pool leaves a lost device, so the application's recovery from the loss creates the next backend's device.
A backend's header creates a device over the application's native device and queue (`pr/gpu_metal.h`,
`pr/gpu_metal4.h`, `pr/gpu_d3d12.h`, `pr/gpu_vulkan.h`).

## The model

The interface is bindless, with explicit barriers, because Metal, Direct3D 12 and Vulkan all work best that way and
a 3D renderer needs it.

- **Handles are heap slots.** A buffer, a texture or a sampler is a `uint32_t` that is its identity and its slot in
  the device's heap. Creating a resource makes it visible to shaders, and there is no bind step. A shader reads a
  handle from any data that it can read, including another resource, and turns it into the resource with
  `prGpuGet<T>`. A resource that shaders write may have a second handle for writing (`prGpuBufferStorageHandle`,
  `prGpuTextureStorageHandle`), because Direct3D 12 writes through a view of its own.
- **Slots serve every device.** A device without `PrGpuFeatureFlag_Bindless`, such as Direct3D 11 or WebGPU, reaches
  resources only through slots: the buffers and textures of each kind that the command buffer binds before a draw. The
  slots tier states what one pipeline of every device may declare ([Slots](#slots)), and a device reports what it
  allows itself (`PrGpuSlotLimits`). A slot belongs to the whole pipeline, not to one stage. Every entry point of a
  source has every slot that the source declares, and a draw binds them all, so entry points that should not share
  slots are separate sources.
- **Root data** is push data, at most 128 bytes, and uniforms, at most 64 KiB, set on the command buffer before a draw
  or dispatch. Both are copied, and handles are `uint32_t` fields of either.
- **Vertices** reach the vertex shader through the pipeline's vertex layout, which reads the pass's vertex buffers. A
  vertex shader may also pull its vertices from buffers by handle or slot.
- **One layout for data.** A structure that a shader reads from a buffer (`prGpuLoad<T>`) lays out as C lays it out,
  with each field at a multiple of its alignment (16 bytes for a 4-vector, 8 for a 2-vector, 4 for a scalar) and no
  3-vectors, so C++ and Slang share one definition. Root data is read through the hardware's constant path, so it also
  follows constant buffer packing, under which an array's elements and a structure start at multiples of 16 bytes: its
  arrays are of 4-vectors, or of structures whose size is a multiple of 16 bytes. The shader build checks each
  library's root data against C's layout and fails on a difference.
- **The device tracks no states.** A barrier names a resource's accesses before and after it, and the caller knows
  them. Each backend derives what its API needs from the accesses: Metal 3's chain of fences, Metal 4's stage
  barriers, and the sync, access and image layout of Direct3D 12's enhanced barriers and Vulkan's synchronization2. A
  texture begins in the accesses of `ShaderRead`.
- **Slots serve every device.** A device without `PrGpuFeatureFlag_Bindless`, such as Direct3D 11 or WebGPU, reaches
  resources only through slots: a few buffers and textures of each kind that the command buffer binds before a draw.
  A shader source declares its slots with literal numbers. Every entry point of a source has every slot that the
  source declares, and a draw binds them all, so entry points that should not share slots are separate sources.
- **Lifetimes need no thought.** A buffer, a texture and a pipeline are reference counted: each holder takes a reference
  of its own (`prGpuTextureRetain`), and the release of the last destroys the resource. A graph holds what it imports
  for the frame, and lib/draw holds a host's texture while a frame draws it. So a library that holds a resource of its
  caller's needs no promise about when its caller is done with it. A resource may be released as soon as the work that
  uses it is recorded. The device keeps it until every command buffer that began before the destruction is done.
- **One timeline.** Each submission returns a fence, and fences rise in the order of submission. A command buffer that
  records into the application's native one is submitted through the device too, so the application never signals anything.
- **A command buffer ends once: submitted or cancelled.** A cancel (`prGpuCommandsCancel`) runs none of the recorded
  work and frees what the recording holds as a submission would. The functions that wait for the command buffer learn
  how it ended (`PrGpuOutcome`), and a cancel calls them before it returns, so a library that recorded work learns of
  the cancel before its next frame. Uploads are the device's work, not the command buffer's, so a cancel keeps them.
- **Uploads are unbounded and ordered.** `prGpuBufferUpload` and `prGpuTextureUpload` take any amount of
  data, which the device stages and copies in a command buffer of its own ahead of the next submission. Several
  uploads to one resource land as if copied in order. A texture upload reads rows that lie any distance apart, as an
  image in memory has them, because the device packs them as it stages them. A copy between a buffer and a texture
  has no such step, so its rows lie a whole number of blocks apart.
- **A texture is levels of layers.** A cube is six layers, the faces toward +x, -x, +y, -y, +z and -z, laid out as
  every API lays out a cube map. An upload, a copy, a barrier and an attachment each name the levels and layers that
  they touch, and a view (`prGpuTextureCreateView`) is a texture of its own over some of them: one face of one level
  as a 2D texture to read back, or one level of every face as a cube to sample while a pass draws to the next level.
  A view may also read the texture through the other sRGB form of its format ([Format views](#format-views)).
- **The stream always succeeds.** A command buffer allocates per-frame data from a stream of upload memory that is
  reclaimed once its work completes, and grows as recording needs it. Running out of memory loses the device, which
  hosts already handle.
- **Creation is asynchronous.** `prGpuDeviceCreate` returns the device at once. The creation runs on a task pool that
  the application provides, or during the call without one. The device does no work until it is ready. A failed
  creation leaves the device lost, so an application recovers from it as from a loss.
- **Device loss** is a state, not an error path. A lost device refuses new work, completes every fence, and reads back
  zeros. The application destroys every object and makes them again on a new device.

## Formats

`PrGpuFormat` is one set for every device, and its values never change, because a texture's record stores its format
(`PrGpuTextureRecord`): a format joins the set at its end. Its formats that are not compressed are grouped by the bits
of a channel, each with its normalized, signed, integer, float and sRGB forms where the APIs have them, and each
swizzled format beside the format that stores it. Packed formats, depth and stencil follow, and then the families of
block-compressed formats. `tools/gen/gen_gpu.py` generates each format's properties (`lib/gpu/src/gpu_formats.h`)
from a list in the enumeration's order, which it checks against pr/gpu.h.

A device has the formats that its API gives it. A backend maps the formats that it has to its API's and refuses the
rest, and `prGpuDeviceSupportsFormat` answers for a format and its uses, so a format of the set that no backend has yet
is refused everywhere until one does.

## Compressed formats

`PrGpuFormat` holds every block-compressed format that the graphics APIs share, in families that a device has as a
whole: a feature flag reports each, and `prGpuDeviceSupportsFormat` answers for one format from what the device
itself reports. A compressed format is only sampled.

| family | formats | feature |
| --- | --- | --- |
| BC | BC1, BC2, BC3 and BC7, each with an sRGB form; BC4, BC5 and BC6H, unsigned and signed | `TextureCompressionBc` |
| ETC2 | ETC2 RGB8, RGB8A1 and RGBA8, each with an sRGB form; EAC R11 and RG11, unsigned and signed | `TextureCompressionEtc2` |
| ASTC | the fourteen block sizes from 4x4 to 12x12, each with an sRGB form | `TextureCompressionAstc` |
| ASTC HDR | the same block sizes, read as floats | `TextureCompressionAstcHdr` |

| backend | BC | ETC2 | ASTC | ASTC HDR |
| --- | --- | --- | --- | --- |
| Metal | where the device says (`supportsBCTextureCompression`): every Mac, and newer Apple GPUs elsewhere | an Apple GPU | an Apple GPU from the A8 | an Apple GPU from the A13 |
| Direct3D 12 and 11 | always | never | never | never |
| Vulkan | `textureCompressionBC` | `textureCompressionETC2` | `textureCompressionASTC_LDR` | `textureCompressionASTC_HDR`; each format is then asked of the physical device |
| WebGPU | `texture-compression-bc` | `texture-compression-etc2` | `texture-compression-astc` | never: WebGPU has no such formats |
| memory, Canvas 2D | never | never | never | never |

A texture's first level is whole blocks, because Direct3D and WebGPU take nothing else, and a device refuses any other
extent as NotSupported. A level of blocks is rows of whole blocks, and the last blocks of a smaller level reach past
it where its extent is not a multiple of the block's. `prGpuFormatBlock` gives a format's block, and
`prGpuFormatRowBytes`, `prGpuFormatRows` and `prGpuFormatLevelBytes` size a level's rows, so that an upload, a copy
and a file's level are sized in one place. An upload's rows may lie any distance apart, and a copy's lie a whole
number of blocks apart.

## Swizzled formats

A swizzled format stores its texels in another format and is sampled with its channels placed otherwise, by the
hardware: Alpha (0, 0, 0, R), Luminance (R, R, R, 1), Intensity (R, R, R, R) and Mask (1, 1, 1, R) of R8, R16, R16F,
R32F, BC4 and EAC R11, and LuminanceAlpha (R, R, R, G) of Rg8, Rg16, Rg16F, Rg32F, BC5 and EAC RG11. A format of one
or two channels then serves where a texture of gray, or of gray and alpha, would otherwise take four. They are
optional, a device's feature (`TextureSwizzle`), and no backend emulates them in a shader, so that a shader reads a
texture the same way on every device: a device without the feature refuses them, and a caller chooses a format of four
channels there. `prGpuFormatSwizzle` and `prGpuFormatStored` take a swizzled format apart, and `prGpuFormatSwizzled`
puts one together. A swizzled format is of the family and the block of the format that it stores, and is only sampled.

| backend | swizzled formats |
| --- | --- |
| Metal and Metal 4 | always: the texture's swizzle (`MTLTextureSwizzleChannels`), which its views keep |
| Vulkan | always: the image view's component mapping |
| Direct3D 12 | always: the shader resource view's component mapping |
| Direct3D 11, WebGPU, memory, Canvas 2D | never |

## Format views

The Srgb form and the plain form of a format store the same bits. They differ only in whether a shader reads the bits
through the sRGB transfer function. A view (`PrGpuTextureViewDesc::format`) reads a texture through either form. One
texture can therefore serve a consumer that wants linear values, such as a material's color, and a consumer that wants
the values as stored, such as lib/draw's encoded colors. A view's format is None for the texture's own format, or the
other sRGB form of that format (`prGpuFormatSrgb`, `prGpuFormatPlain`). Any other format is a caller's error.

A view is a texture in its own right (`prGpuTextureCreateView`). On a device with bindless, the view's id is the handle
that a shader samples the view through. The view binds to a slot as any texture does, and its description reports its
format. The view shares the texture's memory. It may outlive the release of the texture, and it keeps the memory alive,
so a consumer that holds only the view still reads valid texels.

A texture that is viewed through its other form is created with `PrGpuTextureUsageFlag_SrgbViews`. Several APIs decide
at creation whether a texture may be read as another format, and on some devices such a texture loses the compression of
its memory. `prGpuDeviceSupportsFormat` with the flag reports whether the device creates such a texture of a format. The
format must have both forms, the device must support both, and the device must support views through the other form.
Otherwise `prGpuDeviceSupportsFormat` returns false, and `prGpuTextureCreate` returns NotSupported for the flag. Every
compressed family of color has both forms, and so do Rgba8 and Bgra8. R8 and Rg8 have Srgb forms (`R8Srgb`, `Rg8Srgb`)
on Apple GPUs under Metal and on Vulkan devices that report them. They have no Srgb forms on Direct3D or WebGPU.

| backend | at creation | the view |
| --- | --- | --- |
| Metal and Metal 4 | nothing: a texture is read through its other sRGB form without `MTLTextureUsagePixelFormatView` | `newTextureViewWithPixelFormat:` |
| Vulkan | `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT`, with the two forms as the image's format list (`VkImageFormatListCreateInfo`), so that a driver keeps the compression that it can | an image view of the other form |
| Direct3D 12 | the two forms as the resource's castable formats, on a device with relaxed format casting (`RelaxedFormatCastingSupported`). The resource creation functions of enhanced barriers take the castable formats | a shader resource view of the other form |
| Direct3D 11 | the format family's typeless form | a shader resource view of the typed form |
| WebGPU | the other form in `viewFormats`. WebGPU allows only the other sRGB form of the format there | `createView` with the other form |
| memory | nothing | the same texels, read through the other form |
| Canvas 2D | not supported, because it has no shaders | — |

**Levels follow the texture's own form.** `prGpuCommandsGenerateMipmaps` renders each level through the format that the
texture was created with, whichever form a shader later samples the texture through. A texture created in the Srgb form
averages in linear light. A texture created in the plain form averages the values as stored. A texture that serves both
linear color and encoded color is created in its Srgb form, so that its levels are correct for color.

## Texture records

A texture's description also packs into 64 bits with no pointer (`PrGpuTextureRecord`): its layout, kind, format, extent
and levels, to store ahead of the texture's bytes, in a file or in a table that says what every texture of a scene is
before any is read. `prGpuTextureRecordBytes` gives the bytes of its levels in a layout that a file stores. `lib/gpu`
knows nothing of image files. `lib/texture` describes a source's bits before any is read (`prTextureSourceDesc`,
[texture.md](texture.md)). The description is in the GPU format that the source's chain ends in, and it fills a record.
`lib/ktx` reports how many bytes from the start of a KTX 2.0 file describe the file's texture (`prKtxInfoBytes`): the
first 80 bytes, and the parts before the level data that those bytes locate. A caller therefore fetches only the head of
a file to learn what its texture is.

## Shaders

Shaders are Slang. `cmake/shader_library.cmake` compiles each source at build time into one library per backend that the
platform builds, which a header embeds (`pr_slang` in `cmake/build.cmake`). The library names each entry point, its stage
and, for compute, its group size, which the reflection gives, so a dispatch and its shader cannot disagree. Metal and
SPIR-V hold every entry point in one module. Direct3D 12 takes DXIL for each entry point on its own, and Direct3D 11
takes DXBC of shader model 5.0. An entry point that reaches a resource by handle has no DXBC, so a Direct3D 11 device
refuses a pipeline of it, as a WebGPU device does.

A device without bindless runs only the entry points that reach their resources through slots. A renderer that
reaches resources by handle where it can compiles its source a second time for such devices, with a macro of its own
(`DEFINES` of `pr_slang`) that turns its handles into slots, as `lib/draw`'s fragment renderer and `lib/render`'s
passes do.
`PrGpuDeviceOptions::slotsOnly` creates such a device on a system that has bindless, on Metal, Metal 4 and Vulkan, so
that a renderer's slot path runs and is tested on any of them. The device refuses a pipeline whose entry point reaches
a resource by handle, as a device that lacks bindless does.

## Slots

A slot has a kind (Buffer, RwBuffer, Texture with its sampler, or RwTexture) and a number. The numbers belong to a
pipeline: each source numbers the slots that it declares densely from zero within each kind (`PR_GPU_BUFFER` and the
others), and the C code that binds for its pipeline binds at the same numbers, which a header that the two share
defines. Two pipelines may give one resource different numbers. Nothing binds by name. The build reflects which slots
a source declares, kinds and numbers, into the library (`prGpuShaderLibrarySlots`), and the backends lay out each
pipeline's bindings from them. Bindings belong to the command buffer and hold across pipelines: a draw or a dispatch
reads the slots that its pipeline declares, and the others wait for a pipeline that declares them.

A pipeline's count of a kind is its highest number of the kind plus one. A device reports the counts that one pipeline
may declare (`PrGpuSlotLimits`), and the slots tier is what every device allows, which `pr/gpu.h` states:

| | One pipeline | Source |
| --- | --- | --- |
| Buffer | 8 | WebGPU's `maxStorageBuffersPerShaderStage`, which Buffer and RwBuffer slots share |
| RwBuffer | 8 | as Buffer |
| Buffer and RwBuffer together | 8 | as Buffer |
| Texture, with its sampler | 16 | WebGPU's `maxSampledTexturesPerShaderStage` and `maxSamplersPerShaderStage` |
| RwTexture | 4 | WebGPU's `maxStorageTexturesPerShaderStage` |

The counts are WebGPU's default limits for a stage. lib/gpu takes none of them: its push data and uniforms are 2 of
WebGPU's 12 uniform buffers, and no slot is a uniform buffer.

Each API limits slots its own way, and each backend reports and enforces its own. A pipeline that declares more than its
device allows fails at its creation with Limit.

| Backend | One pipeline: Buffer, RwBuffer, together, Texture, RwTexture | How it binds, and what else limits it |
| --- | --- | --- |
| Metal, Metal 4 | 10, 8, 18, 16, 16 | each kind at a range of the argument tables' indices (`gpu_shared_metal.h`). The buffer table holds 31, of which lib/gpu takes 13 (root data, heaps, the view base and 8 vertex buffers), and a Texture slot's sampler takes one of 16 sampler indices |
| Vulkan | the stage's limits, and `maxPushDescriptors` less the uniform buffer in total | each pipeline's push set holds only its own slots (`pr/gpu_vulkan.h`). Slot n's five bindings start at 2 + 5n. A Texture slot is two descriptors, so a device of 32 has 15 Texture slots to a pipeline |
| WebGPU | the adapter's limits of a stage, requested whole | each pipeline's layout holds the bindings that its WGSL declares, at Vulkan's bindings in group 1. Each binding is visible to the stages that declare it, and counts against each of them |
| Direct3D 12 | 16, 8, 24, 16, 8 | one root signature of descriptor tables, which each draw writes into the shader-visible heap when its slots change |
| Direct3D 11 | 16, 8, 24, 16, 8 at feature level 11_1; 16, 0, 16, 16, 0 at 11_0 | one space of registers of each kind, which the kinds split (`pr/gpu.slang`). A fragment shader's u registers start after the 8 that the color attachments take, so feature level 11_0, which has 8, has no RwBuffer or RwTexture slots |

A backend whose registers are fixed gives each kind a range as long as its limit of the kind, and a source that
declares a number past a range does not compile for that backend. lib/gpu requests WebGPU's core limits, not its
compatibility mode, which allows no storage buffer in a vertex shader.

`pr/gpu.slang` is the shaders' side of the interface. The source compiles once per backend with `PR_GPU_METAL`,
`PR_GPU_VULKAN`, `PR_GPU_D3D12`, `PR_GPU_D3D11` or `PR_GPU_WEBGPU`, and the header hides what differs:

| | Metal | Direct3D 12 | Vulkan |
| --- | --- | --- | --- |
| handles | buffers of 8-byte entries that a handle indexes | the shader-visible heaps, indexed directly | the bindless set at set 2: an array of samplers and one of mutable descriptors |
| push data | a buffer in the stream | 32 root constants at `b0` | push constants |
| uniforms | a buffer in the stream | a root constant buffer at `b1` | a uniform buffer, pushed at set 3 |
| reading the target | framebuffer fetch, except in the iOS simulator | none | an input attachment read locally in the rendering, pushed at set 3, on a device with local read |

A pipeline that reads its target (`readsTarget`, and `prGpuTarget` in the shader) reads what the draws before it left,
on a device with `PrGpuFeatureFlag_TargetReads`. A device without it, such as Metal in the iOS simulator, refuses such
a pipeline, and the renderer reads what earlier draws left from a texture of its own.
Where the device lacks `PrGpuFeatureFlag_OrderedTargetReads`, fragments of one draw that cover the same pixel read an
undefined value, so a renderer splits such draws, as `lib/draw`'s fragment renderer does.

## Swap chains

A swap chain presents to an application's surface (`pr/surface.h`), and its device chooses the format and color space of
its textures for what the swap chain shows. SDR is 8-bit sRGB everywhere. For HDR, Metal presents scRGB in half
floats, Direct3D 12 presents HDR10 to a display in HDR mode and linear scRGB elsewhere, and Vulkan presents linear scRGB
where the surface takes it and HDR10 where it takes that. An application converts its colors for what
`prGpuSwapChainInfo` reports, as the examples' presenter does.

A frame (`prGpuSwapChainAcquire`) is a render target that is only drawn to, so that the compositor reads it fastest.
A capture (`prGpuSwapChainRequestCapture`) draws the next frame into a texture of the swap chain's own instead, which
the frame's present reads back and gives to the capture's function in the swap chain's format, and does not show that
frame. `prGpuCaptureToRgba8` converts the texels to 8-bit RGBA.

A swap chain's sync says when its frames reach the display (`PrGpuSwapChainSync`): each in turn at a vertical blank,
the newest at a vertical blank, replacing a frame that waits, or at once, tearing. A swap chain reports the mode that it
has (`PrGpuSwapChainInfo::sync`), which is vsync where the platform lacks the one asked for.

| backend | vsync | latest | immediate |
| --- | --- | --- | --- |
| Metal and Metal 4 | always | never | on the Mac: the layer's `displaySyncEnabled` off |
| Vulkan | `FIFO` | `MAILBOX`, where the surface has it | `IMMEDIATE`, where the surface has it |
| Direct3D 12 and 11 | a sync interval of one | a sync interval of zero | tearing allowed, where the system allows it, to a window's own swap chain; latest elsewhere |
| WebGPU, Canvas 2D | always | never | never |

Without `PrGpuSwapChainFlag_Threaded`, a frame presents within the window's display transaction, so a window that is
resized shows each frame at its size. Anchored at the top left, a Direct3D 12 swap chain's buffers only grow, so that a
resize within them waits for no work and allocates nothing.

## Device memory

A device takes any number of buffers and textures, up to its handles. Vulkan limits a device's memory allocations, to
4096 on many systems, so the Vulkan backend does not allocate for each resource. It allocates blocks and places
resources in them (`vulkan_memory.h`, and `gpu_shared_ranges.h` for the bookkeeping, which any backend that places
resources can share).

- **Pools by memory type and content.** Buffers, the buffers that the CPU maps, and images each have their own blocks.
  A buffer therefore never shares a page with an image, which `bufferImageGranularity` forbids, and only the blocks
  of mapped buffers are mapped.
- **Blocks grow with the pool**, from 8 MiB to 64 MiB, so a small application holds little and a large scene makes few
  allocations.
- **Some resources stand alone.** A resource larger than a quarter of the largest block has an allocation of its own.
  So has one that the device requires an allocation for, and one that it prefers an allocation for while the device's
  allocations are few. The stream's chunks and the staging's blocks stand alone too: the device keeps them, and in a
  pool they would hold a scene's blocks after the scene is gone.
- **Free ranges are found by size class**, in two levels of bins, so the cost of placing a resource does not grow with
  the number of resources. A freed range merges with its free neighbors at once.
- **Blocks go back.** A block that holds nothing is freed, except the smallest such block of each pool, which is kept
  so that a resource made and destroyed repeatedly does not allocate each time.
- **Mapped memory is mapped by the block**, once, because Vulkan maps an allocation only once.
- **A frame allocates nothing.** Recording and submitting use the stream and the staging, which keep their memory.

`prGpuVulkanMemoryInfo` reports the allocations, their bytes and the bytes in use. Direct3D 12 and Metal create each
resource with memory of its own, which those APIs do not limit by count.

## Embedding

An application engine brings its own device, and Prax's renderers run inside its frames. A device is made over the
application's device and queue. A command buffer begins over the application's native command buffer
(`PrGpuCommandsOptions::native`), and a pass can wrap a pass that the application has open (`PrGpuPassDesc::native`).
Whoever begins a pass ends it. The device's work changes the application's pipeline, root data and dynamic state.
Between the device's work and its own, the application syncs (`prGpuNativeStateSync`), which ends what the device has
open outside a pass, such as a Metal encoder, and returns what the device changed, which the application sets again or
marks stale in its own cache. Each backend's header says which native objects these are. On Direct3D 12, the device's
heaps are bound on every command list that it records into, and a pass of the application's has them bound. On Vulkan,
the application shares its bindless set, its pipeline layout and its memory with the device, so that nothing is bound
again between the application's work and the device's.

## Native objects

Code beneath lib/gpu reaches a device's work through native objects. This is the reverse of embedding. A device names
the kinds of native object that it hands out (`prGpuDeviceHasNative`), such as Metal's encoders and textures, a
web page's canvases, or texels in memory. A native draw (`prGpuPassNativeDraw`) gets the pass's object of its kind,
such as the pass's Metal encoder or its attachment's canvas. `prGpuTextureNative` gets a texture's object.

A native draw is the same handoff as an application's sync, made within a pass. After the draw, the device binds its own
state again, and the pass's pipeline and dynamic state are unset. A GPU backend calls the draw while it records it. A
memory or canvas device runs work when it is submitted, so it calls the draw while the draw's work runs, and hands out
its textures' objects only then. A device that hands out several kinds keeps them in step, so that work through each
kind sees what the others drew. lib/draw's CPU and Canvas 2D renderers are native draws.

## Imported images

A device makes a texture of an image that was made outside lib/gpu (`prGpuTextureImport`), such as a frame that a video
decoder made, or one that a camera or another API drew. The caller writes the same code on every device. A device
reports the kinds of image that it imports in place, without a copy (`prGpuDeviceImportsInPlace`): CVPixelBuffers
backed by IOSurfaces on Metal, and a web page's images, such as a VideoFrame, on a canvas device. For an image in place,
the device takes a reference of its own, and drops it once the texture is destroyed and the work that read it is done.
It then tells the importer, which may recycle the image. A device copies an image of any other kind into a new texture
if the build can read the image's texels, and tells the importer at once.

lib/media gives each decoded frame as an image to import (`PrGpuImport`). It is the backend's own image if the backend
has one, and otherwise the frame's pixels in memory. So a frame reaches the screen without a copy on a device that
imports the backend's images in place. Code that draws on the CPU reads an image's texels with `prGpuImportLock`,
which needs no device.

An imported image must hold what it shows when it is imported. A producer whose GPU work may still be writing the image
will pass a point on its own timeline for the device to wait for, as an event of the native API and a value, once a
producer needs it.

## Render graph

The device tracks no states, so something above it must know each resource's accesses. A render graph
(`pr/gpu_graph.h`) is that knowledge for one frame. A frame declares its passes and the resources that each one uses,
and the graph records them into a command buffer. It is optional: a renderer that knows its own accesses records its
barriers itself, as `lib/draw` does. `lib/render` adds the passes of its views to a graph that the application builds
([render.md](render.md#building-a-frame)).

- **A frame builds its graph again each time**, in plain code. The graph keeps nothing from one frame to the next
  except the device textures and buffers that it lends. Callbacks are C functions with a context, and the graph gives
  out memory that lives for the frame, so that a pass keeps its context there.
- **The graph holds the resources whose accesses change during a frame.** A frame imports its own textures and buffers
  with the accesses that they are in, and names the accesses to leave each result in. A resource that every pass only
  reads is bound without the graph.
- **A texture or buffer of the frame has no device texture or buffer until the graph records.** The frame describes
  it, and the graph lends it a device one from the first recorded pass that uses it to the last. A pass asks for the
  device texture or buffer in its callback. A device texture or buffer stands in only for one of its exact description,
  apart from the name, so a buffer of another size takes a device buffer of its own.
- **Results decide what is recorded.** A pass is recorded if it writes a resource that is left, if a recorded pass
  uses what it wrote or follows it, or if it declares no write, because its effects are then unknown to the graph.
  Every other pass is skipped.
- **Barriers are recorded just before the pass that needs them**, never earlier. A texture is tracked as a whole. A
  buffer is tracked by byte ranges: writes of ranges that do not overlap, in the same accesses, need no barrier
  between them. The graph records no barrier inside one pass or one work.
- **Fewer barriers and less memory conflict, and a priority chooses.** A device texture or buffer keeps its accesses
  from frame to frame, and returns to the graph after the last pass that uses it. Favoring barriers, a frame's
  resource takes a free device resource that is already in the accesses of its first use, so a resource that every
  frame uses alike needs no barrier, and the graph makes another device resource rather than disturb one that is left
  in a write. Favoring memory, a frame's resource takes any free device resource of its description and pays the
  barrier. Under either priority, a device resource that was left in a read is taken before a new one is made: it
  matches no first use, and a new one would need the same barrier.
- **Dependencies come from the declared uses.** Of two passes that use the same bytes of a resource, where either one
  writes them, the later added follows the earlier. A pass may also be declared to follow another, for an effect that
  the graph cannot see. The recorded order keeps every dependency.
- **Passes are recorded in the order that they were added.** That order already keeps the dependencies that the uses
  make. A pass that is declared to follow a later added pass is recorded after it: each pass recorded is the earliest
  added whose dependencies are all recorded. So the order is deterministic and depends only on the frame's graph, and
  the frame that builds the graph decides which passes sit next to each other.
- **Misuse is reported, not fatal.** The graph lists what it finds: a pass that reads and writes one resource, a read
  of a frame's texture or buffer that no pass has written, a cycle of passes that follow each other, and a texture,
  buffer or pass of an earlier frame. It records what it can, and the application reads the list.
- **A lost device is safe.** The graph then lends no texture or buffer, and it does not record a pass that uses a
  resource without a device object, so no callback sees a zero texture or buffer that it declared.

## Ray queries

A device with `PrGpuFeatureFlag_RayQuery` keeps acceleration structures (`pr/gpu_ray.h`), and its compute and fragment
shaders trace rays through them (`pr/gpu_ray.slang`). Only a device with bindless has the feature: a shader reaches a
structure by its handle, as it reaches a buffer.

- **A structure is a resource.** A bottom level holds triangles of buffers: positions of three floats at any stride and
  offset, and 32-bit indices, in geometries that are opaque or not. A top level holds instances: a transform, a mask of
  8 bits, an id of 24 bits that a hit reports, flags, and a bottom level. A structure is made for its counts, and a
  build fills it. An update refits a structure made with `PrGpuStructureFlag_Update` to moved vertices or transforms.
- **A build is a command**, outside any pass (`prGpuCommandsBuildStructure`). It reads its buffers in
  `StructureInput`, the bottom levels of a top level in `StructureRead`, and writes its structure in `StructureWrite`.
  Builds between two barriers may run concurrently. A device allocates each build's scratch, and the instances of a top
  level, which the call copies, and retires them at once.
- **A graph knows structures.** A frame imports a structure, and a pass declares that it builds or reads it
  (`prGpuGraphImportStructure`, `prGpuGraphUseStructure`). The graph records a barrier of memory for a structure, since
  no API has a finer one. A structure that a frame builds for a later frame is left, as a buffer is.
- **A shader traces through an interface.** `IPrGpuRayScene` has `nearestHit` and `anyHit`, with a mask, flags that
  force opacity or cull a face, and the ray's range. A hit reports its distance, its instance's id, its geometry, its
  primitive, its barycentrics and its face. `PrGpuStructureScene` is the device's top level. A scene that a library keeps
  in buffers implements the same interface, as lib/render's does for a device without the feature.
- **Alpha is the shader's.** A triangle of a geometry that is not opaque reaches the trace as a candidate, which the
  shader's filter (`IPrGpuRayFilter`) accepts or rejects as the trace meets it, in the trace's loop. A material that is
  masked is a filter that samples its alpha. An instance's flags make its triangles opaque or candidates whatever their
  geometry says, and a ray's flag makes every triangle opaque.
- **A front face is counterclockwise** in the space of the mesh, as the renderers' faces are. A mirroring transform does
  not change it.

| backend | ray queries | how |
| --- | --- | --- |
| Metal, Metal 4 | where the device traces from compute and render functions (`supportsRaytracing`, `supportsRaytracingFromRender`), with bindless | a structure's heap entry is its `MTLResourceID`, which a shader reads as an `instance_acceleration_structure`; a top level's instances are indirect descriptors, which name their bottom levels by `MTLResourceID`; every structure is in the residency set. Metal 3 builds in an acceleration structure encoder, and Metal 4 in its compute encoder |
| Vulkan | where the device has `VK_KHR_acceleration_structure`, `VK_KHR_ray_query` and buffer device addresses, with bindless | a structure's slot of the bindless set holds a storage buffer of its device address, which SPIR-V turns into the structure; every buffer has a device address and may be read by a build |
| Direct3D 12 | where the device has DXR's tier 1.1 | a structure's slot holds the shader resource view of a raytracing acceleration structure, which shader model 6.6 reads from the heap |
| Direct3D 11, WebGPU, memory, Canvas 2D | never | neither API has ray queries |

Slang compiles `RayQuery` for Metal, SPIR-V and HLSL, and not for WGSL or shader model 5.0, so `pr/gpu_ray.slang`
defines `PrGpuStructureScene` only on targets with ray queries (`PR_GPU_RAY_QUERY`). A SPIR-V module declares the
capability only if it traces, which only a device with the feature runs.

On macOS the Vulkan drivers have neither extension: KosmicKrisp (Mesa 26.2) and MoltenVK (1.4.1) list no acceleration
structures, so a Vulkan device there has no ray queries.

## Testing

`gpu_tests` runs every test on each backend that the build has and the system has a device for, with validation, and
again on a device of slots only where the backend creates one. It uploads and copies blocks of every compressed format
that a device has, samples them, and compares each texel with what the format's specification decodes. It tests each
backend's embedding with the same shaders: recording into the application's command buffers and drawing in its passes.
It runs under Metal's API validation, which it turns on with `MTL_DEBUG_LAYER` unless the environment sets it, and tests
a window's swap chain on Vulkan and a view's on Metal. The renderers' tests compare their images with the `cpu`
backend's ([draw.md](draw.md)), on the backend that `PR_BACKEND_GPU` chooses. On the web, `gpu_page_tests` and
`render_page_tests` run the same tests in a page, on its WebGPU (`./dev.sh test wasm`), and any error of WebGPU's
validation fails them. A page test waits for the device as a test does anywhere, because its program suspends while the
page works (JSPI, `pr_page_tests`). `PR_D3D12_DEBUG=1` and `PR_VULKAN_DEBUG=1` turn on Direct3D 12's debug layer and
Vulkan's validation layer for a device that is made without asking for validation, and write their errors to the
standard error.

On macOS the Vulkan backend runs on KosmicKrisp, Mesa's Vulkan over Metal. Two failures are seen there. Their causes
are theories, not findings: neither has been reduced to a case that shows whether the driver or the backend is at
fault.

- **A wait for a frame's work can never finish, with handles.** The theory is that the frame faults on the GPU and
  KosmicKrisp reports success and drops the work. Runs of many models in one process have met it: the model viewer's
  `--cycle`, `./dev.sh suite model --gpu vulkan`, and `model_corpus --gpu vulkan` over the four sample assets with
  KTX textures. It is intermittent, and it is older than textures of blocks: it was first seen with RGBA8 textures
  alone. A later search did not meet it once, in the whole suite and in some seventy runs of those four assets, alone
  and six at a time, with and without the validation layer and Metal's, optimized and not, so nothing ties it to an
  upload of blocks, to a leak, or to the number of models. A device of slots alone has not shown it. The backend waits
  for a fence in slices and reads the timeline between them, so a loss that the driver reports only there ends the
  wait, and a validating device writes the fence and what the timeline has reached once a wait passes ten seconds.
  That line is the evidence to look for when it happens again: a timeline that stands still below a fence that was
  submitted, with no loss, is the driver dropping accepted work.
- **The device renders nothing under `MTL_SHADER_VALIDATION=1`.** Every texture reads back as zeros, so the tests that
  compare pixels fail on Vulkan under that variable, and only there.
