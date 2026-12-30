// The resources of a program on Apple's platforms.

#include "pr/resource_apple.h"

#include "pr/raw_string.h"

#include "resource/backends/shared/src/resource_shared_directory.h"
#include "resource/backends/shared/src/resource_shared_posix.h"

#include <CoreFoundation/CoreFoundation.h>
#include <limits.h>
#include <string.h>

namespace pr_impl {

namespace {

// Returns the path of `url`, which it releases, or the null string if it has none.
PrRawString pathOfUrl(CFURLRef PR_NULLABLE url) {
    if (url == nullptr)
        return prRawStringNull();
    char path[PATH_MAX];
    bool got = CFURLGetFileSystemRepresentation(url, true, reinterpret_cast<UInt8*>(path), sizeof path);
    CFRelease(url);
    return got ? prRawStringCopy(PrStringView{path, strlen(path)}) : prRawStringNull();
}

// Returns true if `bundle` is a bundle directory, such as an .app or .appex, whose name has an extension.
bool isBundleDirectory(CFBundleRef bundle) {
    CFURLRef url = CFBundleCopyBundleURL(bundle);
    if (url == nullptr)
        return false;
    CFStringRef extension = CFURLCopyPathExtension(url);
    CFRelease(url);
    if (extension == nullptr)
        return false;
    bool named = CFStringGetLength(extension) != 0;
    CFRelease(extension);
    return named;
}

// Returns the directory of the program's resources (pr_stage_resources). The bundles of UIKit's platforms are flat,
// with the executable among the resources, where a resource could take the executable's name or that of a file that
// signing adds. So the resources have a directory of their own beside the executable, as outside a bundle. Core
// Foundation gives a program outside a bundle the directory that holds its executable as its main bundle, which is not
// a bundle directory, even if the program carries an Info.plist of its own and so an identifier.
PrRawString resourceDirectory() {
    CFBundleRef bundle = CFBundleGetMainBundle();
    if (bundle == nullptr)
        return prRawStringNull();
    if (TARGET_OS_OSX && isBundleDirectory(bundle))
        return pathOfUrl(CFBundleCopyResourcesDirectoryURL(bundle));
    PrRawString executable = pathOfUrl(CFBundleCopyExecutableURL(bundle));
    PrRawString beside = resourceDirectoryBeside(prRawStringView(&executable));
    prRawStringReset(&executable);
    return beside;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrResources* PR_NULLABLE prResourceAppleCreate(void) {
    PrRawString directory = resourceDirectory();
    if (prRawStringIsNull(&directory))
        return nullptr;
    return resourceDirectoryCreate(directory, resourcePosixOpen);
}
