// Alchemy's profiles. A profile holds what Alchemy keeps for one use of it, such as a person's own images or a test's,
// in a directory of its own among Alchemy's profiles (profilesDirectory), which holds nothing else that is named as a
// profile:
//
// - gallery: the images (gallery.h).
// - profile.lock: the file whose lock the process that has the profile open holds, until it closes the profile or exits
//   for any reason, so that no other opens it meanwhile, in that process or another.

#pragma once

#include "pr/array.h"
#include "pr/base.h"
#include "pr/file.h"
#include "pr/status.h"
#include "pr/string.h"
#include "pr/string_view.h"

#include <stdint.h>

PR_ASSUME_NONNULL_BEGIN

namespace alchemy {

using namespace pr;

// The most bytes in a profile's name.
constexpr uint32_t kProfileNameMax = 64;

// Returns true if `name` can name a profile: 1 to kProfileNameMax ASCII letters, digits, spaces, '-' and '_', neither
// starting nor ending with a space, that names no device on Windows (prFilePathNameIsDevice). Such a name is a valid
// file name on every platform.
bool profileNameValid(PrStringView name);

// Returns the directory on `fs` that holds Alchemy's profiles, alchemy/profiles in the user's data directory
// (PrFileLocation_Data), or the empty string if `fs` has no data directory.
String profilesDirectory(PrFileSystem* fs);

// Returns the names of the profiles in the profiles directory `profiles` of `fs`, in the order of their bytes: its
// directories that a profile can be named by. A directory that does not exist holds none.
Array<String> profileNames(PrFileSystem* fs, PrStringView profiles);

// Opens the profile named `name` in the profiles directory `profiles` of `fs`, creating its directory, which only the
// user can read, if there is none, and holds it: sets `*held` to its lock file, locked, which the caller closes once it
// is done with the profile's data, and `*directory` to the profile's directory. Names that differ only in ASCII case
// name one profile, as they do on a file system that ignores case, so a profile that exists under another case opens
// under its own. Opening waits only for another opening in `profiles` to find or make its profile, never for a
// profile's holder. Returns Ok, NotAllowed if the name cannot name a profile, InvalidState if another holds the
// profile, as another Alchemy that has it open, or Io if it cannot be made or locked. On failure, `*held` is null.
PrStatus openProfile(PrFileSystem* fs, PrStringView profiles, PrStringView name,
    PrFileHandle* PR_NULLABLE* PR_NONNULL held, String* directory);

} // namespace alchemy

PR_ASSUME_NONNULL_END
