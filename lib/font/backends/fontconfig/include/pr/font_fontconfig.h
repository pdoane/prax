// The fontconfig backend of lib/font: the system's fonts, as fontconfig finds them by family name, by its generic
// aliases and by the coverage of its sorted matches.

#pragma once

#include "pr/base.h"
#include "pr/font_set.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates the fontconfig system from fontconfig's configuration, whose fonts' files the sets read through `fs`, which
// must outlive it. Returns null if fontconfig cannot load its configuration.
PrFontSystem* PR_NULLABLE prFontFontconfigCreate(PrFileSystem* fs);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
