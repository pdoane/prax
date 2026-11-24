// The interfaces that a format of models implements: its sources, and the format that opens them, as pr/model_gltf.h
// and pr/model_usd.h do. Models use the functions of pr/model_source.h, which call these. Only sources include this
// header.

#pragma once

#include "pr/base.h"
#include "pr/model_source.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The functions of a source, at the start of its state. `infoFn` returns the description, which does not change.
// `meshReadFn` implements prModelSourceMeshRead and `imageOpenFn` prModelSourceImageOpen, which any thread calls at
// once. `nodeAddressFn` and `nodeFromAddressFn` implement the addresses of nodes. `destroyFn` frees the source.
struct PrModelSource {
    void (*destroyFn)(PrModelSource* source);
    const PrModelSourceInfo* PR_NONNULL (*PR_NONNULL infoFn)(const PrModelSource* source);
    PrStatus (*meshReadFn)(const PrModelSource* source, PrModelMeshIndex mesh, const PrModelMeshRequest* request,
        PrModelMeshData* out);
    PrStatus (*imageOpenFn)(const PrModelSource* source, PrModelImageIndex image, uint32_t tile, PrModelImageData* out);
    void (*nodeAddressFn)(const PrModelSource* source, PrModelNodeIndex node, PrTextBuffer* out);
    PrModelNodeIndex (*nodeFromAddressFn)(const PrModelSource* source, PrStringView address);
};

// A format of models (pr/model_source.h). `supportsTypeFn` says if it reads the media type that a resource was
// classified as. `openFn` reads the resource that `bytes` provides at `location`, and what it names through `resolver`
// at locations resolved against `location`, and calls `done` once with a source of it, or with NotSupported to leave
// the bytes to the next format, or with the failure that refuses them. The resolver outlives the call to `done`, and a
// source resolves what it reads later when it is made. A format with no state of its own leaves `destroyFn` null.
struct PrModelFormat {
    void (*PR_NULLABLE destroyFn)(PrModelFormat* format);
    bool (*supportsTypeFn)(const PrModelFormat* format, PrStringView type);
    void (*openFn)(const PrModelFormat* format, const PrBlobSource* bytes, PrStringView location,
        const PrModelResolver* resolver, PrModelSourceOpenFn done, void* PR_NULLABLE doneContext);
};

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
