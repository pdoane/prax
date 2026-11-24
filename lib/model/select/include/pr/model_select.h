// The selector for lib/model's formats: the choice of the backend of each format, and a set of every format for a
// program that wants them all. Programs and composition libraries link it. A program that wants only some formats, or a
// format created with options of its own, such as USD's variant selections (pr/model_usd.h), builds its set from the
// formats' own constructors instead, and carries only those.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/compress.h"
#include "pr/model_source.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The backends of a format.
enum {
    PrModelFormatBackend_Default,
    PrModelFormatBackend_Gltf,      // lib/gltf's documents (pr/model_gltf.h)
    PrModelFormatBackend_Usd,       // lib/usd's stages (pr/model_usd.h)
    PrModelFormatBackend_Count,
};
typedef uint8_t PrModelFormatBackend;

// Returns the descriptor of the backends of the format of the media type `type`, or null for a format that Prax does
// not have: glTF's "model/gltf+json" and "model/gltf-binary", or USD's "model/vnd.usda", "model/x-usdc" and
// "model/vnd.usdz+zip". The environment chooses one with PR_BACKEND_MODEL_<FORMAT>, PR_BACKEND_MODEL_GLTF or
// PR_BACKEND_MODEL_USD.
const PrBackendInterface* PR_NULLABLE prModelFormatSelectInterface(PrStringView type);

// Creates a format of the media type `type` with `backend`. Default is the backend that the format's variable chooses,
// or else Prax's own. A format that reads compressed files decompresses through `compress`, which must outlive it. A
// format whose options its constructor takes has their defaults. Returns null for a format that Prax does not have, or
// if the build does not include the backend or it does not read the format. For Default, it also returns null if the
// variable is not valid (prBackendFromEnvironment).
PrModelFormat* PR_NULLABLE prModelFormatCreate(PrModelFormatBackend backend, PrStringView type,
    const PrCompressCodecSet* compress);

// Creates a set of a format of each format that Prax has, glTF and then USD, with its Default backend, leaving out a
// format that no backend of the build reads. The formats decompress through `compress`, which must outlive the set.
// Returns null if a variable is not valid.
PrModelFormatSet* PR_NULLABLE prModelFormatSetCreateDefault(const PrCompressCodecSet* compress);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
