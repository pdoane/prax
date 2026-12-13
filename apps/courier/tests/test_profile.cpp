// Courier's profiles.

#include "pr/blob.h"
#include "pr/file.h"
#include "pr/format.h"
#include "pr/mutex.h"
#include "pr/string_ops.h"
#include "pr/thread.h"

#include "apps/courier/profile.h"
#include "tools/harness/harness_files.h"

#include "tools/harness/test.h"

using namespace courier;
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

// Returns an empty profiles directory for the test `name`.
String profilesFor(PrStringView name) {
    String profiles = format("{}/profiles-{}", PR_COURIER_TEST_DIR, name);
    removeTree(profiles);
    return profiles;
}

// Opens the profile `name` in `profiles` into `*out`, and closes it.
PrStatus openOnce(PrStringView profiles, PrStringView name, Profile* out) {
    PrFileHandle* held = nullptr;
    PrStatus status = openProfile(systemFiles(), profiles, name, &held, out);
    prFileHandleClose(held);
    return status;
}

} // namespace

TEST_CASE("a profile keeps its accounts and settings across runs, and new accounts take ids that none had") {
    String profiles = profilesFor("round-trip");
    Profile profile;
    REQUIRE(openOnce(profiles, "Personal", &profile) == PrStatus_Ok);
    CHECK(profile.name == "Personal");
    CHECK(profile.directory == format("{}/Personal", profiles));
    CHECK(profile.accounts.isEmpty());
    CHECK(profile.nextAccount == 1);
    CHECK(storePathOf(profile) == format("{}/Personal/store", profiles));
    CHECK(senderCachePathOf(profile) == format("{}/Personal/senders", profiles));
    CHECK(profileNames(systemFiles(), profiles).count() == 1);

    // Account 1 was removed, so the next is 3.
    profile.nextAccount = 4;
    profile.accounts.push(Account{
        .id = 2,
        .name = "Ann",
        .address = "ann@example.org",
        .username = "ann",
        .imapHost = "imap.example.org",
        .imapPort = 993,
        .smtpHost = "smtp.example.org",
        .smtpPort = 465,
        .credential = newCredential(profile, 2),
    });
    profile.accounts.push(Account{
        .id = 3,
        .address = "pat@example.com",
        .username = "pat@example.com",
        .imapHost = "outlook.office365.com",
        .imapPort = 993,
        .smtpHost = "smtp.office365.com",
        .smtpPort = 587,
        .signIn = {.by = PrMailSignIn_Token, .clientId = "client", .tenant = "example.com"},
        .authServer = "example.com",
        .credential = "account-7",
    });
    profile.privacy = Privacy{.images = PrMailSenderImageKindFlag_Logo, .remoteContent = true};
    profile.trusted.push(String("bob@example.org"));
    REQUIRE(writeProfile(profile));

    Profile read;
    REQUIRE(openOnce(profiles, "personal", &read) == PrStatus_Ok);
    CHECK(read.name == "Personal");
    CHECK(read.nextAccount == 4);
    CHECK(read.nextSecret == 2);
    REQUIRE(read.accounts.count() == 2);
    const Account& ann = read.accounts[0];
    CHECK(ann.id == 2);
    CHECK(ann.name == "Ann");
    CHECK(ann.address == "ann@example.org");
    CHECK(ann.username == "ann");
    CHECK(ann.imapHost == "imap.example.org");
    CHECK(ann.imapPort == 993);
    CHECK(ann.smtpHost == "smtp.example.org");
    CHECK(ann.smtpPort == 465);
    CHECK(ann.signIn.by == PrMailSignIn_Password);
    CHECK(ann.credential == "Personal/account-2.1");
    const Account& pat = read.accounts[1];
    CHECK(pat.signIn.by == PrMailSignIn_Token);
    CHECK(pat.signIn.clientId == "client");
    CHECK(pat.signIn.tenant == "example.com");
    CHECK(pat.authServer == "example.com");
    // A credential name is kept as it was, as one from before profiles.
    CHECK(pat.credential == "account-7");
    CHECK(findAccount(read, 3) == &read.accounts[1]);
    CHECK(findAccount(read, 1) == nullptr);
    CHECK(read.privacy.allows(PrMailSenderImageKind_Logo));
    CHECK_FALSE(read.privacy.allows(PrMailSenderImageKind_Photo));
    CHECK(read.privacy.remoteContent);
    REQUIRE(read.trusted.count() == 1);
    CHECK(read.trusted[0] == "bob@example.org");
    // Nothing but the file is beside the profile's data.
    CHECK(profileNames(systemFiles(), profiles).count() == 1);
    removeTree(profiles);
}

TEST_CASE("a profile whose file is not one that the build reads is not opened, and is left as it is") {
    String profiles = profilesFor("damaged");
    Profile profile;
    REQUIRE(openOnce(profiles, "Work", &profile) == PrStatus_Ok);
    String file = format("{}/profile.json", profile.directory);
    auto opens = [&](PrStringView text) {
        REQUIRE(prFileWrite(systemFiles(), file, prStringBytes(text)));
        Profile read;
        return openOnce(profiles, "Work", &read);
    };
    CHECK(opens(R"({"format": 1, "nextAccount": 1, "accounts": []})") == PrStatus_Ok);
    CHECK(opens("not json") == PrStatus_InvalidData);
    // An account whose id is not below the next one, which could give a new account its id.
    CHECK(opens(R"({"format": 1, "nextAccount": 2, "accounts": [{"id": 2, "imap": {"host": "a", "port": 993},
        "smtp": {"host": "b", "port": 465}, "signIn": "password", "credential": "x"}]})") == PrStatus_InvalidData);
    // An account without the name of its secret.
    CHECK(opens(R"({"format": 1, "nextAccount": 2, "accounts": [{"id": 1, "imap": {"host": "a", "port": 993},
        "smtp": {"host": "b", "port": 465}, "signIn": "password"}]})") == PrStatus_InvalidData);
    // The file stays as it was, for the user to look at.
    PrFileInfo info{};
    CHECK(prFileInfo(systemFiles(), file, &info));
    // Trusted senders are read in lowercase, sorted, once each.
    REQUIRE(prFileWrite(systemFiles(), file, prStringBytes(R"({"format": 1, "nextAccount": 1, "accounts": [],
        "trusted": ["Zed@Example.org", "ann@example.org", "ANN@example.org"]})")));
    Profile read;
    REQUIRE(openOnce(profiles, "Work", &read) == PrStatus_Ok);
    REQUIRE(read.trusted.count() == 2);
    CHECK(read.trusted[0] == "ann@example.org");
    CHECK(read.trusted[1] == "zed@example.org");
    removeTree(profiles);
}

TEST_CASE("a profile that a later build wrote opens, and saving it keeps what this build does not read") {
    String profiles = profilesFor("later");
    Profile profile;
    REQUIRE(openOnce(profiles, "Work", &profile) == PrStatus_Ok);
    String file = format("{}/profile.json", profile.directory);
    // A later build added members at every level, and an account that signs in in a way that this build does not know.
    REQUIRE(prFileWrite(systemFiles(), file, prStringBytes(R"({"format": 7, "nextAccount": 4, "theme": "dark",
        "accounts": [
            {"id": 1, "imap": {"host": "a", "port": 993, "security": "tls"}, "smtp": {"host": "b", "port": 465},
             "signIn": "password", "credential": "x", "color": [1, 2, {"z": null}]},
            {"id": 2, "imap": {"host": "c", "port": 993}, "smtp": {"host": "d", "port": 465}, "signIn": "passkey",
             "credential": "y"},
            {"id": 3, "imap": {"host": "e", "port": 993}, "smtp": {"host": "f", "port": 465}, "signIn": "microsoft",
             "credential": "z"}],
        "privacy": {"senderLogos": true, "trackers": "block"}})")));
    Profile read;
    REQUIRE(openOnce(profiles, "Work", &read) == PrStatus_Ok);
    REQUIRE(read.accounts.count() == 2);
    CHECK(read.accounts[0].id == 1);
    CHECK(read.accounts[1].id == 3);
    REQUIRE(read.keptAccounts.count() == 1);
    CHECK(read.keptAccounts[0].id == 2);
    CHECK(read.privacy.allows(PrMailSenderImageKind_Logo));
    // Saved as this build saves it, the file holds what it held: read again, it is the same.
    REQUIRE(writeProfile(read));
    Profile again;
    REQUIRE(openOnce(profiles, "Work", &again) == PrStatus_Ok);
    REQUIRE(again.accounts.count() == 2);
    REQUIRE(again.keptAccounts.count() == 1);
    // The file holds what this build does not read, at every level, and the format that every build reads.
    const PrBlob* blob = prFileOpen(systemFiles(), file);
    REQUIRE(blob != nullptr);
    PrStringView text = prStringFromBytes(prBlobBytes(blob));
    CHECK(prStringContains(text, R"("format": 1,)"));
    CHECK(prStringContains(text, R"("theme": "dark")"));
    CHECK(prStringContains(text, R"("security": "tls")"));
    CHECK(prStringContains(text, R"("color": [)"));
    CHECK(prStringContains(text, R"("signIn": "passkey")"));
    CHECK(prStringContains(text, R"("credential": "y")"));
    CHECK(prStringContains(text, R"("trackers": "block")"));
    prBlobRelease(blob);
    removeTree(profiles);
}

TEST_CASE("a profile kept in memory saves nothing, and a name that cannot name a profile opens none") {
    Profile memory{.name = "test"};
    CHECK(writeProfile(memory));
    // Each new secret has a name that none had before, even of the same account.
    CHECK(newCredential(memory, 5) == "test/account-5.1");
    CHECK(newCredential(memory, 5) == "test/account-5.2");
    String profiles = profilesFor("names");
    Profile profile;
    CHECK(openOnce(profiles, "../escape", &profile) == PrStatus_NotAllowed);
    CHECK(profileNames(systemFiles(), profiles).isEmpty());
}

TEST_CASE("a profile that one Courier holds does not open in another until it is closed") {
    String profiles = profilesFor("held");
    PrFileHandle* held = nullptr;
    Profile profile;
    REQUIRE(openProfile(systemFiles(), profiles, "Personal", &held, &profile) == PrStatus_Ok);
    REQUIRE(held != nullptr);
    PrFileHandle* other = nullptr;
    Profile read;
    CHECK(openProfile(systemFiles(), profiles, "Personal", &other, &read) == PrStatus_InvalidState);
    CHECK(other == nullptr);
    prFileHandleClose(held);
    CHECK(openOnce(profiles, "Personal", &read) == PrStatus_Ok);
    removeTree(profiles);
}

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
    CHECK_FALSE(profileNameValid("a:b"));
    CHECK_FALSE(profileNameValid("caf\xC3\xA9"));
    // A name that Windows keeps for a device names no file there.
    CHECK_FALSE(profileNameValid("con"));
    CHECK_FALSE(profileNameValid("COM1"));
    CHECK(profileNameValid("COM10"));
    CHECK(profileNameValid("console"));
}

TEST_CASE("profiles are the directories that a profile can be named by, and open under one spelling of their name") {
    String profiles = profilesFor("names");
    // A profiles directory that does not exist yet holds none.
    CHECK(profileNames(systemFiles(), profiles).isEmpty());
    Profile work;
    REQUIRE(openOnce(profiles, "Work", &work) == PrStatus_Ok);
    CHECK(work.directory == format("{}/Work", profiles));
    CHECK(work.name == "Work");
    // Opening it again, in any case, opens the one that exists.
    Profile again;
    REQUIRE(openOnce(profiles, "WORK", &again) == PrStatus_Ok);
    CHECK(again.directory == work.directory);
    CHECK(again.name == "Work");
    REQUIRE(openOnce(profiles, "test", &again) == PrStatus_Ok);
    // Files, and directories that no profile could be named by, are not profiles. The names are in byte order.
    REQUIRE(prFileWrite(systemFiles(), format("{}/notes", profiles), PrByteView{}));
    REQUIRE(prFileDirectoryCreate(systemFiles(), format("{}/.hidden", profiles), PrFileDirectoryMode_Private));
    Array<String> names = profileNames(systemFiles(), profiles);
    REQUIRE(names.count() == 2);
    CHECK(names[0] == "Work");
    CHECK(names[1] == "test");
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
        Profile profile;
        PrStatus status = PrStatus_Io;
        PrMutex mutex;
        bool done = false;
    } racer{.profiles = profiles};
    prMutexInit(&racer.mutex);
    PrThread thread{};
    prThreadStart(&thread, [](void* PR_NULLABLE context) {
        Racer& r = *static_cast<Racer*>(context);
        r.status = openOnce(r.profiles, "Work", &r.profile);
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
    REQUIRE(racer.status == PrStatus_Ok);
    CHECK(racer.profile.name == "work");
    Array<String> names = profileNames(systemFiles(), profiles);
    REQUIRE(names.count() == 1);
    CHECK(names[0] == "work");
    removeTree(profiles);
}

TEST_CASE("Courier's profiles are in the user's data directory") {
    String data = String::adopt(prFileLocationPath(systemFiles(), PrFileLocation_Data));
    String profiles = profilesDirectory(systemFiles());
    if (!data.isEmpty())
        CHECK(profiles == format("{}/courier/profiles", data));
    else
        CHECK(profiles.isEmpty());
}
