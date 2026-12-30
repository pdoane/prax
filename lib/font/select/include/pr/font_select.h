// The selector for lib/font's backends, both font systems, which list the system's fonts, and hinters: it reports which
// backends the build includes, and creates a font system or a hinter with a chosen backend. Only programs link it,
// because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/font_hinter.h"
#include "pr/font_set.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Systems

// The font system backends. Default uses the backend that the PR_BACKEND_FONT_SYSTEM environment variable names
// (pr/backend.h), or, if the variable is unset or empty, the first backend that the build includes.
enum {
    PrFontSystemBackend_Default,
    PrFontSystemBackend_CoreText,
    PrFontSystemBackend_DirectWrite,
    PrFontSystemBackend_Fontconfig,
    PrFontSystemBackend_Android,
    PrFontSystemBackend_Count,
};
typedef uint8_t PrFontSystemBackend;

// Returns the descriptor of the font system backends (pr/backend.h), which names them and says which the build
// includes.
const PrBackendInterface* prFontSystemSelectInterface(void);

// Creates a font system with `backend`, whose fonts' files the sets read through `fs`, which must outlive it. Returns
// null if the build does not include the backend, if the backend fails to start, or, for Default, if
// PR_BACKEND_FONT_SYSTEM names a backend that is unknown or not built (prBackendFromEnvironment). prFontSystemDestroy
// frees the system.
PrFontSystem* PR_NULLABLE prFontSystemCreate(PrFontSystemBackend backend, PrFileSystem* fs);

// ---------------------------------------------------------------------------------------------------------------------
// Hinters

// The hinter backends. Default uses the backend that the PR_BACKEND_FONT_HINTER environment variable names
// (pr/backend.h), or, if the variable is unset or empty, the first backend that the build includes.
enum {
    PrFontHinterBackend_Default,
    PrFontHinterBackend_FreeType,
    PrFontHinterBackend_Count,
};
typedef uint8_t PrFontHinterBackend;

// Returns the descriptor of the hinter backends (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prFontHinterSelectInterface(void);

// Creates a hinter with `backend`. Each backend's header documents how it hints. Returns null if the build does not
// include the backend, or, for Default, if PR_BACKEND_FONT_HINTER names a backend that is unknown or not built
// (prBackendFromEnvironment).
PrFontHinter* PR_NULLABLE prFontHinterCreate(PrFontHinterBackend backend);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
