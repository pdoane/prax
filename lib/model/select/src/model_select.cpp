// The selector for lib/model's formats.

#include "pr/model_select.h"

#include "pr/assert.h"
#if defined(PR_MODEL_HAS_GLTF)
#include "pr/model_gltf.h"
#endif
#if defined(PR_MODEL_HAS_USD)
#include "pr/model_usd.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kNames[PrModelFormatBackend_Count] = {"default", "gltf", "usd"};

#if defined(PR_MODEL_HAS_GLTF)
constexpr uint64_t kGltf = 1u << PrModelFormatBackend_Gltf;
#else
constexpr uint64_t kGltf = 0;
#endif
#if defined(PR_MODEL_HAS_USD)
constexpr uint64_t kUsd = 1u << PrModelFormatBackend_Usd;
#else
constexpr uint64_t kUsd = 0;
#endif

// The formats that Prax has, in the order of a set of every format, and the descriptors of their backends.
enum {
    ModelKind_Gltf,
    ModelKind_Usd,
    ModelKind_Count,
};
typedef uint8_t ModelKind;

constexpr PrBackendInterface kInterfaces[ModelKind_Count] = {
    {.name = "model_gltf", .names = kNames, .count = PrModelFormatBackend_Count, .built = kGltf},
    {.name = "model_usd", .names = kNames, .count = PrModelFormatBackend_Count, .built = kUsd},
};

// A media type of a format that Prax has, and its format.
struct ModelSelectType {
    PrStringView type;
    ModelKind kind;
};

// The media types of the formats, the first of each format in the order of a set of every format.
constexpr ModelSelectType kTypes[] = {
    {"model/gltf-binary", ModelKind_Gltf},
    {"model/gltf+json", ModelKind_Gltf},
    {"model/vnd.usda", ModelKind_Usd},
    {"model/x-usdc", ModelKind_Usd},
    {"model/vnd.usdz+zip", ModelKind_Usd},
};

// Returns the format of `type`, or ModelKind_Count for a type of no format that Prax has.
ModelKind kindOf(PrStringView type) {
    for (const ModelSelectType& known : kTypes) {
        if (known.type == type)
            return known.kind;
    }
    return ModelKind_Count;
}

// Returns the backend that Default stands for without a choice for `kind`: the first that the build includes.
PrModelFormatBackend defaultBackend(ModelKind kind) {
    for (uint32_t backend = PrModelFormatBackend_Gltf; backend < PrModelFormatBackend_Count; ++backend) {
        if (prBackendIsBuilt(&kInterfaces[kind], backend))
            return PrModelFormatBackend(backend);
    }
    return PrModelFormatBackend_Count;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* PR_NULLABLE prModelFormatSelectInterface(PrStringView type) {
    ModelKind kind = kindOf(type);
    return kind != ModelKind_Count ? &kInterfaces[kind] : nullptr;
}

PrModelFormat* PR_NULLABLE prModelFormatCreate(PrModelFormatBackend backend, PrStringView type,
        const PrCompressCodecSet* compress) {
    ModelKind kind = kindOf(type);
    if (kind == ModelKind_Count)
        return nullptr;
    if (backend == PrModelFormatBackend_Default) {
        uint32_t chosen = 0;
        if (prBackendFromEnvironment(&kInterfaces[kind], &chosen, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = PrModelFormatBackend(chosen);
        if (backend == PrModelFormatBackend_Default)
            backend = defaultBackend(kind);
    }
    if (!prBackendIsBuilt(&kInterfaces[kind], backend))
        return nullptr;
    switch (backend) {
#if defined(PR_MODEL_HAS_GLTF)
        case PrModelFormatBackend_Gltf: return prModelGltfCreate();
#endif
#if defined(PR_MODEL_HAS_USD)
        case PrModelFormatBackend_Usd: {
            PrModelUsdDesc desc = prModelUsdDescDefault();
            desc.codec = compress;
            return prModelUsdCreate(&desc);
        }
#endif
        default: return nullptr;
    }
}

PrModelFormatSet* PR_NULLABLE prModelFormatSetCreateDefault(const PrCompressCodecSet* compress) {
    // A format with no backend in the build is left out.
    PrModelFormat* formats[ModelKind_Count] = {};
    uint32_t count = 0;
    for (uint32_t kind = 0; kind < ModelKind_Count; ++kind) {
        if (!prBackendIsBuilt(&kInterfaces[kind], PrModelFormatBackend_Default))
            continue;
        PrStringView type{};
        for (const ModelSelectType& known : kTypes) {
            if (known.kind == kind && type.size == 0)
                type = known.type;
        }
        PR_ASSERT(type.size != 0);
        PrModelFormat* format = prModelFormatCreate(PrModelFormatBackend_Default, type, compress);
        if (format == nullptr) {
            for (uint32_t made = 0; made < count; ++made)
                prModelFormatDestroy(formats[made]);
            return nullptr;
        }
        formats[count++] = format;
    }
    return prModelFormatSetCreate(formats, count);
}
