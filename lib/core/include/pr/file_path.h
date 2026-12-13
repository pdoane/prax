// File paths: the parts of a UTF-8 path, read from its text alone. No file system is asked, and a part that names a
// link is not followed. A slash separates the parts, and so does a backslash on Windows and the web, whose file system
// can be a Windows host's.

#pragma once

#include "pr/base.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Returns the last part of `path`: what follows its last separator, or all of it if it has none.
PrStringView prFilePathName(PrStringView path);

// Returns `path` without its last part and the separators before it: the directory that holds what the path names.
// Returns the empty view for a path of one part, and the root, such as "/", for a part directly under the root.
PrStringView prFilePathParent(PrStringView path);

// Returns the extension of the last part of `path`, from its last dot: ".txt" for "notes.txt". Returns the empty view
// if the part has no dot, or its only dot begins it, as in ".profile".
PrStringView prFilePathExtension(PrStringView path);

// Returns true if Windows takes `name`, one part of a path, to name a device rather than a file: CON, PRN, AUX, NUL,
// COM1 to COM9 or LPT1 to LPT9, in any case, alone or before an extension, with any trailing spaces. A file of such a
// name cannot be made on Windows, so a name that must be a file's on every platform is not one of them.
bool prFilePathNameIsDevice(PrStringView name);

// Appends `part` to the path in `path`, after a separator unless the path is empty or already ends in one.
void prFilePathAppend(PrTextBuffer* path, PrStringView part);

// Returns the size of the root that begins `path`, or zero if `path` has no root. A root is a separator. On Windows and
// the web, it may also be two separators, which begin a UNC path, or a drive letter and a colon with an optional
// separator after them. A path with a root names the same file for every base on the same drive.
size_t prFilePathRootSize(PrStringView path);

// Returns true if prFilePathAbsolute ignores the base for `path`. On Windows, `path` begins with a drive letter and a
// colon, or with two separators. Elsewhere, it begins with a separator.
bool prFilePathIsAbsolute(PrStringView path);

// Returns true if `path` names a file beneath any directory it is read against, and nothing outside it: it is not
// empty, every part is a name rather than "." or "..", no part is empty, and it has no backslash, which some file
// systems read as a separator.
bool prFilePathIsConfined(PrStringView path);

// Returns `path` as an absolute path, normalized from its text. A relative `path` is resolved against the absolute
// directory `base`. Normalizing removes each empty part and each "." part, removes each ".." part with the part before
// it, and writes each separator as a slash. A ".." at the root stays at the root. A link is not followed, so the path
// names the file that `path` does only if no ".." part follows a link. On Windows, a path that begins with one
// separator is under the drive of `base`. Returns the null string if `path` is empty, or if it is relative and `base`
// is not absolute. The caller releases the string with prRawStringReset.
PrRawString prFilePathAbsolute(PrStringView path, PrStringView base);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
