// The device over SDL's GPU API. SDL frees an object that it is asked to release once the work that uses it is done, so
// the device releases at once. Uploads go in a command buffer of their own, which is submitted ahead of the one that
// reads them.

#include "embed/sdl/gpu_sdl.h"

#include "pr/alloc.h"
#include "pr/array.h"
#include "pr/construct.h"
#include "pr/gpu_backend.h"
#include "pr/mem.h"
#include "pr/print.h"

using namespace pr;

namespace {

struct Texture {
    SDL_GPUTexture* PR_NULLABLE texture;
    PrGpuTextureDesc desc;
    uint32_t references;
    bool borrowed;                  // SDL's own, which the device does not release
};

struct Pipeline {
    SDL_GPUGraphicsPipeline* PR_NULLABLE pipeline;
    uint32_t references;
};

struct Sampler {
    PrGpuSamplerDesc desc;
    SDL_GPUSampler* sampler;
};

// A block of a command buffer's stream: memory that the caller writes until the submission copies it to the buffer.
struct Stream {
    SDL_GPUTransferBuffer* memory;
    SDL_GPUBuffer* buffer;
    uint32_t size;
};

struct Done {
    PrGpuDoneFn fn;
    void* PR_NULLABLE context;
};

// Submitted work that has not been seen to finish.
struct Submission {
    uint64_t number;
    SDL_GPUFence* fence;
    Array<Done> done;
};

struct Device;

struct Pass : PrGpuPass {
    struct Commands* commands;
    SDL_GPURenderPass* pass;
    PrGpuAttachmentFormats formats;
    PrUVec2 extent;
};

struct Commands : PrGpuCommands {
    Device* device;
    SDL_GPUCommandBuffer* buffer;
    Array<Stream> streams;          // a PrGpuBuffer of the command buffer is its place here, from one
    Array<Done> done;
    Pass pass;
};

struct Device : PrGpuDevice {
    SDL_GPUDevice* sdl;
    Array<Texture> textures;        // a PrGpuTexture is its place here, from one
    Array<Pipeline> pipelines;
    Array<Sampler> samplers;
    Array<Submission> submissions;
    SDL_GPUCommandBuffer* PR_NULLABLE uploads;
    uint64_t submitted;
};

struct Library : PrGpuShaderLibrary {
    PrGpuShaderEntry* entries;
    uint32_t count;
};

Device& of(PrGpuDevice* device) {
    return *static_cast<Device*>(device);
}
const Device& of(const PrGpuDevice* device) {
    return *static_cast<const Device*>(device);
}
Commands& of(PrGpuCommands* commands) {
    return *static_cast<Commands*>(commands);
}
Pass& of(PrGpuPass* pass) {
    return *static_cast<Pass*>(pass);
}

// Stands for each function that lib/draw's triangles renderer does not call.
template <typename Function>
struct Unused;
template <typename Result, typename... Arguments>
struct Unused<Result (*)(Arguments...)> {
    static Result call(Arguments...) {
        PR_ASSERT(false && "the device over SDL does not have this");
        return Result();
    }
};
template <typename Function>
void leaveOut(Function& function) {
    function = Unused<Function>::call;
}

SDL_GPUTextureFormat formatOf(PrGpuFormat format) {
    switch (format) {
        case PrGpuFormat_Rgba8: return SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        case PrGpuFormat_Bgra8: return SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
        case PrGpuFormat_Rgba16F: return SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
        default: return SDL_GPU_TEXTUREFORMAT_INVALID;
    }
}

// --- Work ---

// Calls what waits for the submissions whose work is done, in their order.
void poll(Device& d) {
    while (!d.submissions.isEmpty() && SDL_QueryGPUFence(d.sdl, d.submissions[0].fence)) {
        SDL_ReleaseGPUFence(d.sdl, d.submissions[0].fence);
        Array<Done> done = static_cast<Array<Done>&&>(d.submissions[0].done);
        d.submissions.erase(0);
        for (const Done& call : done)
            call.fn(call.context, PrGpuOutcome_Done, 0);
    }
}

void waitIdle(PrGpuDevice* device) {
    SDL_WaitForGPUIdle(of(device).sdl);
    poll(of(device));
}

void submitUploads(Device& d) {
    if (d.uploads != nullptr)
        SDL_SubmitGPUCommandBuffer(d.uploads);
    d.uploads = nullptr;
}

SDL_GPUCopyPass* beginUpload(Device& d) {
    if (d.uploads == nullptr)
        d.uploads = SDL_AcquireGPUCommandBuffer(d.sdl);
    return SDL_BeginGPUCopyPass(d.uploads);
}

// --- Textures ---

PrGpuTexture add(Device& d, const Texture& texture) {
    for (uint32_t i = 0; i < d.textures.count(); ++i) {
        if (d.textures[i].references == 0) {
            d.textures[i] = texture;
            return PrGpuTexture{i + 1};
        }
    }
    d.textures.push(texture);
    return PrGpuTexture{d.textures.count()};
}

PrStatus textureCreate(PrGpuDevice* device, const PrGpuTextureDesc* desc, PrGpuTexture* out) {
    *out = PrGpuTexture{};
    SDL_GPUTextureCreateInfo info{};
    info.format = formatOf(desc->format);
    info.width = desc->extent.width;
    info.height = desc->extent.height;
    info.layer_count_or_depth = 1;
    info.num_levels = desc->levels;
    if ((desc->usage & PrGpuTextureUsageFlag_Sampled) != 0)
        info.usage |= SDL_GPU_TEXTUREUSAGE_SAMPLER;
    if ((desc->usage & PrGpuTextureUsageFlag_RenderTarget) != 0)
        info.usage |= SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    if (info.format == SDL_GPU_TEXTUREFORMAT_INVALID || desc->kind != PrGpuTextureKind_2d || desc->samples != 1)
        return PrStatus_NotSupported;
    SDL_GPUTexture* texture = SDL_CreateGPUTexture(of(device).sdl, &info);
    if (texture == nullptr)
        return PrStatus_Limit;
    *out = add(of(device), Texture{.texture = texture, .desc = *desc, .references = 1, .borrowed = false});
    return PrStatus_Ok;
}

void textureRetain(PrGpuDevice* device, PrGpuTexture texture) {
    ++of(device).textures[texture.id - 1].references;
}

void textureRelease(PrGpuDevice* device, PrGpuTexture texture) {
    Texture& t = of(device).textures[texture.id - 1];
    if (--t.references == 0 && !t.borrowed)
        SDL_ReleaseGPUTexture(of(device).sdl, t.texture);
}

void textureUpload(PrGpuDevice* device, PrGpuTexture texture, const PrGpuTextureRegion* region, const void* data,
        uint32_t rowBytes, uint32_t) {
    Device& d = of(device);
    const Texture& t = d.textures[texture.id - 1];
    uint32_t row = region->extent.width * SDL_GPUTextureFormatTexelBlockSize(formatOf(t.desc.format));
    SDL_GPUTransferBufferCreateInfo info{};
    info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    info.size = row * region->extent.height;
    SDL_GPUTransferBuffer* memory = SDL_CreateGPUTransferBuffer(d.sdl, &info);
    uint8_t* mapped = static_cast<uint8_t*>(SDL_MapGPUTransferBuffer(d.sdl, memory, false));
    for (uint32_t y = 0; y < region->extent.height; ++y)
        prMemCopy(mapped + size_t(y) * row, static_cast<const uint8_t*>(data) + size_t(y) * rowBytes, row);
    SDL_UnmapGPUTransferBuffer(d.sdl, memory);
    SDL_GPUTextureTransferInfo source{};
    source.transfer_buffer = memory;
    SDL_GPUTextureRegion target{};
    target.texture = t.texture;
    target.mip_level = region->level;
    target.x = region->x;
    target.y = region->y;
    target.w = region->extent.width;
    target.h = region->extent.height;
    target.d = 1;
    SDL_GPUCopyPass* pass = beginUpload(d);
    SDL_UploadToGPUTexture(pass, &source, &target, false);
    SDL_EndGPUCopyPass(pass);
    SDL_ReleaseGPUTransferBuffer(d.sdl, memory);
}

SDL_GPUSamplerAddressMode addressOf(PrGpuAddress address) {
    switch (address) {
        case PrGpuAddress_Repeat: return SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        case PrGpuAddress_Mirror: return SDL_GPU_SAMPLERADDRESSMODE_MIRRORED_REPEAT;
        default: return SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    }
}

PrStatus samplerIntern(PrGpuDevice* device, const PrGpuSamplerDesc* desc, PrGpuSampler* out) {
    Device& d = of(device);
    auto filter = [](PrGpuFilter f) { return f == PrGpuFilter_Linear ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST; };
    SDL_GPUSamplerCreateInfo info{};
    info.mag_filter = filter(desc->magnify);
    info.min_filter = filter(desc->minify);
    info.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    if (desc->mip == PrGpuFilter_Linear)
        info.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
    info.address_mode_u = addressOf(desc->address[0]);
    info.address_mode_v = addressOf(desc->address[1]);
    info.address_mode_w = addressOf(desc->address[2]);
    info.min_lod = desc->minLod;
    info.max_lod = desc->maxLod;
    for (uint32_t i = 0; i < d.samplers.count(); ++i) {
        const PrGpuSamplerDesc& s = d.samplers[i].desc;
        if (s.magnify == desc->magnify && s.minify == desc->minify && s.mip == desc->mip &&
                s.address[0] == desc->address[0] && s.address[1] == desc->address[1] && s.address[2] == desc->address[2] &&
                s.minLod == desc->minLod && s.maxLod == desc->maxLod) {
            *out = PrGpuSampler{i + 1};
            return PrStatus_Ok;
        }
    }
    d.samplers.push(Sampler{*desc, SDL_CreateGPUSampler(d.sdl, &info)});
    *out = PrGpuSampler{d.samplers.count()};
    return PrStatus_Ok;
}

// --- Shaders and pipelines ---

const PrGpuShaderEntry* libraryEntries(const PrGpuShaderLibrary* library, uint32_t* count) {
    *count = static_cast<const Library*>(library)->count;
    return static_cast<const Library*>(library)->entries;
}

void libraryDestroy(PrGpuShaderLibrary* library) {
    prMemoryFree(static_cast<Library*>(library)->entries);
    destroy(static_cast<Library*>(library));
}

PrStatus libraryCreate(PrGpuDevice*, PrGpuShaderEntry* entries, uint32_t count, PrGpuShaderLibrary* PR_NULLABLE* out) {
    Library* library = create<Library>();
    library->destroyFn = libraryDestroy;
    library->entriesFn = libraryEntries;
    library->entries = entries;
    library->count = count;
    *out = library;
    return PrStatus_Ok;
}

#if !defined(__APPLE__)

// Moves what a SPIR-V module of lib/gpu's reads to where SDL binds it: the push constants to the uniform buffer 0 of
// the stage, and a texture and its sampler to one binding of the stage's textures (SDL_CreateGPUShader). SDL binds the
// two as a combined image sampler, which Vulkan lets a shader read as two variables of one binding.
Array<uint32_t> bindForSdl(const PrGpuShaderEntry& entry, bool vertex) {
    enum { OpTypePointer = 32, OpVariable = 59, OpDecorate = 71 };
    enum { StorageUniform = 2, StoragePushConstant = 9, DecorationBinding = 33, DecorationSet = 34 };
    enum { FirstTextureBinding = 10 };      // pr/gpu.slang's PR_GPU_TEXTURE
    Span<const uint32_t> code{reinterpret_cast<const uint32_t*>(entry.code), uint32_t(entry.codeSize / 4)};
    uint32_t push = 0;
    for (uint32_t at = 5; at < code.count(); at += code[at] >> 16) {
        if ((code[at] & 0xffff) == OpVariable && code[at + 3] == StoragePushConstant)
            push = code[at + 2];
    }
    Array<uint32_t> out;
    for (uint32_t i = 0; i < 5; ++i)
        out.push(code[i]);
    bool decorated = push == 0;
    for (uint32_t at = 5; at < code.count(); at += code[at] >> 16) {
        uint32_t words = code[at] >> 16;
        uint32_t op = code[at] & 0xffff;
        if (op == OpDecorate && !decorated) {
            decorated = true;
            const uint32_t decorations[] = {
                4u << 16 | OpDecorate, push, DecorationSet, 1,
                4u << 16 | OpDecorate, push, DecorationBinding, 0,
            };
            for (uint32_t word : decorations)
                out.push(word);
        }
        uint32_t first = out.count();
        for (uint32_t i = 0; i < words; ++i)
            out.push(code[at + i]);
        if (op == OpTypePointer && out[first + 2] == StoragePushConstant)
            out[first + 2] = StorageUniform;
        if (op == OpVariable && out[first + 3] == StoragePushConstant)
            out[first + 3] = StorageUniform;
        if (op == OpDecorate && out[first + 2] == DecorationSet)
            out[first + 3] = vertex ? 0 : 2;
        if (op == OpDecorate && out[first + 2] == DecorationBinding)
            out[first + 3] = (out[first + 3] - FirstTextureBinding) / 2;
    }
    return out;
}

#endif

SDL_GPUShader* PR_NULLABLE shaderOf(Device& d, const PrGpuShaderEntry& entry, bool vertex) {
    SDL_GPUShaderCreateInfo info{};
    info.stage = vertex ? SDL_GPU_SHADERSTAGE_VERTEX : SDL_GPU_SHADERSTAGE_FRAGMENT;
    // What the triangles renderer's shaders read: the push data in the vertex shader, and one texture in the others.
    info.num_uniform_buffers = vertex ? 1 : 0;
    info.num_samplers = vertex ? 0 : 1;
    char name[64]{};
    PR_ASSERT(entry.name.size < sizeof name);
    prMemCopy(name, entry.name.data, entry.name.size);
    info.entrypoint = name;
#if defined(__APPLE__)
    // Metal numbers the push data and the textures as SDL does. The code is a metallib, or Metal's source.
    info.code = entry.code;
    info.code_size = size_t(entry.codeSize);
    bool compiled = entry.codeSize >= 4 && prMemEquals(entry.code, "MTLB", 4);
    info.format = compiled ? SDL_GPU_SHADERFORMAT_METALLIB : SDL_GPU_SHADERFORMAT_MSL;
    return SDL_CreateGPUShader(d.sdl, &info);
#else
    Array<uint32_t> code = bindForSdl(entry, vertex);
    info.code = reinterpret_cast<const Uint8*>(code.span().data());
    info.code_size = size_t(code.count()) * 4;
    info.format = SDL_GPU_SHADERFORMAT_SPIRV;
    return SDL_CreateGPUShader(d.sdl, &info);
#endif
}

SDL_GPUBlendFactor factorOf(PrGpuBlendFactor factor) {
    switch (factor) {
        case PrGpuBlendFactor_Zero: return SDL_GPU_BLENDFACTOR_ZERO;
        case PrGpuBlendFactor_One: return SDL_GPU_BLENDFACTOR_ONE;
        case PrGpuBlendFactor_SourceAlpha: return SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        case PrGpuBlendFactor_OneMinusSourceAlpha: return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        default: return SDL_GPU_BLENDFACTOR_INVALID;
    }
}

SDL_GPUVertexElementFormat vertexFormatOf(PrGpuVertexFormat format) {
    switch (format) {
        case PrGpuVertexFormat_Float2: return SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
        case PrGpuVertexFormat_Unorm8x4: return SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM;
        default: return SDL_GPU_VERTEXELEMENTFORMAT_INVALID;
    }
}

PrStatus pipelineCreate(PrGpuDevice* device, const PrGpuGraphicsPipelineDesc* desc, const PrGpuShaderEntry* vertex,
        const PrGpuShaderEntry* PR_NULLABLE fragment, PrGpuPipeline* out) {
    Device& d = of(device);
    *out = PrGpuPipeline{};
    const PrGpuAttachmentFormats& formats = desc->formats;
    if (fragment == nullptr || formats.colorCount != 1 || formats.samples != 1 || formats.viewCount != 1)
        return PrStatus_NotSupported;
    SDL_GPUVertexBufferDescription buffers[kPrGpuMaxVertexBuffers]{};
    SDL_GPUVertexAttribute attributes[kPrGpuMaxVertexAttributes]{};
    const PrGpuVertexLayout& layout = desc->vertexLayout;
    for (uint32_t i = 0; i < layout.bufferCount; ++i) {
        buffers[i].slot = i;
        buffers[i].pitch = layout.buffers[i].stride;
    }
    for (uint32_t i = 0; i < layout.attributeCount; ++i) {
        attributes[i].location = i;
        attributes[i].buffer_slot = layout.attributes[i].buffer;
        attributes[i].format = vertexFormatOf(layout.attributes[i].format);
        attributes[i].offset = layout.attributes[i].offset;
    }
    const PrGpuBlend& blend = desc->blend[0];
    SDL_GPUColorTargetDescription target{};
    target.format = formatOf(desc->formats.color[0]);
    target.blend_state.enable_blend = blend.enabled;
    target.blend_state.src_color_blendfactor = factorOf(blend.colorSource);
    target.blend_state.dst_color_blendfactor = factorOf(blend.colorTarget);
    target.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
    target.blend_state.src_alpha_blendfactor = factorOf(blend.alphaSource);
    target.blend_state.dst_alpha_blendfactor = factorOf(blend.alphaTarget);
    target.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    SDL_GPUGraphicsPipelineCreateInfo info{};
    info.vertex_shader = shaderOf(d, *vertex, true);
    info.fragment_shader = shaderOf(d, *fragment, false);
    info.vertex_input_state.vertex_buffer_descriptions = buffers;
    info.vertex_input_state.num_vertex_buffers = layout.bufferCount;
    info.vertex_input_state.vertex_attributes = attributes;
    info.vertex_input_state.num_vertex_attributes = layout.attributeCount;
    info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    info.target_info.color_target_descriptions = &target;
    info.target_info.num_color_targets = 1;
    SDL_GPUGraphicsPipeline* pipeline = nullptr;
    if (info.vertex_shader != nullptr && info.fragment_shader != nullptr)
        pipeline = SDL_CreateGPUGraphicsPipeline(d.sdl, &info);
    if (pipeline == nullptr)
        printError("draw_sdl: {}\n", SDL_GetError());
    SDL_ReleaseGPUShader(d.sdl, info.vertex_shader);
    SDL_ReleaseGPUShader(d.sdl, info.fragment_shader);
    if (pipeline == nullptr)
        return PrStatus_NotSupported;
    d.pipelines.push(Pipeline{.pipeline = pipeline, .references = 1});
    *out = PrGpuPipeline{d.pipelines.count()};
    return PrStatus_Ok;
}

void pipelineRetain(PrGpuDevice* device, PrGpuPipeline pipeline) {
    ++of(device).pipelines[pipeline.id - 1].references;
}

void pipelineRelease(PrGpuDevice* device, PrGpuPipeline pipeline) {
    Pipeline& p = of(device).pipelines[pipeline.id - 1];
    if (--p.references == 0)
        SDL_ReleaseGPUGraphicsPipeline(of(device).sdl, p.pipeline);
}

// --- Passes ---

PrGpuPass* passBegin(PrGpuCommands* commands, const PrGpuPassDesc* desc) {
    Commands& c = of(commands);
    PR_ASSERT(desc->native == nullptr && desc->colorCount == 1 && desc->depthStencil.texture.id == 0);
    const Texture& t = c.device->textures[desc->color[0].texture.id - 1];
    SDL_GPUColorTargetInfo target{};
    target.texture = t.texture;
    target.mip_level = desc->color[0].level;
    PrColor clear = desc->clearColor[0];
    target.clear_color = SDL_FColor{clear.r, clear.g, clear.b, clear.a};
    switch (desc->color[0].load) {
        case PrGpuLoad_Keep: target.load_op = SDL_GPU_LOADOP_LOAD; break;
        case PrGpuLoad_Clear: target.load_op = SDL_GPU_LOADOP_CLEAR; break;
        default: target.load_op = SDL_GPU_LOADOP_DONT_CARE; break;
    }
    target.store_op = SDL_GPU_STOREOP_STORE;
    c.pass.pass = SDL_BeginGPURenderPass(c.buffer, &target, 1, nullptr);
    c.pass.formats = PrGpuAttachmentFormats{.colorCount = 1, .samples = 1, .viewCount = 1};
    c.pass.formats.color[0] = t.desc.format;
    c.pass.extent = PrUVec2{t.desc.extent.width, t.desc.extent.height};
    return &c.pass;
}

void setVertexBuffer(PrGpuPass* pass, uint32_t slot, PrGpuBuffer buffer, uint64_t offset) {
    SDL_GPUBufferBinding binding{of(pass).commands->streams[buffer.id - 1].buffer, Uint32(offset)};
    SDL_BindGPUVertexBuffers(of(pass).pass, slot, &binding, 1);
}

void setIndexBuffer(PrGpuPass* pass, PrGpuBuffer buffer, uint64_t offset, bool wide) {
    SDL_GPUBufferBinding binding{of(pass).commands->streams[buffer.id - 1].buffer, Uint32(offset)};
    SDL_GPUIndexElementSize size = wide ? SDL_GPU_INDEXELEMENTSIZE_32BIT : SDL_GPU_INDEXELEMENTSIZE_16BIT;
    SDL_BindGPUIndexBuffer(of(pass).pass, &binding, size);
}

void setViewport(PrGpuPass* pass, PrRect v, float minDepth, float maxDepth) {
    SDL_GPUViewport viewport{v.left, v.top, v.right - v.left, v.bottom - v.top, minDepth, maxDepth};
    SDL_SetGPUViewport(of(pass).pass, &viewport);
}

void setScissor(PrGpuPass* pass, PrIRect s) {
    SDL_Rect scissor{s.left, s.top, s.right - s.left, s.bottom - s.top};
    SDL_SetGPUScissor(of(pass).pass, &scissor);
}

void drawIndexed(PrGpuPass* pass, uint32_t count, uint32_t instances, uint32_t first, int32_t vertexOffset,
        uint32_t firstInstance) {
    SDL_DrawGPUIndexedPrimitives(of(pass).pass, count, instances, first, vertexOffset, firstInstance);
}

// --- Commands ---

void* stream(PrGpuCommands* commands, uint64_t size, PrGpuBufferUsageFlags, PrGpuBuffer* buffer, uint64_t* offset) {
    Commands& c = of(commands);
    SDL_GPUDevice* sdl = c.device->sdl;
    Stream s{.size = uint32_t(size > 4 ? size : 4)};
    SDL_GPUTransferBufferCreateInfo memory{};
    memory.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    memory.size = s.size;
    s.memory = SDL_CreateGPUTransferBuffer(sdl, &memory);
    SDL_GPUBufferCreateInfo info{};
    info.usage = SDL_GPU_BUFFERUSAGE_VERTEX | SDL_GPU_BUFFERUSAGE_INDEX;
    info.size = s.size;
    s.buffer = SDL_CreateGPUBuffer(sdl, &info);
    c.streams.push(s);
    *buffer = PrGpuBuffer{c.streams.count()};
    *offset = 0;
    return SDL_MapGPUTransferBuffer(sdl, s.memory, false);
}

void setPush(PrGpuCommands* commands, const void* data, uint32_t size) {
    SDL_PushGPUVertexUniformData(of(commands).buffer, 0, data, size);
}

void setPipeline(PrGpuCommands* commands, PrGpuPipeline pipeline) {
    Commands& c = of(commands);
    SDL_BindGPUGraphicsPipeline(c.pass.pass, c.device->pipelines[pipeline.id - 1].pipeline);
}

void setTexture(PrGpuCommands* commands, uint32_t slot, PrGpuTexture texture, PrGpuSampler sampler) {
    Commands& c = of(commands);
    SDL_GPUTextureSamplerBinding binding{};
    binding.texture = c.device->textures[texture.id - 1].texture;
    binding.sampler = c.device->samplers[sampler.id - 1].sampler;
    SDL_BindGPUFragmentSamplers(c.pass.pass, slot, &binding, 1);
}

// Copies the streams to their buffers, if they are used, and frees the command buffer's own objects.
void finish(Commands& c, bool used) {
    Device& d = *c.device;
    for (const Stream& s : c.streams) {
        SDL_UnmapGPUTransferBuffer(d.sdl, s.memory);
        if (used) {
            SDL_GPUTransferBufferLocation source{s.memory, 0};
            SDL_GPUBufferRegion target{s.buffer, 0, s.size};
            SDL_GPUCopyPass* pass = beginUpload(d);
            SDL_UploadToGPUBuffer(pass, &source, &target, false);
            SDL_EndGPUCopyPass(pass);
        }
        SDL_ReleaseGPUTransferBuffer(d.sdl, s.memory);
        SDL_ReleaseGPUBuffer(d.sdl, s.buffer);
    }
}

PrGpuFence submit(PrGpuCommands* commands) {
    Commands& c = of(commands);
    Device& d = *c.device;
    finish(c, true);
    submitUploads(d);
    Submission submission{
        .number = ++d.submitted,
        .fence = SDL_SubmitGPUCommandBufferAndAcquireFence(c.buffer),
        .done = static_cast<Array<Done>&&>(c.done),
    };
    PrGpuFence fence = submission.number;
    d.submissions.push(static_cast<Submission&&>(submission));
    destroy(&c);
    return fence;
}

void cancel(PrGpuCommands* commands) {
    Commands& c = of(commands);
    finish(c, false);
    SDL_CancelGPUCommandBuffer(c.buffer);
    for (const Done& call : c.done)
        call.fn(call.context, PrGpuOutcome_Cancelled, 0);
    destroy(&c);
}

bool commandsBegin(PrGpuDevice* device, const PrGpuCommandsOptions*, PrGpuCommands* PR_NULLABLE* out) {
    Device& d = of(device);
    poll(d);
    *out = nullptr;
    SDL_GPUCommandBuffer* buffer = SDL_AcquireGPUCommandBuffer(d.sdl);
    if (buffer == nullptr)
        return false;
    Commands* c = create<Commands>();
    c->device = &d;
    c->buffer = buffer;
    c->deviceFn = [](const PrGpuCommands* commands) -> PrGpuDevice* {
        return static_cast<const Commands*>(commands)->device;
    };
    c->submitFn = submit;
    c->cancelFn = cancel;
    c->streamFn = stream;
    c->setPushFn = setPush;
    leaveOut(c->setUniformsFn);
    c->setPipelineFn = setPipeline;
    leaveOut(c->setBufferFn);
    leaveOut(c->setRwBufferFn);
    c->setTextureFn = setTexture;
    leaveOut(c->setRwTextureFn);
    leaveOut(c->dispatchFn);
    leaveOut(c->dispatchIndirectFn);
    leaveOut(c->copyBufferFn);
    leaveOut(c->copyTextureFn);
    leaveOut(c->copyBufferToTextureFn);
    leaveOut(c->copyTextureToBufferFn);
    leaveOut(c->generateMipmapsFn);
    c->onDoneFn = [](PrGpuCommands* commands, PrGpuDoneFn done, void* PR_NULLABLE context) {
        of(commands).done.push(Done{done, context});
    };
    c->pushGroupFn = [](PrGpuCommands*, PrStringView) {};
    c->popGroupFn = [](PrGpuCommands*) {};
    // SDL places the barriers itself.
    c->bufferBarrierFn = [](PrGpuCommands*, PrGpuBuffer, PrGpuAccessFlags, PrGpuAccessFlags) {};
    c->textureBarrierFn = [](PrGpuCommands*, PrGpuTexture, PrGpuSubresources, PrGpuAccessFlags, PrGpuAccessFlags) {};
    c->globalBarrierFn = [](PrGpuCommands*, PrGpuAccessFlags, PrGpuAccessFlags) {};
    leaveOut(c->nativeStateSyncFn);
    c->passBeginFn = passBegin;
    Pass& p = c->pass;
    p.commands = c;
    p.commandsFn = [](const PrGpuPass* pass) -> PrGpuCommands* { return static_cast<const Pass*>(pass)->commands; };
    p.formatsFn = [](const PrGpuPass* pass) { return static_cast<const Pass*>(pass)->formats; };
    p.extentFn = [](const PrGpuPass* pass) { return static_cast<const Pass*>(pass)->extent; };
    p.endFn = [](PrGpuPass* pass) { SDL_EndGPURenderPass(of(pass).pass); };
    p.setViewportFn = setViewport;
    p.setScissorFn = setScissor;
    leaveOut(p.setBlendConstantFn);
    leaveOut(p.setStencilReferenceFn);
    p.setIndexBufferFn = setIndexBuffer;
    p.setVertexBufferFn = setVertexBuffer;
    leaveOut(p.drawFn);
    p.drawIndexedFn = drawIndexed;
    leaveOut(p.drawIndirectFn);
    leaveOut(p.drawIndexedIndirectFn);
    *out = c;
    return true;
}

// --- The device ---

PrGpuDeviceInfo info(const PrGpuDevice* device) {
    return PrGpuDeviceInfo{
        .adapter = SDL_GetGPUDeviceDriver(of(device).sdl),
        .backend = "sdl",
        .maxTextureSize = 8192,
        .maxViews = 1,
        .sampleCounts = 1,
        .limits = prGpuDeviceLimitsDefault(),
        .maxTextureSlots = 1,
        .storageOffsetAlignment = 256,
    };
}

void deviceDestroy(PrGpuDevice* device) {
    Device& d = of(device);
    submitUploads(d);
    waitIdle(device);
    for (const Sampler& s : d.samplers)
        SDL_ReleaseGPUSampler(d.sdl, s.sampler);
    prGpuDeviceWorkReset(device);
    destroy(&d);
}

} // namespace

SDL_GPUDevice* PR_NULLABLE gpuSdlDeviceCreate(void) {
    SDL_PropertiesID options = SDL_CreateProperties();
    SDL_SetBooleanProperty(options, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, true);
#if defined(__APPLE__)
    SDL_SetBooleanProperty(options, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_METALLIB_BOOLEAN, true);
    SDL_SetBooleanProperty(options, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_MSL_BOOLEAN, true);
#else
    // Prax's SPIR-V is of version 1.6, which Vulkan 1.3 takes. SDL asks for Vulkan 1.0 by default.
    SDL_GPUVulkanOptions vulkan{};
    vulkan.vulkan_api_version = 1u << 22 | 3u << 12;
    SDL_SetBooleanProperty(options, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true);
    SDL_SetPointerProperty(options, SDL_PROP_GPU_DEVICE_CREATE_VULKAN_OPTIONS_POINTER, &vulkan);
#endif
    SDL_GPUDevice* device = SDL_CreateGPUDeviceWithProperties(options);
    SDL_DestroyProperties(options);
    return device;
}

PrGpuDevice* gpuSdlCreate(SDL_GPUDevice* sdl) {
    Device* d = create<Device>();
    d->sdl = sdl;
    d->destroyFn = deviceDestroy;
    d->infoFn = info;
    d->shaderTargetFn = [](const PrGpuDevice*) {
#if defined(__APPLE__)
        return PrGpuShaderTarget(PrGpuShaderTarget_Metal);
#else
        return PrGpuShaderTarget(PrGpuShaderTarget_Spirv);
#endif
    };
    auto none = [](const PrGpuDevice*) { return uint32_t(0); };
    d->nativeTargetsFn = none;
    d->nativeTexturesFn = none;
    d->nativeBuffersFn = none;
    d->adoptedTexturesFn = none;
    d->stageFn = [](const PrGpuDevice*) { return PrGpuDeviceStage(PrGpuDeviceStage_Ready); };
    d->lostStatusFn = [](const PrGpuDevice*) { return PrStatus(PrStatus_Ok); };
    leaveOut(d->simulateLossFn);
    d->isCompleteFn = [](const PrGpuDevice* device, PrGpuFence fence) {
        for (const Submission& s : of(device).submissions) {
            if (s.number <= fence && !SDL_QueryGPUFence(of(device).sdl, s.fence))
                return false;
        }
        return true;
    };
    d->waitFn = [](PrGpuDevice* device, PrGpuFence) { waitIdle(device); };
    d->waitIdleFn = waitIdle;
    d->validationErrorsFn = [](PrGpuDevice*) { return uint32_t(0); };
    d->supportsFormatFn = [](const PrGpuDevice*, PrGpuFormat format, PrGpuTextureUsageFlags) {
        return formatOf(format) != SDL_GPU_TEXTUREFORMAT_INVALID;
    };
    leaveOut(d->bufferCreateFn);
    leaveOut(d->bufferRetainFn);
    leaveOut(d->bufferReleaseFn);
    leaveOut(d->bufferDescFn);
    leaveOut(d->bufferStorageHandleFn);
    leaveOut(d->bufferMapFn);
    leaveOut(d->bufferUploadFn);
    d->textureCreateFn = textureCreate;
    leaveOut(d->textureCreateViewFn);
    d->textureRetainFn = textureRetain;
    d->textureReleaseFn = textureRelease;
    d->textureDescFn = [](const PrGpuDevice* device, PrGpuTexture texture) {
        return of(device).textures[texture.id - 1].desc;
    };
    leaveOut(d->textureStorageHandleFn);
    d->textureUploadFn = textureUpload;
    d->samplerInternFn = samplerIntern;
    d->shaderLibraryCreateFn = libraryCreate;
    d->graphicsPipelineCreateFn = pipelineCreate;
    leaveOut(d->computePipelineCreateFn);
    d->pipelineRetainFn = pipelineRetain;
    d->pipelineReleaseFn = pipelineRelease;
    leaveOut(d->pipelineGroupSizeFn);
    d->commandsBeginFn = commandsBegin;
    leaveOut(d->swapChainCreateFn);
    prGpuDeviceWorkInit(d);
    return d;
}

SDL_GPUCommandBuffer* gpuSdlCommandBuffer(PrGpuCommands* commands) {
    return of(commands).buffer;
}

PrGpuTexture gpuSdlTextureOf(PrGpuDevice* device, SDL_GPUTexture* texture, PrGpuFormat format, PrUVec2 extent) {
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, extent, PrGpuTextureUsageFlag_RenderTarget);
    return add(of(device), Texture{.texture = texture, .desc = desc, .references = 1, .borrowed = true});
}

PrGpuFormat gpuSdlFormatFrom(SDL_GPUTextureFormat format) {
    constexpr PrGpuFormat kKnown[] = {PrGpuFormat_Rgba8, PrGpuFormat_Bgra8, PrGpuFormat_Rgba16F};
    for (PrGpuFormat known : kKnown) {
        if (formatOf(known) == format)
            return known;
    }
    return PrGpuFormat_None;
}
