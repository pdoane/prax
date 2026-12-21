# GPU

`lib/gpu` is the interface that every Prax renderer is written against: `lib/draw`'s GPU executor, canvas, the examples
and the tools. A renderer is written once, in C++ against `pr/gpu.h` and in Slang against `pr/gpu.slang`, and each
backend runs it on one graphics API.

| backend | API | on by default |
| --- | --- | --- |
| `metal` | Metal 3, the default on macOS | macOS (`PR_GPU_METAL`) |
| `metal4` | Metal 4, kept for experiments | macOS (`PR_GPU_METAL4`) |
| `d3d12` | Direct3D 12, shader model 6.6, resource binding tier 3, enhanced barriers | Windows (`PR_GPU_D3D12`) |
| `d3d11` | Direct3D 11.1 on feature level 11_0, with slots and no bindless | Windows (`PR_GPU_D3D11`) |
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
- **Root data** is push data, at most 128 bytes, and uniforms, at most 64 KiB, set on the command buffer before a draw
  or dispatch. Both are copied, and handles are `uint32_t` fields of either.
- **Vertices** reach the vertex shader through the pipeline's vertex layout, which reads the pass's vertex buffers. A
  vertex shader may also pull its vertices from buffers by handle or slot.
- **One layout for data.** A structure that a shader reads from a buffer (`prGpuLoad<T>`) lays out as C lays it out,
  with each field at a multiple of its alignment (16 bytes for a 4-vector, 8 for a 2-vector, 4 for a scalar) and no
  3-vectors, so C++ and Slang share one definition. Root data is read through the hardware's constant path, so it also
  follows constant buffer packing, under which an array's elements and a structure start at multiples of 16 bytes: its
  arrays are of 4-vectors, or of structures whose size is a multiple of 16 bytes, and it has no 3-vectors. The shader
  build checks each library's root data against C's layout in the reflection of every target, offsets and size, and
  fails on a difference. The library's header gives C++ the root data's size, which the structure that C++ writes
  asserts.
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
  the cancel before its next frame. Uploads and device work are the device's work, not the command buffer's, so a
  cancel runs them as a submission would. What a cancel frees waits for no later submission, so a program that only
  cancels still gets back what it releases.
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
- **Creation can be asynchronous.** With a task pool (`PrGpuDeviceOptions::pool`), `prGpuDeviceCreate` returns the
  device at once and the creation runs on the pool. Without one, the creation runs during the call, except on the web,
  where it is always asynchronous. The device does no work until it is ready. A failed creation leaves the device lost,
  so an application recovers from it as from a loss.
- **Device loss** is a state, not an error path. A lost device refuses new work, completes every fence, and reads back
  zeros. The application destroys every object and makes them again on a new device.

## Formats

`PrGpuFormat` is one set for every device, and its values never change, because a texture's record stores its format
(`PrGpuTextureRecord`): a format joins the set at its end. Its formats that are not compressed are grouped by the bits
of a channel, each with its normalized, signed, integer, float and sRGB forms where the APIs have them, and each
swizzled format beside the format that stores it. Packed formats, depth and stencil follow, and then the families of
block-compressed formats. `tools/gen/gen_gpu.py` generates the enumeration (`pr/gpu_format.h`) and each format's
properties (`lib/gpu/src/gpu_formats.h`) from one list.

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

A device without bindless runs only the entry points that reach their resources through slots. A renderer that reaches
resources by handle where it can compiles its source a second time for such devices, with a macro of its own (`DEFINES`
of `pr_slang`) that turns its handles into slots, as `lib/draw`'s GPU executor does, and compiles its library of handles
only for the targets whose backends have bindless (`TARGETS` of `pr_slang`), so that the web carries no WGSL that it
cannot run.

Pipelines compile when they are made, unless they are made deferred (`PrGpuGraphicsPipelineDesc::deferred`): the device
then compiles one in the background, Metal, Metal 4 and WebGPU through their APIs and Vulkan, Direct3D 12 and Direct3D
11 in jobs of the device's task pool (`PrGpuDeviceOptions::pool`) where it has one, and `prGpuPipelineState` says when
it can be set. Deferred pipelines that a caller makes at once compile together, so a frame that needs several
waits for the slowest of them rather than for their sum, and a caller draws with pipelines that are ready meanwhile.
Where a caller can wait for a deferred pipeline (`PrGpuFeatureFlag_PipelineWait`), it may block on it
(`prGpuPipelineWait`); a page's program that does not suspend cannot, and returns to its event loop until the pipeline
is ready, as lib/draw's renderer does when it reports a frame Pending (`pr/draw_renderer.h`).

A pipeline may specialize its shaders (`PrGpuSpecialization`): up to `kPrGpuMaxSpecializationWords` 32-bit words,
which a shader declares by index and reads as values (`PR_GPU_SPECIALIZED` in `pr/gpu.slang`). One library then holds a
program once, and each pipeline of it is that program for one choice of its words, which the driver compiles as
constants, so that code the words rule out costs the pipeline nothing: Metal's function constants, Vulkan's
specialization constants and WebGPU's pipeline-overridable constants, each with the word's index as its id. Direct3D has
no such constants: a pipeline binds its words as a constant buffer at `b2`, and its drivers specialize, if they do, in
the background. Devices that compile nothing as they run, as consoles do, compile each pipeline ahead, so a renderer
creates pipelines of a finite set of specializations that it can enumerate at build time, and draws everything else with
a pipeline of a general program.

`PrGpuDeviceOptions::slotsOnly` creates a device without bindless on a system that has it, on Metal, Metal 4 and Vulkan,
so that a renderer's slot path runs and is tested on any of them. The device refuses a pipeline whose entry point
reaches a resource by handle, as a device that lacks bindless does.

`pr/gpu.slang` is the shaders' side of the interface. The source compiles once per backend with `PR_GPU_METAL`,
`PR_GPU_VULKAN`, `PR_GPU_D3D12`, `PR_GPU_D3D11` or `PR_GPU_WEBGPU`, and the header hides what differs:

| | Metal | Direct3D 12 | Vulkan |
| --- | --- | --- | --- |
| handles | buffers of 8-byte entries that a handle indexes | the shader-visible heaps, indexed directly | the bindless set at set 2: an array of samplers and one of mutable descriptors |
| push data | a buffer in the stream | 32 root constants at `b0` | push constants |
| uniforms | a buffer in the stream | a root constant buffer at `b1` | a uniform buffer, pushed at set 1 |
| specialization | function constants | a root constant buffer at `b2` | specialization constants |
| reading the target | framebuffer fetch, except in the iOS simulator | none | an input attachment read locally in the rendering, pushed at set 1, on a device with local read |

A pipeline that reads its target (`readsTarget`, and `prGpuTarget` in the shader) reads what the draws before it left,
on a device with `PrGpuFeatureFlag_TargetReads`. A device without it, such as Metal in the iOS simulator, refuses such a
pipeline, and the renderer reads what earlier draws left from a texture of its own. Where the device lacks
`PrGpuFeatureFlag_OrderedTargetReads`, fragments of one draw that cover the same pixel read an undefined value, so a
renderer splits such draws, as `lib/draw`'s GPU executor does.

## Swap chains

A swap chain presents to an application's surface (`pr/surface.h`), and its device chooses the format and color space of
its textures for what the swap chain shows. SDR is 8-bit sRGB everywhere. For HDR, Metal presents scRGB in half
floats, Direct3D 12 presents HDR10 to a display in HDR mode and linear scRGB elsewhere, and Vulkan presents linear scRGB
where the surface takes it and HDR10 where it takes that. An application converts its colors for what
`prGpuSwapChainInfo` reports, as lib/draw's presenter does (`pr/draw_display.h`).

A frame (`prGpuSwapChainAcquire`) is a render target that is only drawn to, so that the compositor reads it fastest.
A capture (`prGpuSwapChainRequestCapture`) draws the next frame into a texture that the swap chain owns, instead of a
texture of the surface, and does not show that frame. The frame's present reads the texture back and passes the texels
to the capture's function with the swap chain's format and color space (`PrGpuSwapChainInfo`). lib/image converts them
to the form that their consumer takes (`prImageFormatFromPixelFormat`, `prImageConvert`).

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
marks stale in its own cache. The application passes its objects as lib/gpu's tagged unions of native objects
(`PrGpuNativeCommands`, `PrGpuNativeTarget`), of the API that the device runs on. On Direct3D 12, the device binds its
heaps on every command list that it records into, and an application pass must have them bound. On Vulkan,
the application shares its bindless set, its pipeline layout and its memory with the device, so that nothing is bound
again between the application's work and the device's.

## Native objects

Code below lib/gpu, such as a renderer that calls a platform API directly, accesses a device's work through native
objects. This is the reverse of embedding. lib/gpu defines native objects as tagged unions, one for each role, so that
such code works with any lib/gpu implementation on the same API without depending on a particular backend:

- **The device's own objects** (`PrGpuNativeDevice`, `prGpuDeviceNative`), such as Metal's device and queue, which code
  below lib/gpu uses to create its own resources.
- **Pass targets** (`PrGpuNativeTarget`): what a pass encodes into, such as a Metal encoder, a Vulkan command buffer, a
  web page's canvas, or texels in memory. A native draw (`prGpuPassNativeDraw`) receives the pass's target, and an
  application pass is given as one (`PrGpuPassDesc::native`).
- **Textures as resources** (`PrGpuNativeTexture`, `prGpuTextureNative`), such as an `id<MTLTexture>`, a canvas, or
  texels in memory.
- **Application command buffers** (`PrGpuNativeCommands`) that a device records into.

Encoding commands and being a resource are different roles, so pass targets and textures have separate kinds, even when
one object, such as a canvas, fills both roles. A device reports which kinds of each it hands out
(`prGpuDeviceHasNativeTarget`, `prGpuDeviceHasNativeTexture`).

A web page's canvas is identified by its index in the global JavaScript array `prGpuCanvases`, whose entry is the
canvas (`PrGpuCanvas`). Any device that hands out canvases provides the array. Code that draws into a canvas lists the
array among its dependencies, so it works with any implementation's device that provides it.

A native draw is the same handoff as an application's sync, but within a pass. After the draw, the device rebinds its
own state, and the pass's pipeline and dynamic state are unset. A GPU backend calls the draw while recording. A memory
or canvas device runs work when it is submitted, so it calls the draw while the draw's work runs, and hands out its
textures' objects only then. A device that hands out several kinds keeps them in sync, so work through each kind sees
what was drawn through the others. lib/draw's CPU and Canvas 2D executors draw this way.

## Adopted textures

A device can wrap a native texture created outside it as a device texture (`prGpuTextureAdopt`), such as an
MTLTexture that a video decoder created over a frame's IOSurface, or pixels in memory on a memory device. A device
reports which kinds it adopts (`prGpuDeviceAdoptsTexture`), and buffers are adopted the same way (`prGpuBufferAdopt`).
The caller describes the texture, and the device rejects a native texture that does not match the description.
Adoption never copies: a producer whose image the device cannot adopt converts the image itself, by copying its texels
(`prGpuTextureSetPixels`) or by drawing it with a native draw (`prGpuPassNativeDraw`).

The device keeps the native texture until the texture and its views are destroyed and the work that read them is done.
It then calls the adopter's release callback, which may recycle the underlying resource.

Some kinds are shared memory rather than a texture of the device's API: an IOSurface, which a Metal device makes its
own textures over, and a Win32 handle of a texture that Direct3D shares, which a Direct3D 11 or 12 device opens and a
Vulkan device imports the memory of. A shared texture is only sampled, and stays in its API's common layout (Vulkan's general
layout), so its producer writes it again without a transition once the release callback runs. A device may refuse a
shared texture of a planar format where its driver misplaces the planes of what it imports, as NVIDIA's Vulkan drivers
do: a refused texture reaches the device through memory instead.

lib/media follows this design. A decoded frame is the decoder's own image, and the frame's picture, a texture source,
provides it as a texture to a device (`PrMediaFrame::picture`). The decoder knows its native image types and which
devices can adopt them, as VideoToolbox knows how to make a Metal texture from a CVPixelBuffer, so a frame reaches the
screen without a copy whenever the device can adopt what the decoder produces. Media Foundation's decoders decode on
a Direct3D 11 device on the reading device's adapter (`PrGpuDeviceInfo::adapterLuid`), and each frame is a copy, on the
GPU, into a texture that the reading device adopts by its handle. That holds for its decoders of a movie's samples and
for its source reader of whole resources. Any lib/gpu implementation that hands out a native
device of the right kind works.

An adopted texture must already hold its final contents when it is adopted: the device does not wait for a producer's
GPU work to finish writing it.

## Render graph

The device tracks no states, so something above it must know each resource's accesses. A render graph
(`pr/gpu_graph.h`) is that knowledge for one frame. A frame declares its passes and the resources that each one uses,
and the graph records them into a command buffer. It is optional: a renderer that knows its own accesses records its
barriers itself, as `lib/draw` does. `lib/render` adds the passes of its views to a graph that the application builds
([render.md](render.md#building-a-frame)).

- **A frame builds its graph again each time**, in plain code. The graph keeps nothing from one frame to the next
  except the device textures that it lends. Callbacks are C functions with a context, and the graph gives out memory
  that lives for the frame, so that a pass keeps its context there.
- **The graph holds the resources whose accesses change during a frame.** A frame imports its own textures and buffers
  with the accesses that they are in, and names the accesses to leave each result in. A resource that every pass only
  reads is bound without the graph.
- **A texture of the frame has no device texture until the graph records.** The frame describes it, and the graph
  lends it a device texture from the first recorded pass that uses it to the last. A pass asks for the device texture
  in its callback.
- **Results decide what is recorded.** A pass is recorded if it writes a resource that is left, if a recorded pass
  uses what it wrote or follows it, or if it declares no write, because its effects are then unknown to the graph.
  Every other pass is skipped.
- **Barriers are recorded just before the pass that needs them**, never earlier. A texture is tracked as a whole. A
  buffer is tracked by byte ranges: writes of ranges that do not overlap, in the same accesses, need no barrier
  between them. The graph records no barrier inside one pass or one work.
- **Fewer barriers and less memory conflict, and a priority chooses.** A device texture keeps its accesses from frame
  to frame, and returns to the graph after the last pass that uses it. Favoring barriers, a frame's texture takes a
  free device texture that is already in the accesses of its first use, so a texture that every frame uses alike needs
  no barrier, and the graph makes another device texture rather than disturb one that is left in a write. Favoring
  memory, a frame's texture takes any free device texture of its description and pays the barrier. Under either
  priority, a device texture that was left in a read is taken before a new one is made: it matches no first use, and a
  new texture would need the same barrier.
- **Dependencies come from the declared uses.** Of two passes that use the same bytes of a resource, where either one
  writes them, the later added follows the earlier. A pass may also be declared to follow another, for an effect that
  the graph cannot see. The recorded order keeps every dependency.
- **Passes are recorded in the order that they were added.** That order already keeps the dependencies that the uses
  make. A pass that is declared to follow a later added pass is recorded after it: each pass recorded is the earliest
  added whose dependencies are all recorded. So the order is deterministic and depends only on the frame's graph, and
  the frame that builds the graph decides which passes sit next to each other.
- **Misuse is reported, not fatal.** The graph lists what it finds: a pass that reads and writes one resource, a read
  of a frame's texture that no pass has written, a cycle of passes that follow each other, and a texture, buffer or
  pass of an earlier frame. It records what it can, and the application reads the list.
- **A lost device is safe.** The graph then lends no texture, and it does not record a pass that uses a resource
  without a device object, so no callback sees a zero texture that it declared.

## Testing

`gpu_tests` runs every test on each backend that the build has and the system has a device for, with validation, and
again on a device of slots only where the backend creates one. It uploads and copies blocks of every compressed format
that a device has, samples them, and compares each texel with what the format's specification decodes. It tests each
backend's embedding with the same shaders: recording into the application's command buffers and drawing in its passes.
It runs under Metal's API validation, which it turns on with `MTL_DEBUG_LAYER` unless the environment sets it, and tests
a window's swap chain on Vulkan and a view's on Metal. The renderers' tests compare their images with the `cpu`
backend's ([draw.md](draw.md)), on the backend that `PR_BACKEND_GPU` chooses. On the web, `gpu_page_tests` runs
the same tests in a page, on its WebGPU (`./dev.sh test web`), and any error of WebGPU's validation fails them. A page
test waits for the device as a test does anywhere, because its program suspends while the page works (JSPI,
`pr_page_tests`). `PR_D3D12_DEBUG=1` and `PR_VULKAN_DEBUG=1` turn on Direct3D 12's debug layer and
Vulkan's validation layer for a device that is made without asking for validation, and write their errors to the
standard error.

On macOS, the Vulkan backend runs on KosmicKrisp, Mesa's Vulkan driver over Metal.

- **A wait for a fence ends if the device is lost.** The backend waits in slices and reads the timeline between slices,
  so a loss that the driver reports only through the timeline ends the wait. Once a wait passes ten seconds, a
  validating device writes the fence and the value that the timeline has reached. A timeline that stands still below a
  submitted fence, with no device loss, means that the driver dropped work that it accepted.
- **The device renders nothing under `MTL_SHADER_VALIDATION=1`.** Every texture reads back as zeros. The tests that
  compare pixels therefore fail on Vulkan under that variable, and only under it.
