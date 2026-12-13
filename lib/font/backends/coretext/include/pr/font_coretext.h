// The CoreText backend of lib/font: the system's fonts, as CoreText finds them by family name and by its fallback
// cascade.

#pragma once

#include "pr/base.h"
#include "pr/font_set.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates the CoreText system, whose fonts' files the sets read through `fs`, which must outlive it.
PrFontSystem* prFontCoreTextCreate(PrFileSystem* fs);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
