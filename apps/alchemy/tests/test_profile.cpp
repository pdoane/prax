// Alchemy's profiles.

#include "pr/array.h"
#include "pr/file.h"
#include "pr/format.h"
#include "pr/mutex.h"
#include "pr/random.h"
#include "pr/string.h"
#include "pr/thread.h"

#include "apps/alchemy/profile.h"
#include "tools/harness/harness_files.h"

#include "tools/harness/test.h"

using namespace alchemy;
using namespace harness;

namespace {

void removeTree(PrStringView path);

void removeEntry(void* PR_NULLABLE context, const PrFileDirectoryEntry* entry) {
    String path = format("{}/{}", *static_cast<const String*>(context), entry->name);
    if (entry->info.kind == PrFileKind_Directory)
        removeTree(path);
    else
        prFileRemove(systemFiles(), path);
}

// Removes the directory `path` and everything in it.
void removeTree(PrStringView path) {
    String directory = path;
    prFileDirectoryEachEntry(systemFiles(), directory, removeEntry, &directory);
    prFileRemove(systemFiles(), directory);
}

// Returns a profiles directory of the test's own, which does not exist yet.
String profilesFor(PrStringView name) {
    String profiles = format("{}/alchemy_profiles_{}_{}", PrStringView(testFolder()), name, prRandomSeed());
    removeTree(profiles);
    return profiles;
}

// Opens profile `name` in `profiles`, closes it, and returns its directory, or the empty string if it did not open.
String openOnce(PrStringView profiles, PrStringView name) {
    PrFileHandle* held = nullptr;
    String directory;
    if (openProfile(systemFiles(), profiles, name, &held, &directory) != PrStatus_Ok)
        return String();
    prFileHandleClose(held);
    return directory;
}

} // namespace

TEST_CASE("a profile's name is one that every platform's file system keeps as it is") {
    String longest;
    for (uint32_t i = 0; i < kProfileNameMax; ++i)
        longest.append('a');
    CHECK(profileNameValid("Work"));
    CHECK(profileNameValid("dev test_2-b"));
    CHECK(profileNameValid(longest));
    longest.append('a');
    CHECK_FALSE(profileNameValid(longest));
    CHECK_FALSE(profileNameValid(""));
    CHECK_FALSE(profileNameValid(" lead"));
    CHECK_FALSE(profileNameValid("trail "));
    CHECK_FALSE(profileNameValid("a/b"));
    CHECK_FALSE(profileNameValid(".."));
    CHECK_FALSE(profileNameValid("caf\xC3\xA9"));
    // A name that Windows keeps for a device names no file there.
    CHECK_FALSE(profileNameValid("con"));
    CHECK(profileNameValid("console"));
}

TEST_CASE("profiles are the directories that a profile can be named by, and open under one spelling of their name") {
    String profiles = profilesFor("names");
    // A profiles directory that does not exist yet holds none.
    CHECK(profileNames(systemFiles(), profiles).isEmpty());
    String work = openOnce(profiles, "Work");
    CHECK(work == format("{}/Work", profiles));
    PrFileInfo info{};
    REQUIRE(prFileInfo(systemFiles(), work, &info));
    CHECK(info.kind == PrFileKind_Directory);
    // Opening it again, in any case, opens the one that exists.
    CHECK(openOnce(profiles, "WORK") == work);
    CHECK(!openOnce(profiles, "test").isEmpty());
    // A name that cannot name a profile opens nothing, and makes nothing.
    PrFileHandle* invalid = nullptr;
    String directory;
    CHECK(openProfile(systemFiles(), profiles, "../x", &invalid, &directory) == PrStatus_NotAllowed);
    CHECK(invalid == nullptr);
    // Files, and directories that no profile could be named by, are not profiles. The names are in byte order.
    REQUIRE(prFileWrite(systemFiles(), format("{}/notes", profiles), PrByteView{}));
    REQUIRE(prFileDirectoryCreate(systemFiles(), format("{}/.hidden", profiles), PrFileDirectoryMode_Private));
    Array<String> names = profileNames(systemFiles(), profiles);
    REQUIRE(names.count() == 2);
    CHECK(names[0] == "Work");
    CHECK(names[1] == "test");
    removeTree(profiles);
}

TEST_CASE("a profile has one holder at a time, until it closes the profile") {
    String profiles = profilesFor("held");
    PrFileHandle* first = nullptr;
    String directory;
    REQUIRE(openProfile(systemFiles(), profiles, "Work", &first, &directory) == PrStatus_Ok);
    // Another opening, under any spelling of the name, does not open it meanwhile. Other profiles open.
    PrFileHandle* second = nullptr;
    CHECK(openProfile(systemFiles(), profiles, "Work", &second, &directory) == PrStatus_InvalidState);
    CHECK(second == nullptr);
    CHECK(openProfile(systemFiles(), profiles, "work", &second, &directory) == PrStatus_InvalidState);
    CHECK(!openOnce(profiles, "Other").isEmpty());
    // Once the holder closes it, another opens it.
    prFileHandleClose(first);
    CHECK(!openOnce(profiles, "Work").isEmpty());
    removeTree(profiles);
}

TEST_CASE("openings in one profiles directory find or make their profiles one at a time") {
    if (!prThreadSupported())
        return;
    String profiles = profilesFor("racing");
    // Another opening is between looking for "work" and making it.
    REQUIRE(prFileDirectoryCreate(systemFiles(), profiles, PrFileDirectoryMode_Shared));
    PrFileHandle* opening = nullptr;
    REQUIRE(prFileHandleOpen(systemFiles(), format("{}/profiles.lock", profiles), PrFileAccess_Create, &opening) ==
        PrStatus_Ok);
    REQUIRE(prFileHandleLock(opening, PrFileLock_Exclusive, false) == PrStatus_Ok);
    struct Racer {
        String profiles;
        String directory;
        PrMutex mutex;
        bool done = false;
    } racer{.profiles = profiles};
    prMutexInit(&racer.mutex);
    PrThread thread{};
    prThreadStart(&thread, [](void* PR_NULLABLE context) {
        Racer& r = *static_cast<Racer*>(context);
        r.directory = openOnce(r.profiles, "Work");
        prMutexLock(&r.mutex);
        r.done = true;
        prMutexUnlock(&r.mutex);
    }, &racer);
    // "Work" waits, and then opens the profile that the other opening made, rather than making its own.
    prThreadSleep(50);
    prMutexLock(&racer.mutex);
    CHECK_FALSE(racer.done);
    prMutexUnlock(&racer.mutex);
    REQUIRE(prFileDirectoryCreate(systemFiles(), format("{}/work", profiles), PrFileDirectoryMode_Private));
    prFileHandleClose(opening);
    prThreadJoin(&thread);
    prMutexReset(&racer.mutex);
    CHECK(racer.directory == format("{}/work", profiles));
    Array<String> names = profileNames(systemFiles(), profiles);
    REQUIRE(names.count() == 1);
    CHECK(names[0] == "work");
    removeTree(profiles);
}

TEST_CASE("Alchemy's profiles are in the user's data directory") {
    String data = String::adopt(prFileLocationPath(systemFiles(), PrFileLocation_Data));
    String profiles = profilesDirectory(systemFiles());
    if (!data.isEmpty())
        CHECK(profiles == format("{}/alchemy/profiles", data));
    else
        CHECK(profiles.isEmpty());
}
