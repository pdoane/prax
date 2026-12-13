// Alchemy's profiles (profile.h).

#include "apps/alchemy/profile.h"

#include "pr/ascii.h"
#include "pr/file_path.h"
#include "pr/sort.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

namespace alchemy {

namespace {

// The file in a profile's directory whose lock its holder holds. It is never removed: a holder that removed it while
// another process opened it would leave each holding the lock of a different file.
constexpr PrStringView kLockFile = "profile.lock";

// The file in the profiles directory whose lock an opening holds while it looks for its profile and makes it. It is
// never removed, as a profile's lock file is not.
constexpr PrStringView kOpeningLockFile = "profiles.lock";

String pathIn(PrStringView directory, PrStringView name) {
    PrTextBuffer path = {};
    prTextBufferAppend(&path, directory);
    prFilePathAppend(&path, name);
    String result = prTextBufferView(&path);
    prTextBufferReset(&path);
    return result;
}

} // namespace

bool profileNameValid(PrStringView name) {
    if (name.size == 0 || name.size > kProfileNameMax || name.data[0] == ' ' || name.data[name.size - 1] == ' ')
        return false;
    for (char c : name) {
        if (!prAsciiIsLetter(c) && !prAsciiIsDigit(c) && c != ' ' && c != '-' && c != '_')
            return false;
    }
    return !prFilePathNameIsDevice(name);
}

String profilesDirectory(PrFileSystem* fs) {
    String data = String::adopt(prFileLocationPath(fs, PrFileLocation_Data));
    return data.isEmpty() ? String() : pathIn(pathIn(data, "alchemy"), "profiles");
}

Array<String> profileNames(PrFileSystem* fs, PrStringView profiles) {
    Array<String> names;
    prFileDirectoryEachEntry(fs, profiles, [](void* PR_NULLABLE context, const PrFileDirectoryEntry* entry) {
        if (entry->info.kind == PrFileKind_Directory && profileNameValid(entry->name))
            static_cast<Array<String>*>(context)->push(String(entry->name));
    }, &names);
    sortItems(names.span(), [](const String& a, const String& b) { return prStringCompare(a, b) < 0; });
    return names;
}

PrStatus openProfile(PrFileSystem* fs, PrStringView profiles, PrStringView name,
        PrFileHandle* PR_NULLABLE* PR_NONNULL held, String* directory) {
    *held = nullptr;
    if (!profileNameValid(name))
        return PrStatus_NotAllowed;
    // Two openings of names that differ only in case, on a file system that keeps case, would each find no profile and
    // make one of its own, so one opening at a time looks and makes.
    if (!prFileDirectoryCreateWithSync(fs, profiles, PrFileDirectoryMode_Shared))
        return PrStatus_Io;
    PrFileHandle* opening = nullptr;
    PrStatus status = prFileHandleOpen(fs, pathIn(profiles, kOpeningLockFile), PrFileAccess_Create, &opening);
    if (status == PrStatus_Ok)
        status = prFileHandleLock(opening, PrFileLock_Exclusive, true);
    if (status != PrStatus_Ok) {
        prFileHandleClose(opening);
        return PrStatus_Io;
    }
    String spelled(name);
    bool exists = false;
    for (const String& existing : profileNames(fs, profiles)) {
        if (!exists && prAsciiEqualsFold(existing, name)) {
            spelled = existing;
            exists = true;
        }
    }
    String path = pathIn(profiles, spelled);
    bool made = exists || prFileDirectoryCreateWithSync(fs, path, PrFileDirectoryMode_Private);
    prFileHandleClose(opening);
    if (!made)
        return PrStatus_Io;
    PrFileHandle* lock = nullptr;
    if (prFileHandleOpen(fs, pathIn(path, kLockFile), PrFileAccess_Create, &lock) != PrStatus_Ok)
        return PrStatus_Io;
    status = prFileHandleLock(lock, PrFileLock_Exclusive, false);
    if (status != PrStatus_Ok) {
        prFileHandleClose(lock);
        // Only a holder elsewhere is InvalidState: a file system that cannot lock fails as any other.
        return status == PrStatus_InvalidState ? status : PrStatus_Io;
    }
    *held = lock;
    *directory = static_cast<String&&>(path);
    return PrStatus_Ok;
}

} // namespace alchemy
