// The Android backend of lib/font: the system's fonts, as the NDK matches them for the system's generic families and
// for fallback, and as their files name them.

#pragma once

#include "pr/base.h"
#include "pr/font_set.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates the system of Android's fonts, whose files the sets read through `fs`, which must outlive it. The first
// request for a family by a name that no generic family or fallback gave reads the names of every font installed, once.
// Returns null in a process without a Java virtual machine, such as a program of the shell's, since Android sets up its
// fonts only in an application's.
PrFontSystem* PR_NULLABLE prFontAndroidCreate(PrFileSystem* fs);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
