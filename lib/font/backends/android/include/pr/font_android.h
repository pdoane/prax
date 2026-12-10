// The Android backend of lib/font: the system's fonts, as the platform's font configuration, /system/etc/fonts.xml,
// lists them, read without fontconfig or Java. Its named families and their aliases answer families and generic
// families, and its unnamed families, in order, are the fallback chain. A system without the file has the families of
// the fonts in /system/fonts.

#pragma once

#include "pr/base.h"
#include "pr/font_set.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates the Android system from the configuration under /system, or returns null if it has neither fonts.xml nor
// fonts, or refuses its fonts.xml: a file that is not well-formed XML, whose root is not familyset, or whose numbers do
// not read. On Android a refusal is written to the log, with the line and column where it was found.
PrFontSystem* PR_NULLABLE prFontAndroidCreate(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
