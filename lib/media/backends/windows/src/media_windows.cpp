// The Media Foundation media codec: resources that the source reader reads, and the coded frames of media sources and
// movies, which the system's decoders decode (sampleDecoderCreate).

#include "pr/media_windows.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/media_audio.h"
#include "pr/media_backend.h"
#include "pr/media_h264.h"
#include "pr/media_h265.h"
#include "pr/media_nal.h"
#include "pr/media_picture.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/mime.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/thread.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_4.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <objbase.h>
#include <shlwapi.h>
#include <wmcodecdsp.h>

namespace pr_impl {

namespace {

// The frames that a decoder keeps decoded ahead of the time last asked for.
constexpr uint32_t kFramesAhead = 4;

// How far past the last decoded frame a request may be before the decoder seeks to it rather than decoding toward it,
// in seconds.
constexpr double kSeekAhead = 1;

// The units of a Media Foundation time, per second.
constexpr double kTicksPerSecond = 10000000;

struct WindowsCodec : PrMediaCodec {
    // Keeps the multithreaded apartment alive, so that every thread that has not joined an apartment is implicitly a
    // member of it. A caller's thread and a decoding thread can then use Media Foundation without initializing COM.
    CO_MTA_USAGE_COOKIE apartment;
};

// Releases a COM object, if any, and forgets it.
template <typename T>
void release(T* PR_NULLABLE& object) {
    if (object != nullptr)
        object->Release();
    object = nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------
// Pictures
//
// The system's decoders decode video on a Direct3D 11 device on the adapter of the device that reads the pictures, into
// NV12 or P010. Each picture is a copy of what a decoder gives in a texture that the reading device shares by its
// handle (PrGpuNativeTextureKind_Win32Handle), so that the decoder's own few textures are free again at once, and the
// picture reaches the reading device without leaving the GPU. A reading device that adopts no such texture, and a
// decoder that decodes into memory, give pictures whose planes are in memory.

struct WindowsVideoDevice;

// A texture of the pictures of a video device, which a reading device shares by its handle.
struct SharedTexture {
    WindowsVideoDevice* owner;
    ID3D11Texture2D* texture;
    HANDLE handle;                  // an NT handle of the texture
    DXGI_FORMAT format;
    PrUVec2 extent;
};

// The Direct3D 11 device that a video track decodes on, which the track's decoder and its pictures in shared textures
// hold. `mutex` guards the references and the textures that no picture holds.
struct WindowsVideoDevice {
    ID3D11Device5* device;
    ID3D11DeviceContext4* context;
    ID3D11Multithread* multithread;     // which serializes the context's users: the system's decoder and the copies
    IMFDXGIDeviceManager* manager;
    ID3D11Fence* fence;                 // which the device signals once a copy is done
    uint64_t fenceValue;
    HANDLE done;                        // the event of the fence's value

    PrMutex mutex;
    uint32_t references;
    RawArray<SharedTexture*> free;
};

void sharedTextureDestroy(SharedTexture* t) {
    CloseHandle(t->handle);
    t->texture->Release();
    prMemoryFree(t);
}

void videoDeviceRelease(WindowsVideoDevice* v) {
    prMutexLock(&v->mutex);
    bool last = --v->references == 0;
    prMutexUnlock(&v->mutex);
    if (!last)
        return;
    for (uint32_t i = 0; i < v->free.count; ++i)
        sharedTextureDestroy(v->free.data[i]);
    v->free.reset();
    if (v->done != nullptr)
        CloseHandle(v->done);
    release(v->fence);
    release(v->manager);
    release(v->multithread);
    release(v->context);
    release(v->device);
    prMutexReset(&v->mutex);
    prMemoryFree(v);
}

// Creates a video device on the adapter of `luid`, or on the system's default adapter for zero.
WindowsVideoDevice* PR_NULLABLE videoDeviceCreate(uint64_t luid) {
    IDXGIAdapter1* adapter = nullptr;
    if (luid != 0) {
        IDXGIFactory4* factory = nullptr;
        LUID id{.LowPart = DWORD(luid), .HighPart = LONG(luid >> 32)};
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
            factory->EnumAdapterByLuid(id, IID_PPV_ARGS(&adapter));
        release(factory);
    }
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_1;
    HRESULT made = D3D11CreateDevice(adapter, adapter != nullptr ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
        nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION,
        &device, nullptr, &context);
    release(adapter);
    if (FAILED(made))
        return nullptr;
    WindowsVideoDevice* v = allocZeroed<WindowsVideoDevice>();
    prMutexInit(&v->mutex);
    v->references = 1;
    UINT token = 0;
    bool ready = SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&v->device))) &&
        SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&v->context))) &&
        SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&v->multithread))) &&
        SUCCEEDED(v->device->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&v->fence))) &&
        SUCCEEDED(MFCreateDXGIDeviceManager(&token, &v->manager)) && SUCCEEDED(v->manager->ResetDevice(device, token));
    release(device);
    release(context);
    if (ready) {
        v->multithread->SetMultithreadProtected(TRUE);
        v->done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        ready = v->done != nullptr;
    }
    if (!ready) {
        videoDeviceRelease(v);
        return nullptr;
    }
    return v;
}

// Takes a shared texture of `format` and `extent` that no picture holds, or makes one. Returns null if the device makes
// no such texture.
SharedTexture* PR_NULLABLE sharedTextureTake(WindowsVideoDevice* v, DXGI_FORMAT format, PrUVec2 extent) {
    SharedTexture* found = nullptr;
    prMutexLock(&v->mutex);
    while (found == nullptr && v->free.count != 0) {
        SharedTexture* t = v->free.data[v->free.count - 1];
        v->free.pop();
        // The textures of another format or extent are of pictures before a change of the sequence.
        if (t->format == format && t->extent.x == extent.x && t->extent.y == extent.y)
            found = t;
        else
            sharedTextureDestroy(t);
    }
    if (found != nullptr)
        ++v->references;
    prMutexUnlock(&v->mutex);
    if (found != nullptr)
        return found;
    D3D11_TEXTURE2D_DESC desc{
        .Width = extent.x,
        .Height = extent.y,
        .MipLevels = 1,
        .ArraySize = 1,
        .Format = format,
        .SampleDesc = {1, 0},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_SHADER_RESOURCE,
        .MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE,
    };
    ID3D11Texture2D* texture = nullptr;
    IDXGIResource1* resource = nullptr;
    HANDLE handle = nullptr;
    bool made = SUCCEEDED(v->device->CreateTexture2D(&desc, nullptr, &texture)) &&
        SUCCEEDED(texture->QueryInterface(IID_PPV_ARGS(&resource))) &&
        SUCCEEDED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr,
            &handle));
    release(resource);
    if (!made) {
        release(texture);
        return nullptr;
    }
    SharedTexture* t = allocZeroed<SharedTexture>();
    *t = SharedTexture{.owner = v, .texture = texture, .handle = handle, .format = format, .extent = extent};
    prMutexLock(&v->mutex);
    ++v->references;
    prMutexUnlock(&v->mutex);
    return t;
}

// Gives a shared texture back to its device once the reading device is done with it.
void sharedTextureRelease(void* PR_NULLABLE context) {
    SharedTexture* t = static_cast<SharedTexture*>(context);
    WindowsVideoDevice* v = t->owner;
    prMutexLock(&v->mutex);
    v->free.push(t);
    prMutexUnlock(&v->mutex);
    videoDeviceRelease(v);
}

// Returns the Y'CbCr of pictures of the decoder's output type, as far as the type says: of BT.709 for high definition
// and BT.601 otherwise where it says no matrix, as players show video that does not say.
PrColorYcbcr ycbcrOfType(IMFMediaType* type, bool deep, PrUVec2 extent) {
    UINT32 matrix = MFVideoTransferMatrix_Unknown;
    UINT32 range = MFNominalRange_Unknown;
    UINT32 siting = MFVideoChromaSubsampling_Unknown;
    type->GetUINT32(MF_MT_YUV_MATRIX, &matrix);
    type->GetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, &range);
    type->GetUINT32(MF_MT_VIDEO_CHROMA_SITING, &siting);
    uint8_t cicp = extent.y > 576 ? 1 : 6;
    switch (matrix) {
        case MFVideoTransferMatrix_BT709: cicp = 1; break;
        case MFVideoTransferMatrix_BT601: cicp = 6; break;
        case MFVideoTransferMatrix_SMPTE240M: cicp = 7; break;
        case MFVideoTransferMatrix_BT2020_10:
        case MFVideoTransferMatrix_BT2020_12: cicp = 9; break;
        default: break;
    }
    // Chroma sited with luma along both axes is at the top left, along x alone at the left, and else at the center.
    uint8_t location = 0;
    bool cositedX = (siting & MFVideoChromaSubsampling_Horizontally_Cosited) != 0;
    bool cositedY = (siting & MFVideoChromaSubsampling_Vertically_Cosited) != 0;
    if (siting != MFVideoChromaSubsampling_Unknown)
        location = cositedX ? (cositedY ? 2 : 0) : 1;
    PrColorYcbcr ycbcr{
        .bitDepth = uint8_t(deep ? 10 : 8),
        .siting = prColorChromaSitingFromCicp(location),
        .subsamplingX = 1,
        .subsamplingY = 1,
    };
    prColorYcbcrFromCicp(cicp, 2, range == MFNominalRange_0_255, &ycbcr);
    return ycbcr;
}

// What a picture of a decoder's output is: its format, the extent of its buffer and of the area that displays, which is
// at the top left, and its Y'CbCr.
struct VideoOutput {
    PrGpuFormat format;
    DXGI_FORMAT dxgi;
    PrUVec2 frameExtent;
    PrUVec2 extent;
    PrColorYcbcr ycbcr;
};

// Reads what a picture of a decoder's output `type` is into `out`, whose area that displays is at most `limit`, and
// whose Y'CbCr is `known` where the bitstream says it, and else what the type says. Returns false for a type of neither
// NV12 nor P010.
bool outputOf(IMFMediaType* type, PrUVec2 limit, const PrColorYcbcr* PR_NULLABLE known, VideoOutput* out) {
    GUID subtype{};
    UINT32 width = 0;
    UINT32 height = 0;
    type->GetGUID(MF_MT_SUBTYPE, &subtype);
    MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &width, &height);
    bool deep = subtype == MFVideoFormat_P010;
    *out = VideoOutput{
        .format = PrGpuFormat(deep ? PrGpuFormat_Gbr10Biplanar420 : PrGpuFormat_Gbr8Biplanar420),
        .dxgi = deep ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12,
        .frameExtent = {width, height},
        .extent = {limit.x < width ? limit.x : width, limit.y < height ? limit.y : height},
    };
    MFVideoArea aperture{};
    if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&aperture), sizeof(aperture),
            nullptr)) && aperture.Area.cx > 0 && aperture.Area.cy > 0) {
        out->extent.x = uint32_t(aperture.Area.cx) < width ? uint32_t(aperture.Area.cx) : width;
        out->extent.y = uint32_t(aperture.Area.cy) < height ? uint32_t(aperture.Area.cy) : height;
    }
    out->ycbcr = known != nullptr ? *known : ycbcrOfType(type, deep, out->extent);
    out->ycbcr.bitDepth = uint8_t(deep ? 10 : 8);
    return (subtype == MFVideoFormat_NV12 || deep) && width != 0 && height != 0;
}

// Where a decoder's pictures go: the video device that it decodes on, if it decodes on a GPU, and the device that reads
// them, if any.
struct VideoPictures {
    WindowsVideoDevice* PR_NULLABLE video;
    PrGpuDevice* PR_NULLABLE device;
    bool refused;       // the reading device refused a shared texture of the decoder's pictures, and reads memory
};

// Returns a picture of planes in memory at `bytes`, whose rows are `stride` bytes apart and whose chroma follows `rows`
// rows of luma.
const PrTextureSource* planesPicture(const VideoOutput& o, const uint8_t* bytes, size_t stride, uint32_t rows) {
    PrPixelView planes[2] = {
        {bytes, stride, o.extent},
        {bytes + stride * rows, stride, PrUVec2{(o.extent.x + 1) / 2, (o.extent.y + 1) / 2}},
    };
    return prMediaPlanarPicture(o.format, o.extent, &o.ycbcr, planes);
}

// Returns a picture of subresource `index` of `texture`, which a decoder decoded into: a copy that the reading device
// adopts, or else its planes read back into memory. Returns null if neither could be made.
const PrTextureSource* PR_NULLABLE texturePicture(VideoPictures& d, const VideoOutput& o, ID3D11Texture2D* texture, UINT index) {
    WindowsVideoDevice& v = *d.video;
    PrUVec2 even{alignUp(o.extent.x, 2u), alignUp(o.extent.y, 2u)};
    D3D11_BOX box{0, 0, 0, even.x, even.y, 1};
    bool adopts = d.device != nullptr && !d.refused &&
        prGpuDeviceAdoptsTexture(d.device, PrGpuNativeTextureKind_Win32Handle);
    SharedTexture* shared = adopts ? sharedTextureTake(&v, o.dxgi, even) : nullptr;
    if (shared != nullptr) {
        v.multithread->Enter();
        v.context->CopySubresourceRegion(shared->texture, 0, 0, 0, 0, texture, index, &box);
        uint64_t value = ++v.fenceValue;
        v.context->Signal(v.fence, value);
        v.fence->SetEventOnCompletion(value, v.done);
        v.multithread->Leave();
        // An adopted texture holds its final contents, so the copy is done before the reading device has it.
        WaitForSingleObject(v.done, INFINITE);
        PrGpuNativeTexture native{.kind = PrGpuNativeTextureKind_Win32Handle, .win32Handle = shared->handle};
        PrGpuTextureDesc desc = prGpuTextureDesc2d(o.format, even, PrGpuTextureUsageFlag_Sampled);
        PrGpuTexture adopted{};
        PrStatus status = prGpuTextureAdopt(d.device, &native, &desc, sharedTextureRelease, shared, &adopted);
        if (status == PrStatus_Ok)
            return prMediaGpuPicture(d.device, adopted, o.extent, &o.ycbcr);
        sharedTextureRelease(shared);
        d.refused = status == PrStatus_NotSupported;
    }
    D3D11_TEXTURE2D_DESC desc{
        .Width = even.x,
        .Height = even.y,
        .MipLevels = 1,
        .ArraySize = 1,
        .Format = o.dxgi,
        .SampleDesc = {1, 0},
        .Usage = D3D11_USAGE_STAGING,
        .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
    };
    ID3D11Texture2D* staging = nullptr;
    if (FAILED(v.device->CreateTexture2D(&desc, nullptr, &staging)))
        return nullptr;
    const PrTextureSource* picture = nullptr;
    v.multithread->Enter();
    v.context->CopySubresourceRegion(staging, 0, 0, 0, 0, texture, index, &box);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(v.context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
        picture = planesPicture(o, static_cast<const uint8_t*>(mapped.pData), mapped.RowPitch, even.y);
        v.context->Unmap(staging, 0);
    }
    v.multithread->Leave();
    staging->Release();
    return picture;
}

// Returns a picture of a sample of a decoder's output `o`, or null if it has none.
const PrTextureSource* PR_NULLABLE samplePicture(VideoPictures& d, const VideoOutput& o, IMFSample* sample) {
    IMFMediaBuffer* buffer = nullptr;
    if (FAILED(sample->GetBufferByIndex(0, &buffer)))
        return nullptr;
    const PrTextureSource* picture = nullptr;
    IMFDXGIBuffer* dxgi = nullptr;
    ID3D11Texture2D* texture = nullptr;
    UINT index = 0;
    IMF2DBuffer* planar = nullptr;
    if (d.video != nullptr && SUCCEEDED(buffer->QueryInterface(IID_PPV_ARGS(&dxgi))) &&
            SUCCEEDED(dxgi->GetResource(IID_PPV_ARGS(&texture))) && SUCCEEDED(dxgi->GetSubresourceIndex(&index))) {
        picture = texturePicture(d, o, texture, index);
    } else if (SUCCEEDED(buffer->QueryInterface(IID_PPV_ARGS(&planar)))) {
        BYTE* bytes = nullptr;
        LONG pitch = 0;
        if (SUCCEEDED(planar->Lock2D(&bytes, &pitch))) {
            if (pitch > 0)
                picture = planesPicture(o, bytes, size_t(pitch), o.frameExtent.y);
            planar->Unlock2D();
        }
    } else {
        BYTE* bytes = nullptr;
        if (SUCCEEDED(buffer->Lock(&bytes, nullptr, nullptr))) {
            size_t texel = o.format == PrGpuFormat_Gbr10Biplanar420 ? 2 : 1;
            picture = planesPicture(o, bytes, o.frameExtent.x * texel, o.frameExtent.y);
            buffer->Unlock();
        }
    }
    release(planar);
    release(texture);
    release(dxgi);
    buffer->Release();
    return picture;
}

// A decoded frame, which holds its picture.
struct WindowsFrame {
    const PrTextureSource* picture;
    double time;
    uint64_t serial;
};

// A decoder of a resource that the source reader reads, which decodes its video as the system's decoders decode a
// track's coded frames (VideoPictures).
struct WindowsDecoder : PrMediaDecoder {
    IMFSourceReader* reader;
    DWORD videoStream;
    bool hasVideo;

    // The decoding thread's alone once it starts.
    VideoPictures pictures;
    VideoOutput output;

    // The decoding thread, which `mutex` and `wake` coordinate with the decoder's user.
    PrThread thread;
    PrMutex mutex;
    PrCondition wake;

    // Guarded by `mutex`.
    RawArray<WindowsFrame> frames; // decoded, in time order, from the last at or before `wanted` on
    double wanted;                 // the time last asked for
    double seekTo;                 // a time to restart decoding at, or NaN
    double start;                  // the time that decoding last started at
    double through;                // the time of the last frame decoded since then, or -infinity
    bool dropped;                  // frames decoded since `start` were dropped from the front
    bool ended;                    // every frame since `start` is decoded
    bool stopping;
    bool waiting;                  // the last frame returned was not current or had no known end, or none was
    uint64_t serials;

    // The audio, which a reader of its own decodes, so that seeking it does not disturb the frames.
    IMFSourceReader* PR_NULLABLE audioReader;
    DWORD audioStream;
    PrMediaAudioQueue* PR_NULLABLE queue;
    PrThread audioThread;
    bool audioStarted;
};

// A decoder that a codec of a MIME type's codecs parameter (rfc6381) needs.
struct CodecProbe {
    const char* prefix;
    const GUID* major;
    const GUID* subtype;
};

constexpr CodecProbe kCodecProbes[] = {
    {"avc1", &MFMediaType_Video, &MFVideoFormat_H264},
    {"avc3", &MFMediaType_Video, &MFVideoFormat_H264},
    {"hev1", &MFMediaType_Video, &MFVideoFormat_HEVC},
    {"hvc1", &MFMediaType_Video, &MFVideoFormat_HEVC},
    {"vp8", &MFMediaType_Video, &MFVideoFormat_VP80},
    {"vp9", &MFMediaType_Video, &MFVideoFormat_VP90},
    {"vp09", &MFMediaType_Video, &MFVideoFormat_VP90},
    {"av01", &MFMediaType_Video, &MFVideoFormat_AV1},
    {"mp4a", &MFMediaType_Audio, &MFAudioFormat_AAC},
    {"mp3", &MFMediaType_Audio, &MFAudioFormat_MP3},
    {"opus", &MFMediaType_Audio, &MFAudioFormat_Opus},
    {"flac", &MFMediaType_Audio, &MFAudioFormat_FLAC},
};

// The essences of the MIME types of the containers that Media Foundation reads.
constexpr PrStringView kContainerTypes[] = {
    "video/mp4", "audio/mp4", "video/quicktime", "audio/mpeg", "audio/mp3", "audio/wav", "audio/wave", "audio/x-wav",
    "video/webm", "audio/webm",
};

// Returns the MIME type of the container that the bytes begin with, or null for none that Media Foundation reads.
const wchar_t* PR_NULLABLE containerType(PrByteView bytes) {
    const uint8_t* b = bytes.data;
    if (bytes.size >= 12 && memcmp(b + 4, "ftyp", 4) == 0)
        return memcmp(b + 8, "qt  ", 4) == 0 ? L"video/quicktime" : L"video/mp4";
    if (bytes.size >= 8 && (memcmp(b + 4, "moov", 4) == 0 || memcmp(b + 4, "mdat", 4) == 0))
        return L"video/quicktime";
    if (bytes.size >= 12 && memcmp(b, "RIFF", 4) == 0 && memcmp(b + 8, "WAVE", 4) == 0)
        return L"audio/wav";
    if (bytes.size >= 3 && (memcmp(b, "ID3", 3) == 0 || (b[0] == 0xff && (b[1] & 0xe0) == 0xe0)))
        return L"audio/mpeg";
    if (bytes.size >= 4 && memcmp(b, "\x1a\x45\xdf\xa3", 4) == 0)
        return L"video/webm";
    return nullptr;
}

// Returns the status of a failure to open a resource: the system lacks what the resource needs, or the resource is
// corrupt.
PrStatus statusFromResult(HRESULT result) {
    switch (result) {
        case MF_E_UNSUPPORTED_BYTESTREAM_TYPE:
        case MF_E_BYTESTREAM_NOT_SEEKABLE:
        case MF_E_TOPO_CODEC_NOT_FOUND:
        case MF_E_INVALIDMEDIATYPE:
            return PrStatus_NotSupported;
        default:
            return PrStatus_InvalidData;
    }
}

// Reads the area of a video type that displays into `origin` and `extent`, inside the frame that `frameExtent` gives.
void readDisplayArea(IMFMediaType* type, PrUVec2 frameExtent, PrUVec2* origin, PrUVec2* extent) {
    *origin = PrUVec2{};
    *extent = frameExtent;
    MFVideoArea area{};
    if (FAILED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), nullptr)))
        return;
    uint32_t x = uint32_t(area.OffsetX.value);
    uint32_t y = uint32_t(area.OffsetY.value);
    if (area.Area.cx <= 0 || area.Area.cy <= 0 || x + uint32_t(area.Area.cx) > frameExtent.x ||
            y + uint32_t(area.Area.cy) > frameExtent.y) {
        return;
    }
    *origin = PrUVec2{x, y};
    *extent = PrUVec2{uint32_t(area.Area.cx), uint32_t(area.Area.cy)};
}

// Returns the extent of a track of the native video `type` as it displays: its area that displays, stretched to square
// pixels and turned by its rotation.
PrUVec2 displayExtent(IMFMediaType* type) {
    UINT32 width = 0;
    UINT32 height = 0;
    if (FAILED(MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &width, &height)))
        return PrUVec2{};
    PrUVec2 origin{};
    PrUVec2 extent{};
    readDisplayArea(type, PrUVec2{width, height}, &origin, &extent);
    UINT32 numerator = 1;
    UINT32 denominator = 1;
    bool hasRatio = SUCCEEDED(MFGetAttributeRatio(type, MF_MT_PIXEL_ASPECT_RATIO, &numerator, &denominator));
    if (hasRatio && numerator != 0 && denominator != 0)
        extent.x = uint32_t((uint64_t(extent.x) * numerator + denominator / 2) / denominator);
    UINT32 rotation = MFGetAttributeUINT32(type, MF_MT_VIDEO_ROTATION, MFVideoRotationFormat_0);
    if (rotation == MFVideoRotationFormat_90 || rotation == MFVideoRotationFormat_270)
        return PrUVec2{extent.y, extent.x};
    return extent;
}

// Asks the reader for the video stream as `subtype`.
HRESULT setVideoType(IMFSourceReader* reader, DWORD stream, const GUID& subtype) {
    IMFMediaType* type = nullptr;
    HRESULT result = MFCreateMediaType(&type);
    if (SUCCEEDED(result))
        result = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(result))
        result = type->SetGUID(MF_MT_SUBTYPE, subtype);
    if (SUCCEEDED(result))
        result = reader->SetCurrentMediaType(stream, nullptr, type);
    release(type);
    return result;
}

// Returns true if the first of NV12 and P010 that the reader's decoder of the video stream offers is P010. A decoder
// that offers no type until it reads the stream, as VP9's, decodes to NV12.
bool decodesDeep(IMFSourceReader* reader, DWORD stream) {
    IMFSourceReaderEx* extended = nullptr;
    IMFTransform* decoder = nullptr;
    GUID category{};
    bool deep = false;
    if (SUCCEEDED(reader->QueryInterface(IID_PPV_ARGS(&extended))) &&
            SUCCEEDED(extended->GetTransformForStream(stream, 0, &category, &decoder)) &&
            category == MFT_CATEGORY_VIDEO_DECODER) {
        for (DWORD i = 0;; ++i) {
            IMFMediaType* offered = nullptr;
            if (FAILED(decoder->GetOutputAvailableType(0, i, &offered)))
                break;
            GUID subtype{};
            offered->GetGUID(MF_MT_SUBTYPE, &subtype);
            offered->Release();
            if (subtype == MFVideoFormat_NV12 || subtype == MFVideoFormat_P010) {
                deep = subtype == MFVideoFormat_P010;
                break;
            }
        }
    }
    release(decoder);
    release(extended);
    return deep;
}

// Selects only the video stream, and asks the reader for it as what its decoder decodes to of NV12 and P010.
HRESULT selectVideo(IMFSourceReader* reader, DWORD stream) {
    HRESULT result = reader->SetStreamSelection(DWORD(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    if (SUCCEEDED(result))
        result = reader->SetStreamSelection(stream, TRUE);
    if (SUCCEEDED(result)) {
        result = setVideoType(reader, stream, MFVideoFormat_NV12);
        if (FAILED(result))
            result = setVideoType(reader, stream, MFVideoFormat_P010);
    }
    if (SUCCEEDED(result) && decodesDeep(reader, stream))
        result = setVideoType(reader, stream, MFVideoFormat_P010);
    return result;
}

// Reads what the pictures of the video stream that the reader now gives are into `out`, of the stream's frame size
// where the type that the reader gives does not say, as a type that it changes to before it reads does not. Returns
// false if the reader does not say.
bool readOutput(IMFSourceReader* reader, DWORD stream, VideoOutput* out) {
    IMFMediaType* current = nullptr;
    IMFMediaType* type = nullptr;
    IMFMediaType* native = nullptr;
    bool copied = SUCCEEDED(reader->GetCurrentMediaType(stream, &current)) && SUCCEEDED(MFCreateMediaType(&type)) &&
        SUCCEEDED(current->CopyAllItems(type));
    UINT64 size = 0;
    if (copied && FAILED(type->GetUINT64(MF_MT_FRAME_SIZE, &size)) &&
            SUCCEEDED(reader->GetNativeMediaType(stream, DWORD(MF_SOURCE_READER_CURRENT_TYPE_INDEX), &native)) &&
            SUCCEEDED(native->GetUINT64(MF_MT_FRAME_SIZE, &size)))
        type->SetUINT64(MF_MT_FRAME_SIZE, size);
    bool known = copied && outputOf(type, PrUVec2{UINT32_MAX, UINT32_MAX}, nullptr, out);
    release(native);
    release(type);
    release(current);
    return known;
}

// Releases the frames, and empties the list.
void releaseFrames(RawArray<WindowsFrame>* frames) {
    for (uint32_t i = 0; i < frames->count; ++i)
        prTextureSourceRelease(frames->data[i].picture);
    frames->clear();
}

// Moves the reader to the key frame at or before `seconds`. Returns false if the reader cannot move.
bool seekReader(IMFSourceReader* reader, double seconds) {
    PROPVARIANT position{};
    position.vt = VT_I8;
    position.hVal.QuadPart = LONGLONG(seconds * kTicksPerSecond);
    return SUCCEEDED(reader->SetCurrentPosition(GUID_NULL, position));
}

// Decodes frames while fewer than kFramesAhead wait past the time last asked for, and restarts at each seek, until the
// decoder stops. A seek lands on a key frame, so the frames before the time that it asked for are decoded and dropped.
void decodeFrames(WindowsDecoder* d) {
    prMutexLock(&d->mutex);
    while (!d->stopping) {
        if (!prF64IsNan(d->seekTo)) {
            double at = d->seekTo;
            d->seekTo = kPrF64Nan;
            releaseFrames(&d->frames);
            d->start = at;
            d->through = -kPrF64Infinity;
            d->dropped = false;
            d->ended = false;
            prMutexUnlock(&d->mutex);
            bool moved = seekReader(d->reader, at);
            prMutexLock(&d->mutex);
            if (!moved)
                d->ended = true;
            continue;
        }
        uint32_t ahead = 0;
        for (uint32_t i = 0; i < d->frames.count; ++i)
            ahead += d->frames.data[i].time > d->wanted ? 1 : 0;
        if (d->ended || ahead >= kFramesAhead) {
            prConditionWait(&d->wake, &d->mutex);
            continue;
        }
        prMutexUnlock(&d->mutex);
        DWORD flags = 0;
        LONGLONG ticks = 0;
        IMFSample* sample = nullptr;
        HRESULT result = d->reader->ReadSample(d->videoStream, 0, nullptr, &flags, &ticks, &sample);
        bool finished = FAILED(result) || (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0;
        if (SUCCEEDED(result) && (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0)
            finished = !readOutput(d->reader, d->videoStream, &d->output);
        WindowsFrame frame{};
        if (sample != nullptr && !finished)
            frame.picture = samplePicture(d->pictures, d->output, sample);
        bool copied = frame.picture != nullptr;
        if (sample != nullptr)
            sample->Release();
        prMutexLock(&d->mutex);
        if (!prF64IsNan(d->seekTo)) {
            prTextureSourceRelease(frame.picture);
            continue;
        }
        if (finished) {
            d->ended = true;
        } else if (copied) {
            frame.time = double(ticks) / kTicksPerSecond;
            frame.serial = ++d->serials;
            d->frames.push(frame);
            d->through = frame.time;
            // Only the last frame at or before the time last asked for can show until the time moves. Dropping the
            // others bounds what a long run from a key frame to a seek's time holds.
            while (d->frames.count >= 2 && d->frames.data[1].time <= d->wanted) {
                prTextureSourceRelease(d->frames.data[0].picture);
                d->frames.erase(0, 1);
                d->dropped = true;
            }
        }
        // A user that waits for a frame asks again once one is decoded, or once none will be.
        if (d->waiting && (finished || copied)) {
            d->waiting = false;
            prMutexUnlock(&d->mutex);
            prNotifierNotify(d->notifier);
            prMutexLock(&d->mutex);
        }
    }
    prMutexUnlock(&d->mutex);
}

// Decodes the audio into the queue, and starts over at each seek, until the decoder stops.
void decodeAudio(WindowsDecoder* d) {
    PrMediaAudioQueue* queue = d->queue;
    while (!prMediaAudioQueueIsStopping(queue)) {
        PrMediaAudioSeek request = prMediaAudioQueueRequest(queue);
        uint32_t seek = request.id;
        double seconds = request.seconds;
        bool moved = seekReader(d->audioReader, seconds);
        bool begun = false;
        while (moved && !prMediaAudioQueueIsInterrupted(queue, seek)) {
            DWORD flags = 0;
            LONGLONG ticks = 0;
            IMFSample* sample = nullptr;
            HRESULT result = d->audioReader->ReadSample(d->audioStream, 0, nullptr, &flags, &ticks, &sample);
            bool finished = FAILED(result) || (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0;
            IMFMediaBuffer* buffer = nullptr;
            if (!finished && sample != nullptr && FAILED(sample->ConvertToContiguousBuffer(&buffer)))
                buffer = nullptr;
            bool written = true;
            if (buffer != nullptr) {
                BYTE* data = nullptr;
                DWORD length = 0;
                if (SUCCEEDED(buffer->Lock(&data, nullptr, &length))) {
                    uint32_t frames = length / DWORD(prMediaAudioQueueChannels(queue) * sizeof(float));
                    double time = double(ticks) / kTicksPerSecond;
                    // A seek lands on a packet's boundary, so the frames before the time asked for are dropped.
                    uint32_t skip = 0;
                    if (time < seconds) {
                        double extra = (seconds - time) * prMediaAudioQueueSampleRate(queue);
                        skip = extra >= frames ? frames : uint32_t(extra);
                    }
                    if (skip != frames) {
                        if (!begun)
                            prMediaAudioQueueBegin(queue, seek,
                                time + double(skip) / prMediaAudioQueueSampleRate(queue));
                        begun = true;
                        written = prMediaAudioQueueWrite(queue, seek,
                            reinterpret_cast<const float*>(data) + size_t(skip) * prMediaAudioQueueChannels(queue),
                            frames - skip);
                    }
                    buffer->Unlock();
                }
                buffer->Release();
            }
            if (sample != nullptr)
                sample->Release();
            if (finished || !written)
                break;
        }
        if (!begun)
            prMediaAudioQueueBegin(queue, seek, seconds);
        prMediaAudioQueueFinish(queue, seek);
    }
}

// Returns true if the system has a decoder of what a part of a codecs parameter names.
bool hasDecoder(PrStringView codec) {
    for (const CodecProbe& probe : kCodecProbes) {
        if (!prAsciiStartsWithFold(codec, probe.prefix))
            continue;
        MFT_REGISTER_TYPE_INFO input{*probe.major, *probe.subtype};
        GUID category = *probe.major == MFMediaType_Video ? MFT_CATEGORY_VIDEO_DECODER : MFT_CATEGORY_AUDIO_DECODER;
        IMFActivate** found = nullptr;
        UINT32 count = 0;
        if (FAILED(MFTEnumEx(category, MFT_ENUM_FLAG_ALL, &input, nullptr, &found, &count)))
            return false;
        for (UINT32 i = 0; i < count; ++i)
            found[i]->Release();
        CoTaskMemFree(found);
        return count != 0;
    }
    return false;
}

PrMediaSupport supportsType(PrMediaCodec*, PrStringView type) {
    PrStringView essence = prMimeTypeEssenceFromString(type);
    bool known = false;
    for (PrStringView container : kContainerTypes)
        known |= prAsciiEqualsFold(essence, container);
    if (!known)
        return PrMediaSupport_No;
    PrMimeType* parsed = nullptr;
    PrStringView codecs{nullptr, 0};
    if (!prMimeTypeCreate(type, &parsed) || !prMimeTypeParameter(parsed, "codecs", &codecs)) {
        prMimeTypeDestroy(parsed);
        return PrMediaSupport_Maybe;
    }
    // A type that names its codecs, which the system decodes, is probably playable.
    PrMediaSupport support = PrMediaSupport_Probably;
    size_t from = 0;
    while (from <= codecs.size && support != PrMediaSupport_No) {
        size_t end = from;
        while (end < codecs.size && codecs.data[end] != ',')
            ++end;
        size_t begin = from;
        while (begin < end && prAsciiIsHttpSpace(codecs.data[begin]))
            ++begin;
        if (!hasDecoder(PrStringView{codecs.data + begin, end - begin}))
            support = PrMediaSupport_No;
        from = end + 1;
    }
    prMimeTypeDestroy(parsed);
    return support;
}

// Creates a reader of the resource in `bytes`, which the reader's stream copies, and which is of the MIME type
// `container`. The reader decodes video on `video` where it is not null.
HRESULT readerCreate(PrByteView bytes, const wchar_t* container, WindowsVideoDevice* PR_NULLABLE video,
        IMFSourceReader** out) {
    IStream* memory = SHCreateMemStream(bytes.data, UINT(bytes.size));
    if (memory == nullptr)
        return E_OUTOFMEMORY;
    IMFByteStream* stream = nullptr;
    IMFAttributes* streamAttributes = nullptr;
    IMFAttributes* attributes = nullptr;
    HRESULT result = MFCreateMFByteStreamOnStream(memory, &stream);
    if (SUCCEEDED(result))
        result = stream->QueryInterface(IID_PPV_ARGS(&streamAttributes));
    if (SUCCEEDED(result))
        result = streamAttributes->SetString(MF_BYTESTREAM_CONTENT_TYPE, container);
    if (SUCCEEDED(result))
        result = MFCreateAttributes(&attributes, 1);
    // A reader that decodes into memory converts what its decoder gives to NV12, which one on a GPU need not.
    if (SUCCEEDED(result) && video == nullptr)
        result = attributes->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    if (SUCCEEDED(result) && video != nullptr)
        result = attributes->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, video->manager);
    if (SUCCEEDED(result))
        result = MFCreateSourceReaderFromByteStream(stream, attributes, out);
    if (attributes != nullptr)
        attributes->Release();
    if (streamAttributes != nullptr)
        streamAttributes->Release();
    if (stream != nullptr)
        stream->Release();
    memory->Release();
    return result;
}

// Writes what the reader's streams hold to `info`, and the first video and audio streams to `videoStream` and
// `audioStream`.
void readStreams(IMFSourceReader* reader, PrMediaInfo* info, DWORD* videoStream, DWORD* audioStream) {
    for (DWORD stream = 0;; ++stream) {
        IMFMediaType* type = nullptr;
        if (FAILED(reader->GetNativeMediaType(stream, 0, &type)))
            return;
        GUID major{};
        if (SUCCEEDED(type->GetGUID(MF_MT_MAJOR_TYPE, &major))) {
            if (major == MFMediaType_Audio && !info->hasAudio) {
                info->hasAudio = true;
                *audioStream = stream;
            }
            if (major == MFMediaType_Video && !info->hasVideo) {
                info->hasVideo = true;
                info->videoExtent = displayExtent(type);
                *videoStream = stream;
            }
        }
        type->Release();
    }
}

// Selects only the audio stream, and asks the reader for it as interleaved floats at `sampleRate` and `channels`.
HRESULT selectAudio(IMFSourceReader* reader, DWORD stream, uint32_t sampleRate, uint32_t channels) {
    HRESULT result = reader->SetStreamSelection(DWORD(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    if (SUCCEEDED(result))
        result = reader->SetStreamSelection(stream, TRUE);
    IMFMediaType* type = nullptr;
    if (SUCCEEDED(result))
        result = MFCreateMediaType(&type);
    if (SUCCEEDED(result))
        result = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    if (SUCCEEDED(result))
        result = type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
    if (SUCCEEDED(result))
        result = type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, sampleRate);
    if (SUCCEEDED(result))
        result = type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, channels);
    if (SUCCEEDED(result))
        result = type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 32);
    if (SUCCEEDED(result))
        result = type->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, UINT32(channels * sizeof(float)));
    if (SUCCEEDED(result))
        result = type->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, UINT32(sampleRate * channels * sizeof(float)));
    if (SUCCEEDED(result))
        result = reader->SetCurrentMediaType(stream, nullptr, type);
    if (type != nullptr)
        type->Release();
    return result;
}

void decoderDestroy(PrMediaDecoder* decoder) {
    WindowsDecoder* d = static_cast<WindowsDecoder*>(decoder);
    if (d->audioStarted) {
        prMediaAudioQueueStop(d->queue);
        prThreadJoin(&d->audioThread);
        prMediaAudioQueueDestroy(d->queue);
    }
    if (d->audioReader != nullptr)
        d->audioReader->Release();
    if (d->hasVideo) {
        prMutexLock(&d->mutex);
        d->stopping = true;
        prConditionSignal(&d->wake);
        prMutexUnlock(&d->mutex);
        prThreadJoin(&d->thread);
    }
    prNotifierRelease(d->notifier);
    releaseFrames(&d->frames);
    d->frames.reset();
    prConditionReset(&d->wake);
    prMutexReset(&d->mutex);
    d->reader->Release();
    if (d->pictures.video != nullptr)
        videoDeviceRelease(d->pictures.video);
    prMemoryFree(d);
}

bool decoderFrame(PrMediaDecoder* decoder, double seconds, PrMediaFrame* out) {
    WindowsDecoder* d = static_cast<WindowsDecoder*>(decoder);
    prMutexLock(&d->mutex);
    d->wanted = seconds;
    // A time before what decoding kept, or far past what it reached, restarts decoding there.
    bool before = seconds < d->start || (d->dropped && d->frames.count != 0 && seconds < d->frames.data[0].time);
    bool past = !d->ended && seconds > d->through + kSeekAhead && seconds > d->start + kSeekAhead;
    if (prF64IsNan(d->seekTo) && (before || past))
        d->seekTo = seconds;
    // The frame that shows is the last that starts at or before the time. Before the first frame, the first shows.
    uint32_t at = UINT32_MAX;
    if (prF64IsNan(d->seekTo)) {
        for (uint32_t i = 0; i < d->frames.count && d->frames.data[i].time <= seconds; ++i)
            at = i;
        if (at == UINT32_MAX && d->frames.count != 0 && !d->dropped)
            at = 0;
    }
    WindowsFrame frame{};
    bool current = false;
    double end = kPrF64Nan;
    if (at != UINT32_MAX) {
        // The frame shows at the time if the frame after it is decoded, or none follows, or it is the first frame and
        // shows before its own time. The frame after it ends it.
        current = at + 1 < d->frames.count || d->ended || d->frames.data[at].time > seconds;
        if (at + 1 < d->frames.count)
            end = d->frames.data[at + 1].time;
        else if (d->ended)
            end = kPrF64Infinity;
        for (uint32_t i = 0; i < at; ++i)
            prTextureSourceRelease(d->frames.data[i].picture);
        d->frames.erase(0, at);
        d->dropped |= at != 0;
        frame = d->frames.data[0];
        prTextureSourceRetain(frame.picture);
    }
    // Without a frame, none will come once decoding has ended with nothing kept.
    bool done = frame.picture == nullptr && prF64IsNan(d->seekTo) && d->ended && d->frames.count == 0;
    d->waiting = !done && (!current || prF64IsNan(end));
    prConditionSignal(&d->wake);
    prMutexUnlock(&d->mutex);
    if (frame.picture == nullptr) {
        out->current = done;
        return false;
    }
    *out = PrMediaFrame{
        .picture = frame.picture,
        .time = frame.time,
        .serial = frame.serial,
        .end = end,
        .current = current,
    };
    return true;
}

bool decoderAudioStart(PrMediaDecoder* decoder, uint32_t sampleRate, uint32_t channels, double seconds) {
    WindowsDecoder* d = static_cast<WindowsDecoder*>(decoder);
    if (d->audioReader == nullptr || FAILED(selectAudio(d->audioReader, d->audioStream, sampleRate, channels)))
        return false;
    d->queue = prMediaAudioQueueCreate(sampleRate, channels, seconds);
    d->audioStarted = true;
    prThreadStart(&d->audioThread, [](void* context) { decodeAudio(static_cast<WindowsDecoder*>(context)); }, d);
    return true;
}

void decoderAudioSeek(PrMediaDecoder* decoder, double seconds) {
    prMediaAudioQueueSeek(static_cast<WindowsDecoder*>(decoder)->queue, seconds);
}

PrMediaAudioChunk decoderAudioRead(PrMediaDecoder* decoder, float* samples, uint32_t frames) {
    return prMediaAudioQueueRead(static_cast<WindowsDecoder*>(decoder)->queue, samples, frames);
}

void decoderAudioWait(PrMediaDecoder* decoder, uint32_t frames) {
    prMediaAudioQueueWait(static_cast<WindowsDecoder*>(decoder)->queue, frames);
}

// Opens a reader of the resource in `bytes` of the MIME type `container`, which decodes video on `video` where it is
// not null, and writes what it holds to `info`, and what its video's pictures are to `output`. Selects its first video
// stream, whose index it writes to `videoStream`, and writes its first audio stream's to `audioStream`.
PrStatus readerOpen(PrByteView bytes, const wchar_t* container, WindowsVideoDevice* PR_NULLABLE video, PrMediaInfo* info,
        IMFSourceReader* PR_NULLABLE* PR_NONNULL out, VideoOutput* output, DWORD* videoStream, DWORD* audioStream) {
    *out = nullptr;
    IMFSourceReader* reader = nullptr;
    HRESULT result = readerCreate(bytes, container, video, &reader);
    if (FAILED(result))
        return statusFromResult(result);
    readStreams(reader, info, videoStream, audioStream);
    PrStatus status = info->hasVideo || info->hasAudio ? PrStatus_Ok : PrStatus_InvalidData;
    if (status == PrStatus_Ok && info->hasVideo) {
        result = selectVideo(reader, *videoStream);
        if (FAILED(result))
            status = statusFromResult(result);
        else if (!readOutput(reader, *videoStream, output))
            status = PrStatus_InvalidData;
    }
    if (status != PrStatus_Ok) {
        reader->Release();
        return status;
    }
    *out = reader;
    return PrStatus_Ok;
}

// Returns true if the reader reads and decodes the first frame of the video stream.
bool readsFrame(IMFSourceReader* reader, DWORD stream) {
    DWORD flags = 0;
    LONGLONG ticks = 0;
    IMFSample* sample = nullptr;
    HRESULT result = reader->ReadSample(stream, 0, nullptr, &flags, &ticks, &sample);
    release(sample);
    return SUCCEEDED(result) && (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) == 0;
}

// Media Foundation's source reader decodes the video on the adapter of the device that reads the frames, into the
// pictures that the system's decoders of a track's frames give.
PrStatus decoderCreate(PrMediaCodec*, const PrBlob* blob, PrMediaDecodeFlags decodes, PrGpuDevice* PR_NULLABLE device,
        PrMediaDecoder* PR_NULLABLE* PR_NONNULL out, PrMediaInfo* info) {
    // The source reader reads a stream of its own, which holds a copy of the bytes.
    PrByteView bytes = prBlobBytes(blob);
    const wchar_t* container = containerType(bytes);
    if (container == nullptr || bytes.size > UINT32_MAX)
        return PrStatus_NotSupported;
    VideoPictures pictures{.device = device};
    if ((decodes & PrMediaDecodeFlag_Frames) != 0)
        pictures.video = videoDeviceCreate(device != nullptr ? prGpuDeviceInfo(device).adapterLuid : 0);
    IMFSourceReader* reader = nullptr;
    VideoOutput output{};
    DWORD videoStream = 0;
    DWORD audioStream = 0;
    PrStatus status = readerOpen(bytes, container, pictures.video, info, &reader, &output, &videoStream, &audioStream);
    // The first frame says whether the GPU's decoder decodes the video, which it does not where the video is too small
    // for it, and the reader then decodes into memory. It also tells a decoder that offers no type until it reads the
    // stream, as VP9's, what it decodes to. Decoding starts again from the start.
    if (status == PrStatus_Ok && pictures.video != nullptr && info->hasVideo) {
        bool read = readsFrame(reader, videoStream);
        if (!read) {
            reader->Release();
            videoDeviceRelease(pictures.video);
            pictures.video = nullptr;
            *info = PrMediaInfo{};
            status = readerOpen(bytes, container, nullptr, info, &reader, &output, &videoStream, &audioStream);
            read = status == PrStatus_Ok && readsFrame(reader, videoStream);
        }
        // A change of the type starts from the start.
        if (read && output.format != PrGpuFormat_Gbr10Biplanar420 && decodesDeep(reader, videoStream)) {
            read = seekReader(reader, 0) && SUCCEEDED(setVideoType(reader, videoStream, MFVideoFormat_P010));
            if (!read)
                status = PrStatus_InvalidData;
        }
        if (read && status == PrStatus_Ok && !readOutput(reader, videoStream, &output))
            status = PrStatus_InvalidData;
        if (status != PrStatus_Ok)
            release(reader);
    }
    if (status != PrStatus_Ok) {
        if (pictures.video != nullptr)
            videoDeviceRelease(pictures.video);
        return status;
    }
    info->duration = kPrF64Nan;
    PROPVARIANT duration{};
    if (SUCCEEDED(reader->GetPresentationAttribute(DWORD(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &duration))) {
        if (duration.vt == VT_UI8)
            info->duration = double(duration.uhVal.QuadPart) / kTicksPerSecond;
        PropVariantClear(&duration);
    }
    WindowsDecoder* d = allocZeroed<WindowsDecoder>();
    // A decoder that decodes no frames starts no thread to decode them, and one that decodes no audio opens no reader
    // of it.
    bool frames = info->hasVideo && (decodes & PrMediaDecodeFlag_Frames) != 0;
    bool audio = info->hasAudio && (decodes & PrMediaDecodeFlag_Audio) != 0;
    d->destroyFn = decoderDestroy;
    if (frames) {
        d->frameFn = decoderFrame;
        info->videoDecoder = "Media Foundation";
    }
    if (audio) {
        d->audioStartFn = decoderAudioStart;
        d->audioSeekFn = decoderAudioSeek;
        d->audioReadFn = decoderAudioRead;
        d->audioWaitFn = decoderAudioWait;
    }
    if (audio && FAILED(readerCreate(bytes, container, nullptr, &d->audioReader)))
        d->audioReader = nullptr;
    d->audioStream = audioStream;
    d->reader = reader;
    d->videoStream = videoStream;
    d->hasVideo = frames;
    d->pictures = pictures;
    d->output = output;
    d->seekTo = kPrF64Nan;
    d->through = -kPrF64Infinity;
    d->ended = !frames;
    d->notifier = prNotifierCreate();
    prMutexInit(&d->mutex);
    prConditionInit(&d->wake);
    if (frames) {
        d->seekTo = 0;
        prThreadStart(&d->thread, [](void* context) { decodeFrames(static_cast<WindowsDecoder*>(context)); }, d);
    }
    *out = d;
    return PrStatus_Ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Sample decoders

// A decoder of a track's audio frames: the system's decoder of its codec, and the resampler that converts what it
// decodes to interleaved floats at the rate and the channels asked for.
struct WindowsSampleAudio : PrMediaSampleDecoder {
    IMFTransform* decoder;
    IMFTransform* resampler;
    uint32_t channels;              // asked for
    RawArray<float> output;         // the samples of the frame that decodes
};

// The speakers of a channel mask (WAVEFORMATEXTENSIBLE's dwChannelMask).
constexpr UINT32 kFrontLeft = 0x1;
constexpr UINT32 kFrontRight = 0x2;
constexpr UINT32 kFrontCenter = 0x4;
constexpr UINT32 kLowFrequency = 0x8;
constexpr UINT32 kBackLeft = 0x10;
constexpr UINT32 kBackRight = 0x20;

// Returns the speakers of `channels` channels, as Media Foundation's channel masks place them, or zero for a count that
// has no usual layout.
UINT32 channelMask(uint32_t channels) {
    switch (channels) {
        case 1: return kFrontCenter;
        case 2: return kFrontLeft | kFrontRight;
        case 4: return kFrontLeft | kFrontRight | kBackLeft | kBackRight;
        case 6: return kFrontLeft | kFrontRight | kFrontCenter | kLowFrequency | kBackLeft | kBackRight;
        default: return 0;
    }
}

// Makes the media type of the coded audio of `track`, as the system's decoder of its codec takes it: AAC with its
// AudioSpecificConfig after the fields of HEAACWAVEINFO that follow WAVEFORMATEX, or MP3. Returns null for any other
// codec.
IMFMediaType* PR_NULLABLE codedAudioType(const PrMediaTrackInfo* track) {
    bool aac = prAsciiStartsWithFold(track->codec, "mp4a.40");
    bool mp3 = prAsciiStartsWithFold(track->codec, "mp4a.6b") || prAsciiStartsWithFold(track->codec, "mp4a.69") ||
        prAsciiStartsWithFold(track->codec, "mp3");
    if ((!aac && !mp3) || track->sampleRate == 0 || track->channels == 0 || (aac && track->config.size == 0))
        return nullptr;
    IMFMediaType* type = nullptr;
    if (FAILED(MFCreateMediaType(&type)))
        return nullptr;
    type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    type->SetGUID(MF_MT_SUBTYPE, aac ? MFAudioFormat_AAC : MFAudioFormat_MP3);
    type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, track->sampleRate);
    type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, track->channels);
    if (aac) {
        // The frames are raw AAC (payload type 0), each a sample of the track.
        type->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
        RawArray<uint8_t> info;
        const uint8_t fields[12] = {0, 0, 0xfe, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        info.append(fields, 12);
        info.append(track->config.data, uint32_t(track->config.size));
        type->SetBlob(MF_MT_USER_DATA, info.data, info.count);
        info.reset();
    }
    return type;
}

// Makes the media type of interleaved floats at `sampleRate` and `channels`.
IMFMediaType* PR_NULLABLE floatAudioType(uint32_t sampleRate, uint32_t channels) {
    IMFMediaType* type = nullptr;
    if (FAILED(MFCreateMediaType(&type)))
        return nullptr;
    type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
    type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, sampleRate);
    type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, channels);
    type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 32);
    type->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, channels * 4);
    type->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, sampleRate * channels * 4);
    type->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    UINT32 mask = channelMask(channels);
    if (mask != 0)
        type->SetUINT32(MF_MT_AUDIO_CHANNEL_MASK, mask);
    return type;
}

// Sets the decoder's output to the first type it offers in floats, or else the first it offers.
bool chooseDecodedType(IMFTransform* decoder) {
    IMFMediaType* chosen = nullptr;
    for (DWORD i = 0;; ++i) {
        IMFMediaType* offered = nullptr;
        if (FAILED(decoder->GetOutputAvailableType(0, i, &offered)))
            break;
        GUID subtype{};
        offered->GetGUID(MF_MT_SUBTYPE, &subtype);
        if (chosen == nullptr || subtype == MFAudioFormat_Float) {
            release(chosen);
            chosen = offered;
            if (subtype == MFAudioFormat_Float)
                break;
        } else {
            offered->Release();
        }
    }
    bool set = chosen != nullptr && SUCCEEDED(decoder->SetOutputType(0, chosen, 0));
    release(chosen);
    return set;
}

// Sets the resampler's input to what the decoder gives, and its output to floats at the rate and channels asked for.
bool connectResampler(WindowsSampleAudio& d, uint32_t sampleRate) {
    IMFMediaType* decoded = nullptr;
    if (FAILED(d.decoder->GetOutputCurrentType(0, &decoded)))
        return false;
    IMFMediaType* wanted = floatAudioType(sampleRate, d.channels);
    bool set = wanted != nullptr && SUCCEEDED(d.resampler->SetInputType(0, decoded, 0)) &&
        SUCCEEDED(d.resampler->SetOutputType(0, wanted, 0));
    release(decoded);
    release(wanted);
    return set;
}

// Takes each sample that `transform` gives for what it was given, until it needs more input, and passes each to `take`.
// A change of the output's format sets it again with `renegotiate`. Returns false if the transform fails.
template <typename Take, typename Renegotiate>
bool drain(IMFTransform* transform, Take take, Renegotiate renegotiate) {
    MFT_OUTPUT_STREAM_INFO info{};
    if (FAILED(transform->GetOutputStreamInfo(0, &info)))
        return false;
    bool provides = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    for (;;) {
        IMFSample* own = nullptr;
        if (!provides) {
            IMFMediaBuffer* buffer = nullptr;
            DWORD size = info.cbSize != 0 ? info.cbSize : 1u << 16;
            if (FAILED(MFCreateSample(&own)) || FAILED(MFCreateMemoryBuffer(size, &buffer))) {
                release(own);
                return false;
            }
            own->AddBuffer(buffer);
            buffer->Release();
        }
        MFT_OUTPUT_DATA_BUFFER out{};
        out.pSample = own;
        DWORD status = 0;
        HRESULT result = transform->ProcessOutput(0, 1, &out, &status);
        release(out.pEvents);
        if (result == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            release(out.pSample);
            return true;
        }
        if (result == MF_E_TRANSFORM_STREAM_CHANGE) {
            release(out.pSample);
            if (!renegotiate())
                return false;
            continue;
        }
        if (FAILED(result)) {
            release(out.pSample);
            return false;
        }
        bool taken = take(out.pSample);
        release(out.pSample);
        if (!taken)
            return false;
    }
}

// Appends the floats of a sample of the resampler's output to the decoder's output.
bool takeFloats(WindowsSampleAudio& d, IMFSample* sample) {
    IMFMediaBuffer* buffer = nullptr;
    if (FAILED(sample->ConvertToContiguousBuffer(&buffer)))
        return false;
    BYTE* bytes = nullptr;
    DWORD length = 0;
    if (SUCCEEDED(buffer->Lock(&bytes, nullptr, &length))) {
        d.output.append(reinterpret_cast<const float*>(bytes), uint32_t(length / sizeof(float)));
        buffer->Unlock();
    }
    buffer->Release();
    return true;
}

void audioSampleDestroy(PrMediaSampleDecoder* decoder) {
    WindowsSampleAudio* d = static_cast<WindowsSampleAudio*>(decoder);
    release(d->decoder);
    release(d->resampler);
    d->output.reset();
    prMemoryFree(d);
}

// Decodes a frame, resamples what it decodes, and gives the samples to the sink at the frame's presentation time.
PrStatus audioSampleDecode(PrMediaSampleDecoder* decoder, const PrMediaBufferedFrame* frame, const PrMediaSampleSink* sink) {
    WindowsSampleAudio& d = *static_cast<WindowsSampleAudio*>(decoder);
    IMFSample* input = nullptr;
    IMFMediaBuffer* buffer = nullptr;
    if (FAILED(MFCreateSample(&input)) || FAILED(MFCreateMemoryBuffer(DWORD(frame->bytes.size), &buffer))) {
        release(input);
        return PrStatus_Limit;
    }
    BYTE* bytes = nullptr;
    if (SUCCEEDED(buffer->Lock(&bytes, nullptr, nullptr))) {
        prMemCopy(bytes, frame->bytes.data, frame->bytes.size);
        buffer->Unlock();
        buffer->SetCurrentLength(DWORD(frame->bytes.size));
    }
    input->AddBuffer(buffer);
    buffer->Release();
    input->SetSampleTime(LONGLONG(frame->presentation * kTicksPerSecond));
    input->SetSampleDuration(LONGLONG(frame->duration * kTicksPerSecond));
    d.output.clear();
    uint32_t sampleRate = 0;
    IMFMediaType* resampled = nullptr;
    if (SUCCEEDED(d.resampler->GetOutputCurrentType(0, &resampled))) {
        UINT32 rate = 0;
        resampled->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
        sampleRate = rate;
        resampled->Release();
    }
    auto renegotiateDecoder = [&] { return chooseDecodedType(d.decoder) && connectResampler(d, sampleRate); };
    auto renegotiateResampler = [&] { return connectResampler(d, sampleRate); };
    auto takeResampled = [&](IMFSample* sample) { return takeFloats(d, sample); };
    auto takeDecoded = [&](IMFSample* sample) {
        return SUCCEEDED(d.resampler->ProcessInput(0, sample, 0)) &&
            drain(d.resampler, takeResampled, renegotiateResampler);
    };
    bool decoded = SUCCEEDED(d.decoder->ProcessInput(0, input, 0)) && drain(d.decoder, takeDecoded, renegotiateDecoder);
    input->Release();
    uint32_t frames = d.output.count / d.channels;
    if (frames != 0 && sink->samples != nullptr)
        sink->samples(sink->context, d.output.data, frames, frame->presentation);
    return decoded ? PrStatus_Ok : PrStatus_InvalidData;
}

// The frames after a jump on the timeline decode without what the transforms held of the frames before.
void audioSampleFlush(PrMediaSampleDecoder* decoder) {
    WindowsSampleAudio* d = static_cast<WindowsSampleAudio*>(decoder);
    d->decoder->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    d->resampler->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
}

// Creates the decoder of an audio track: the first of the system's decoders of its codec that takes its type, and the
// resampler to the rate and channels asked for.
PrStatus audioDecoderCreate(const PrMediaTrackInfo* track, uint32_t sampleRate, uint32_t channels,
        PrMediaSampleDecoder* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    IMFMediaType* coded = codedAudioType(track);
    if (coded == nullptr || sampleRate == 0 || channels == 0) {
        release(coded);
        return PrStatus_NotSupported;
    }
    GUID subtype{};
    coded->GetGUID(MF_MT_SUBTYPE, &subtype);
    MFT_REGISTER_TYPE_INFO input{MFMediaType_Audio, subtype};
    IMFActivate** found = nullptr;
    UINT32 count = 0;
    WindowsSampleAudio* d = allocZeroed<WindowsSampleAudio>();
    d->channels = channels;
    if (SUCCEEDED(MFTEnumEx(MFT_CATEGORY_AUDIO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT |
            MFT_ENUM_FLAG_SORTANDFILTER, &input, nullptr, &found, &count))) {
        for (UINT32 i = 0; i < count; ++i) {
            if (d->decoder == nullptr && SUCCEEDED(found[i]->ActivateObject(IID_PPV_ARGS(&d->decoder))) &&
                    FAILED(d->decoder->SetInputType(0, coded, 0)))
                release(d->decoder);
            found[i]->Release();
        }
        CoTaskMemFree(found);
    }
    release(coded);
    bool made = d->decoder != nullptr && chooseDecodedType(d->decoder) &&
        SUCCEEDED(CoCreateInstance(CLSID_CResamplerMediaObject, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&d->resampler))) && connectResampler(*d, sampleRate);
    if (made) {
        d->decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        d->decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        d->resampler->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        d->resampler->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    }
    if (!made) {
        audioSampleDestroy(d);
        return PrStatus_NotSupported;
    }
    d->name = "Media Foundation";
    d->destroyFn = audioSampleDestroy;
    d->decodeFn = audioSampleDecode;
    d->flushFn = audioSampleFlush;
    *out = d;
    return PrStatus_Ok;
}

// The video codecs that the system's decoders take, by the sample entry that names them.
struct VideoCodec {
    const char* entry;
    const GUID* subtype;
};

constexpr VideoCodec kVideoCodecs[] = {
    {"avc1", &MFVideoFormat_H264},
    {"avc3", &MFVideoFormat_H264},
    {"hvc1", &MFVideoFormat_HEVC},
    {"hev1", &MFVideoFormat_HEVC},
    {"av01", &MFVideoFormat_AV1},
    {"vp09", &MFVideoFormat_VP90},
};

struct WindowsSampleVideo : PrMediaSampleDecoder {
    IMFTransform* decoder;
    VideoPictures pictures;

    // How the frames' bytes reach the decoder: H.264's and H.265's NAL units after start codes rather than lengths, and
    // each random access point after the parameter sets of the configuration record, or AV1's after its configuration
    // OBUs.
    uint32_t lengthSize;                    // of the length before each NAL unit, or zero for bytes as they are
    RawArray<uint8_t> prefix;               // what each random access point follows
    RawArray<uint8_t> input;

    PrUVec2 extent;                         // of the track's pictures, which the decoder's may be larger than
    PrColorYcbcr ycbcr;                     // of the bitstream's sequence, where it says
    bool ycbcrKnown;
};

// Appends a NAL unit after a start code.
void appendNal(RawArray<uint8_t>& out, PrByteView nal) {
    const uint8_t code[4] = {0, 0, 0, 1};
    out.append(code, 4);
    out.append(nal.data, uint32_t(nal.size));
}

// Sets the input of `d` from its track: how its frames are framed, what precedes each random access point, and the
// Y'CbCr that the sequence says. Returns false for a malformed configuration record.
bool describeInput(WindowsSampleVideo& d, const PrMediaTrackInfo* track, const GUID& subtype) {
    if (subtype == MFVideoFormat_H264) {
        PrMediaH264Config config{};
        PrByteView sets[32];
        if (!prMediaH264ConfigParse(track->config, &config))
            return false;
        uint32_t count = prMediaH264ConfigParameterSets(track->config, sets, 32);
        for (uint32_t i = 0; i < count; ++i)
            appendNal(d.prefix, sets[i]);
        PrGpuH264Sps sps{};
        if (count != 0 && prMediaH264SpsParse(sets[0], &sps) == PrStatus_Ok) {
            d.ycbcr = prMediaH264Ycbcr(&sps);
            d.ycbcrKnown = true;
        }
        d.lengthSize = config.lengthSize;
    } else if (subtype == MFVideoFormat_HEVC) {
        PrMediaH265Config config{};
        PrByteView units[32];
        if (!prMediaH265ConfigParse(track->config, &config))
            return false;
        uint32_t count = prMediaH265ConfigNalUnits(track->config, units, 32);
        for (uint32_t i = 0; i < count; ++i) {
            appendNal(d.prefix, units[i]);
            PrGpuH265Sps sps{};
            if (!d.ycbcrKnown && prMediaH265NalType(units[i]) == PrMediaH265Nal_Sps &&
                    prMediaH265SpsParse(units[i], &sps) == PrStatus_Ok) {
                d.ycbcr = prMediaH265Ycbcr(&sps);
                d.ycbcrKnown = true;
            }
        }
        d.lengthSize = config.lengthSize;
    } else if (subtype == MFVideoFormat_AV1 && track->config.size > 4) {
        // An AV1CodecConfigurationRecord's OBUs follow its first four bytes.
        d.prefix.append(track->config.data + 4, uint32_t(track->config.size - 4));
    }
    return true;
}

// Sets the decoder's output to the first type that it offers of NV12 or P010, the format of its own pictures first. A
// decoder that offers no type until it reads the stream, as VP9's, changes its stream once it does, and is set then.
bool chooseVideoType(IMFTransform* decoder) {
    for (DWORD i = 0;; ++i) {
        IMFMediaType* offered = nullptr;
        HRESULT result = decoder->GetOutputAvailableType(0, i, &offered);
        if (FAILED(result))
            return i == 0 && result == MF_E_TRANSFORM_TYPE_NOT_SET;
        GUID subtype{};
        offered->GetGUID(MF_MT_SUBTYPE, &subtype);
        bool set = (subtype == MFVideoFormat_NV12 || subtype == MFVideoFormat_P010) &&
            SUCCEEDED(decoder->SetOutputType(0, offered, 0));
        offered->Release();
        if (set)
            return true;
    }
}

// Returns the status of a decoder whose transform failed: of a frame that does not decode, unless its device was lost.
PrStatus videoFailure(WindowsSampleVideo& d) {
    if (d.pictures.video != nullptr && FAILED(d.pictures.video->device->GetDeviceRemovedReason()))
        return PrStatus_NotSupported;
    return PrStatus_InvalidData;
}

// Gives the pictures that the decoder has decoded to the sink.
bool videoDrain(WindowsSampleVideo& d, const PrMediaSampleSink* sink) {
    auto take = [&](IMFSample* sample) {
        IMFMediaType* type = nullptr;
        if (FAILED(d.decoder->GetOutputCurrentType(0, &type)))
            return false;
        VideoOutput output{};
        bool known = outputOf(type, d.extent, d.ycbcrKnown ? &d.ycbcr : nullptr, &output);
        type->Release();
        const PrTextureSource* picture = known ? samplePicture(d.pictures, output, sample) : nullptr;
        LONGLONG time = 0;
        sample->GetSampleTime(&time);
        if (picture != nullptr && sink->picture != nullptr)
            sink->picture(sink->context, picture, double(time) / kTicksPerSecond);
        else if (picture != nullptr)
            prTextureSourceRelease(picture);
        return true;
    };
    return drain(d.decoder, take, [&] { return chooseVideoType(d.decoder); });
}

PrStatus videoSampleDecode(PrMediaSampleDecoder* decoder, const PrMediaBufferedFrame* frame, const PrMediaSampleSink* sink) {
    WindowsSampleVideo& d = *static_cast<WindowsSampleVideo*>(decoder);
    d.input.clear();
    if (frame->key)
        d.input.append(d.prefix.data, d.prefix.count);
    if (d.lengthSize != 0) {
        size_t offset = 0;
        PrByteView nal{};
        while (prMediaNalNext(frame->bytes, d.lengthSize, &offset, &nal))
            appendNal(d.input, nal);
    } else {
        d.input.append(frame->bytes.data, uint32_t(frame->bytes.size));
    }
    IMFSample* input = nullptr;
    IMFMediaBuffer* buffer = nullptr;
    if (FAILED(MFCreateSample(&input)) || FAILED(MFCreateMemoryBuffer(DWORD(d.input.count), &buffer))) {
        release(input);
        return PrStatus_Limit;
    }
    BYTE* bytes = nullptr;
    if (SUCCEEDED(buffer->Lock(&bytes, nullptr, nullptr))) {
        prMemCopy(bytes, d.input.data, d.input.count);
        buffer->Unlock();
        buffer->SetCurrentLength(DWORD(d.input.count));
    }
    input->AddBuffer(buffer);
    buffer->Release();
    input->SetSampleTime(LONGLONG(frame->presentation * kTicksPerSecond));
    input->SetSampleDuration(LONGLONG(frame->duration * kTicksPerSecond));
    if (frame->key)
        input->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
    // A decoder that holds pictures that it has not given takes no input until they are taken.
    HRESULT given = d.decoder->ProcessInput(0, input, 0);
    if (given == MF_E_NOTACCEPTING) {
        if (!videoDrain(d, sink)) {
            input->Release();
            return videoFailure(d);
        }
        given = d.decoder->ProcessInput(0, input, 0);
    }
    input->Release();
    if (FAILED(given) || !videoDrain(d, sink))
        return videoFailure(d);
    return PrStatus_Ok;
}

void videoSampleFlush(PrMediaSampleDecoder* decoder) {
    static_cast<WindowsSampleVideo*>(decoder)->decoder->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
}

void videoSampleDrain(PrMediaSampleDecoder* decoder, const PrMediaSampleSink* sink) {
    WindowsSampleVideo& d = *static_cast<WindowsSampleVideo*>(decoder);
    if (SUCCEEDED(d.decoder->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0)))
        videoDrain(d, sink);
}

void videoSampleDestroy(PrMediaSampleDecoder* decoder) {
    WindowsSampleVideo* d = static_cast<WindowsSampleVideo*>(decoder);
    if (d->decoder != nullptr && d->pictures.video != nullptr)
        d->decoder->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
    release(d->decoder);
    if (d->pictures.video != nullptr)
        videoDeviceRelease(d->pictures.video);
    d->prefix.reset();
    d->input.reset();
    prMemoryFree(d);
}

// Makes the media type of a video track's coded frames.
IMFMediaType* PR_NULLABLE codedVideoType(const PrMediaTrackInfo* track, const GUID& subtype) {
    IMFMediaType* type = nullptr;
    if (FAILED(MFCreateMediaType(&type)))
        return nullptr;
    type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    type->SetGUID(MF_MT_SUBTYPE, subtype);
    type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (track->extent.x != 0 && track->extent.y != 0)
        MFSetAttributeSize(type, MF_MT_FRAME_SIZE, track->extent.x, track->extent.y);
    return type;
}

// Returns true if the decoder takes the coded type and gives NV12 or P010, on `video` if it decodes on a GPU.
bool connectVideo(IMFTransform* decoder, IMFMediaType* coded, WindowsVideoDevice* PR_NULLABLE video) {
    if (video != nullptr) {
        IMFAttributes* attributes = nullptr;
        UINT32 aware = FALSE;
        if (SUCCEEDED(decoder->GetAttributes(&attributes))) {
            attributes->GetUINT32(MF_SA_D3D11_AWARE, &aware);
            attributes->Release();
        }
        if (!aware || FAILED(decoder->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,
                reinterpret_cast<ULONG_PTR>(video->manager))))
            return false;
    }
    if (SUCCEEDED(decoder->SetInputType(0, coded, 0)) && chooseVideoType(decoder))
        return true;
    if (video != nullptr)
        decoder->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
    return false;
}

// Creates the decoder of a video track: the first of the system's decoders of its codec that decodes on the reading
// device's adapter, or else the first that decodes into memory.
PrStatus videoDecoderCreate(const PrMediaTrackInfo* track, PrGpuDevice* PR_NULLABLE device,
        PrMediaSampleDecoder* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    const VideoCodec* codec = nullptr;
    for (const VideoCodec& known : kVideoCodecs) {
        PrStringView entry = known.entry;
        if (track->codec.size >= 4 && prAsciiEqualsFold(PrStringView{track->codec.data, 4}, entry))
            codec = &known;
    }
    if (codec == nullptr || track->extent.x == 0 || track->extent.y == 0)
        return PrStatus_NotSupported;
    WindowsSampleVideo* d = allocZeroed<WindowsSampleVideo>();
    d->name = "Media Foundation";
    d->destroyFn = videoSampleDestroy;
    d->decodeFn = videoSampleDecode;
    d->flushFn = videoSampleFlush;
    d->drainFn = videoSampleDrain;
    d->pictures.device = device;
    d->extent = track->extent;
    if (!describeInput(*d, track, *codec->subtype)) {
        videoSampleDestroy(d);
        return PrStatus_InvalidData;
    }
    IMFMediaType* coded = codedVideoType(track, *codec->subtype);
    MFT_REGISTER_TYPE_INFO input{MFMediaType_Video, *codec->subtype};
    IMFActivate** found = nullptr;
    UINT32 count = 0;
    if (coded != nullptr && SUCCEEDED(MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_SYNCMFT |
            MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER, &input, nullptr, &found, &count))) {
        WindowsVideoDevice*& decodes = d->pictures.video;
        decodes = videoDeviceCreate(device != nullptr ? prGpuDeviceInfo(device).adapterLuid : 0);
        // A decoder on the GPU first, then one that decodes into memory, which needs no device.
        for (uint32_t pass = decodes != nullptr ? 0 : 1; pass < 2 && d->decoder == nullptr; ++pass) {
            WindowsVideoDevice* video = pass == 0 ? decodes : nullptr;
            for (UINT32 i = 0; i < count && d->decoder == nullptr; ++i) {
                IMFTransform* transform = nullptr;
                if (FAILED(found[i]->ActivateObject(IID_PPV_ARGS(&transform))))
                    continue;
                if (connectVideo(transform, coded, video))
                    d->decoder = transform;
                else
                    transform->Release();
            }
            if (pass == 1 && decodes != nullptr) {
                videoDeviceRelease(decodes);
                decodes = nullptr;
            }
        }
        for (UINT32 i = 0; i < count; ++i)
            found[i]->Release();
        CoTaskMemFree(found);
    }
    release(coded);
    if (d->decoder == nullptr) {
        videoSampleDestroy(d);
        return PrStatus_NotSupported;
    }
    d->decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    d->decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    *out = d;
    return PrStatus_Ok;
}

// The system's decoders decode a track's audio, and its video on the device's adapter. The decoder of the frames tries
// the device's own video API first (prMediaSampleDecoderCreateGpu).
PrStatus sampleDecoderCreate(PrMediaCodec*, const PrMediaTrackInfo* track, uint32_t sampleRate, uint32_t channels,
        PrGpuDevice* PR_NULLABLE device, PrMediaSampleDecoder* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (track->kind == PrMediaTrackKind_Video)
        return videoDecoderCreate(track, device, out);
    if (track->kind != PrMediaTrackKind_Audio)
        return PrStatus_NotSupported;
    return audioDecoderCreate(track, sampleRate, channels, out);
}

void destroy(PrMediaCodec* codec) {
    WindowsCodec* windows = static_cast<WindowsCodec*>(codec);
    MFShutdown();
    CoDecrementMTAUsage(windows->apartment);
    prMemoryFree(windows);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrMediaCodec* PR_NULLABLE prMediaWindowsCreate(void) {
    CO_MTA_USAGE_COOKIE apartment = nullptr;
    if (FAILED(CoIncrementMTAUsage(&apartment)))
        return nullptr;
    if (FAILED(MFStartup(MF_VERSION))) {
        CoDecrementMTAUsage(apartment);
        return nullptr;
    }
    WindowsCodec* codec = allocZeroed<WindowsCodec>();
    codec->destroyFn = destroy;
    codec->supportsTypeFn = supportsType;
    codec->decoderCreateFn = decoderCreate;
    codec->sampleDecoderCreateFn = sampleDecoderCreate;
    codec->apartment = apartment;
    return codec;
}
