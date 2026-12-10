// The shell of the Linux backends: what the desktop opens and where it keeps files, as freedesktop.org specifies them.

#pragma once

#include "pr/app.h"
#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns true if `text` is an absolute URL: a scheme (RFC 3986, section 3.1), a colon, and characters that a URL holds
// unescaped.
bool appLinuxIsUrl(PrStringView text);

// Opens a URL in the user's handler of its scheme, through xdg-open.
PrStatus appLinuxOpenUrl(PrApp* app, PrStringView url);

// Shows the file or directory at `path` in the user's file manager, its directory open.
PrStatus appLinuxRevealPath(PrApp* base, PrStringView path);

// Moves the file or directory at `path` to the user's trash (the FreeDesktop.org Trash specification), with the record
// that restores it. A file on another file system than the user's trash answers NotSupported.
PrStatus appLinuxTrashPath(PrApp* app, PrStringView path);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
