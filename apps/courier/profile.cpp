// Courier's profiles (profile.h).

#include "apps/courier/profile.h"

#include "pr/ascii.h"
#include "pr/blob.h"
#include "pr/file.h"
#include "pr/file_path.h"
#include "pr/json.h"
#include "pr/raw_string.h"
#include "pr/sort.h"
#include "pr/span.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

namespace courier {

namespace {

// The name of a profile's file of accounts and settings, and the format that it records. The format is always 1: the
// file changes only by gaining members, which every build reads past and keeps (KeptMember), and builds that predate
// that rule read no other number.
constexpr PrStringView kProfileFile = "profile.json";
constexpr uint32_t kProfileFormat = 1;

// The members that this build reads, of the profile's record, an account's, a server's and the privacy settings'.
constexpr PrStringView kProfileMembers[] = {"format", "nextAccount", "nextSecret", "accounts", "privacy", "trusted"};
constexpr PrStringView kAccountMembers[] = {
    "id", "name", "address", "username", "imap", "smtp", "signIn", "clientId",
    "tenant", "authServer", "credential",
};
constexpr PrStringView kServerMembers[] = {"host", "port"};
constexpr PrStringView kPrivacyMembers[] = {"senderPhotos", "senderLogos", "remoteContent"};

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

// Finds or makes the profile `name` in `profiles`, and locks its lock file: sets `*lock` to it, and `out`'s directory
// and name to the profile's, as its directory spells it (openProfile).
PrStatus holdProfile(PrFileSystem* fs, PrStringView profiles, PrStringView name, PrFileHandle* PR_NULLABLE* PR_NONNULL lock,
        Profile* out) {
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
    String directory = pathIn(profiles, spelled);
    bool made = exists || prFileDirectoryCreateWithSync(fs, directory, PrFileDirectoryMode_Private);
    prFileHandleClose(opening);
    if (!made)
        return PrStatus_Io;
    status = prFileHandleOpen(fs, pathIn(directory, kLockFile), PrFileAccess_Create, lock);
    if (status != PrStatus_Ok)
        return PrStatus_Io;
    status = prFileHandleLock(*lock, PrFileLock_Exclusive, false);
    if (status != PrStatus_Ok) {
        prFileHandleClose(*lock);
        *lock = nullptr;
        // Only a holder elsewhere is InvalidState: a file system that cannot lock fails as any other.
        return status == PrStatus_InvalidState ? status : PrStatus_Io;
    }
    out->name = static_cast<String&&>(spelled);
    out->directory = static_cast<String&&>(directory);
    return PrStatus_Ok;
}

String stringOf(const PrJson* document, PrJsonValueIndex object, PrStringView key) {
    PrJsonValueIndex member = prJsonMember(document, object, key);
    if (member == kPrJsonMissing || prJsonKind(document, member) != PrJsonKind_String)
        return {};
    return String(prJsonString(document, member));
}

double numberOf(const PrJson* document, PrJsonValueIndex object, PrStringView key) {
    PrJsonValueIndex member = prJsonMember(document, object, key);
    return member == kPrJsonMissing ? 0 : prJsonNumber(document, member, 0);
}

bool boolOf(const PrJson* document, PrJsonValueIndex object, PrStringView key) {
    PrJsonValueIndex member = prJsonMember(document, object, key);
    return member != kPrJsonMissing && prJsonKind(document, member) == PrJsonKind_True;
}

// Returns `value` if it is a whole number from 0 through `most`, and otherwise `most` + 1.
uint64_t wholeUpTo(double value, uint64_t most) {
    if (!(value >= 0) || value > double(most) || double(uint64_t(value)) != value)
        return most + 1;
    return uint64_t(value);
}

// Returns the members of the object at `object` in `document`, which was read from `text`, whose keys are not among
// `known`. Returns none if `object` is not an object.
template <size_t N>
Array<KeptMember> keptOf(PrStringView text, const PrJson* document, PrJsonValueIndex object,
        const PrStringView (&known)[N]) {
    Array<KeptMember> kept;
    if (object == kPrJsonMissing || prJsonKind(document, object) != PrJsonKind_Object)
        return kept;
    for (PrJsonValueIndex key = prJsonFirst(document, object); key != kPrJsonMissing;
            key = prJsonAfter(document, object, key)) {
        PrStringView name = prJsonString(document, key);
        bool read = false;
        for (PrStringView member : known)
            read = read || name == member;
        if (read)
            continue;
        PrJsonSpan value = prJsonSource(document, key + 1);
        kept.push(KeptMember{.key = String(name), .json = String(prStringSlice(text, value.offset, value.size))});
    }
    return kept;
}

// Writes the members `kept` into the object that `writer` has open, with `scratch` to read each.
void writeKept(PrJsonWriter* writer, PrJson* scratch, const Array<KeptMember>& kept) {
    for (const KeptMember& member : kept) {
        if (!prJsonParse(scratch, member.json, nullptr))
            continue;
        prJsonWriterKey(writer, member.key);
        prJsonWriterValue(writer, scratch, 0);
    }
}

// Reads a server, {"host": ..., "port": ...}, into `*host` and `*port`, and its other members into `*kept`. Returns
// false if the port is not a port.
bool readServer(PrStringView text, const PrJson* document, PrJsonValueIndex object, PrStringView key, String* host,
        uint16_t* port, Array<KeptMember>* kept) {
    PrJsonValueIndex server = prJsonMember(document, object, key);
    if (server == kPrJsonMissing || prJsonKind(document, server) != PrJsonKind_Object)
        return false;
    *kept = keptOf(text, document, server, kServerMembers);
    *host = stringOf(document, server, "host");
    uint64_t number = wholeUpTo(numberOf(document, server, "port"), 0xffff);
    *port = uint16_t(number);
    return number <= 0xffff;
}

// Reads the profile in `text` into `*out`, whose name and directory are set. Returns false if it is not a profile.
bool parseProfile(PrStringView text, Profile* out) {
    PrJson* document = prJsonCreate();
    bool read = prJsonParse(document, text, nullptr) && prJsonKind(document, 0) == PrJsonKind_Object;
    if (read)
        out->kept = keptOf(text, document, 0, kProfileMembers);
    uint64_t next = read ? wholeUpTo(numberOf(document, 0, "nextAccount"), 0xffffffffu) : 0;
    read = read && next >= 1 && next <= 0xffffffffu;
    out->nextAccount = PrMailAccountId(next);
    // A profile that never replaced a secret may not say which comes next; the names it holds are of another form.
    uint64_t nextSecret = read ? wholeUpTo(numberOf(document, 0, "nextSecret"), 0xffffffffu) : 0;
    out->nextSecret = nextSecret == 0 ? 1 : uint32_t(nextSecret);
    PrJsonValueIndex accounts = read ? prJsonMember(document, 0, "accounts") : kPrJsonMissing;
    read = read && accounts != kPrJsonMissing && prJsonKind(document, accounts) == PrJsonKind_Array;
    uint64_t lastId = 0;
    for (uint32_t i = 0; read && i < prJsonCount(document, accounts); ++i) {
        PrJsonValueIndex record = prJsonElement(document, accounts, i);
        read = prJsonKind(document, record) == PrJsonKind_Object;
        if (!read)
            break;
        Account account;
        uint64_t id = wholeUpTo(numberOf(document, record, "id"), 0xffffffffu);
        // Ids are never reused, so each is below the next one, and the accounts are in their order.
        read = id >= 1 && id < out->nextAccount && lastId < id;
        lastId = id;
        account.id = PrMailAccountId(id);
        // An account that signs in in a way that this build does not know is one that it cannot use, and keeps.
        String by = stringOf(document, record, "signIn");
        if (read && by != "password" && by != "microsoft") {
            PrJsonSpan source = prJsonSource(document, record);
            out->keptAccounts.push(KeptAccount{
                .id = account.id,
                .json = String(prStringSlice(text, source.offset, source.size)),
            });
            continue;
        }
        account.kept = keptOf(text, document, record, kAccountMembers);
        account.name = stringOf(document, record, "name");
        account.address = stringOf(document, record, "address");
        account.username = stringOf(document, record, "username");
        read = read &&
            readServer(text, document, record, "imap", &account.imapHost, &account.imapPort, &account.imapKept);
        read = read &&
            readServer(text, document, record, "smtp", &account.smtpHost, &account.smtpPort, &account.smtpKept);
        account.signIn.by = by == "microsoft" ? PrMailSignIn_Token : PrMailSignIn_Password;
        account.signIn.clientId = stringOf(document, record, "clientId");
        account.signIn.tenant = stringOf(document, record, "tenant");
        account.authServer = stringOf(document, record, "authServer");
        account.credential = stringOf(document, record, "credential");
        read = read && !account.credential.isEmpty();
        out->accounts.push(static_cast<Account&&>(account));
    }
    PrJsonValueIndex privacy = read ? prJsonMember(document, 0, "privacy") : kPrJsonMissing;
    if (privacy != kPrJsonMissing && prJsonKind(document, privacy) == PrJsonKind_Object) {
        out->privacyKept = keptOf(text, document, privacy, kPrivacyMembers);
        if (boolOf(document, privacy, "senderPhotos"))
            out->privacy.images |= PrMailSenderImageKindFlag_Photo;
        if (boolOf(document, privacy, "senderLogos"))
            out->privacy.images |= PrMailSenderImageKindFlag_Logo;
        out->privacy.remoteContent = boolOf(document, privacy, "remoteContent");
    }
    PrJsonValueIndex trusted = read ? prJsonMember(document, 0, "trusted") : kPrJsonMissing;
    if (trusted != kPrJsonMissing && prJsonKind(document, trusted) == PrJsonKind_Array) {
        for (uint32_t i = 0; i < prJsonCount(document, trusted); ++i) {
            PrJsonValueIndex address = prJsonElement(document, trusted, i);
            if (prJsonKind(document, address) != PrJsonKind_String)
                continue;
            String lower;
            for (char c : prJsonString(document, address))
                lower.append(prAsciiLower(c));
            out->trusted.push(static_cast<String&&>(lower));
        }
        // The list is kept sorted, without duplicates, whatever the file holds.
        sortItems(out->trusted.span(), [](const String& a, const String& b) { return prStringCompare(a.view(), b.view()) < 0; });
        for (uint32_t i = 1; i < out->trusted.count();) {
            if (out->trusted[i] == out->trusted[i - 1])
                out->trusted.erase(i);
            else
                ++i;
        }
    }
    prJsonDestroy(document);
    return read;
}

void writeServer(PrJsonWriter* writer, PrJson* scratch, PrStringView key, PrStringView host, uint16_t port,
        const Array<KeptMember>& kept) {
    prJsonWriterKey(writer, key);
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "host");
    prJsonWriterString(writer, host);
    prJsonWriterKey(writer, "port");
    prJsonWriterNumber(writer, port);
    writeKept(writer, scratch, kept);
    prJsonWriterEndObject(writer);
}

void writeAccount(PrJsonWriter* writer, PrJson* scratch, const Account& account) {
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "id");
    prJsonWriterNumber(writer, account.id);
    prJsonWriterKey(writer, "name");
    prJsonWriterString(writer, account.name);
    prJsonWriterKey(writer, "address");
    prJsonWriterString(writer, account.address);
    prJsonWriterKey(writer, "username");
    prJsonWriterString(writer, account.username);
    writeServer(writer, scratch, "imap", account.imapHost, account.imapPort, account.imapKept);
    writeServer(writer, scratch, "smtp", account.smtpHost, account.smtpPort, account.smtpKept);
    prJsonWriterKey(writer, "signIn");
    prJsonWriterString(writer, account.signIn.by == PrMailSignIn_Token ? "microsoft" : "password");
    prJsonWriterKey(writer, "clientId");
    prJsonWriterString(writer, account.signIn.clientId);
    prJsonWriterKey(writer, "tenant");
    prJsonWriterString(writer, account.signIn.tenant);
    prJsonWriterKey(writer, "authServer");
    prJsonWriterString(writer, account.authServer);
    prJsonWriterKey(writer, "credential");
    prJsonWriterString(writer, account.credential);
    writeKept(writer, scratch, account.kept);
    prJsonWriterEndObject(writer);
}

} // namespace

PrMailAccount Account::mailAccount() const {
    return PrMailAccount{
        .id = id,
        .name = name,
        .address = address,
        .username = username,
        .imap = {.host = imapHost, .port = imapPort},
        .smtp = {.host = smtpHost, .port = smtpPort},
    };
}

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
    return data.isEmpty() ? String() : pathIn(pathIn(data, "courier"), "profiles");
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

PrStatus openProfile(PrFileSystem* fs, PrStringView profiles, PrStringView name, PrFileHandle* PR_NULLABLE* PR_NONNULL held,
        Profile* out) {
    *out = Profile{};
    *held = nullptr;
    PrStatus status = holdProfile(fs, profiles, name, held, out);
    if (status != PrStatus_Ok)
        return status;
    // A profile's directory without its file, as one that was just made, is a new profile.
    String directory = static_cast<String&&>(out->directory);
    String spelled = static_cast<String&&>(out->name);
    status = readProfile(fs, directory, out);
    if (status == PrStatus_NotFound) {
        *out = Profile{.name = spelled, .fs = fs, .directory = directory};
        status = writeProfile(*out) ? PrStatus_Ok : PrStatus_Io;
    }
    if (status != PrStatus_Ok) {
        prFileHandleClose(*held);
        *held = nullptr;
    }
    return status;
}

PrStatus readProfile(PrFileSystem* fs, PrStringView directory, Profile* out) {
    *out = Profile{.name = String(prFilePathName(directory)), .fs = fs, .directory = String(directory)};
    String path = pathIn(directory, kProfileFile);
    const PrBlob* blob = prFileOpen(fs, path);
    if (blob == nullptr) {
        PrFileInfo info{};
        return prFileInfo(fs, path, &info) ? PrStatus_Io : PrStatus_NotFound;
    }
    bool read = parseProfile(prStringFromBytes(prBlobBytes(blob)), out);
    prBlobRelease(blob);
    if (!read) {
        String name = static_cast<String&&>(out->name);
        *out = Profile{.name = static_cast<String&&>(name), .fs = fs, .directory = String(directory)};
        return PrStatus_InvalidData;
    }
    return PrStatus_Ok;
}

bool writeProfile(const Profile& profile) {
    if (profile.directory.isEmpty())
        return true;
    PrJsonWriter* writer = prJsonWriterCreate();
    PrJson* scratch = prJsonCreate();
    prJsonWriterSetIndent(writer, "  ");
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "format");
    prJsonWriterNumber(writer, kProfileFormat);
    prJsonWriterKey(writer, "nextAccount");
    prJsonWriterNumber(writer, profile.nextAccount);
    prJsonWriterKey(writer, "nextSecret");
    prJsonWriterNumber(writer, profile.nextSecret);
    prJsonWriterKey(writer, "accounts");
    prJsonWriterBeginArray(writer);
    // The accounts that this build uses and those that it keeps, together in order of their ids.
    uint32_t used = 0;
    uint32_t kept = 0;
    while (used < profile.accounts.count() || kept < profile.keptAccounts.count()) {
        bool keptNext = kept < profile.keptAccounts.count() &&
            (used == profile.accounts.count() || profile.keptAccounts[kept].id < profile.accounts[used].id);
        if (keptNext && prJsonParse(scratch, profile.keptAccounts[kept].json, nullptr))
            prJsonWriterValue(writer, scratch, 0);
        if (keptNext)
            ++kept;
        else
            writeAccount(writer, scratch, profile.accounts[used++]);
    }
    prJsonWriterEndArray(writer);
    prJsonWriterKey(writer, "privacy");
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "senderPhotos");
    prJsonWriterBool(writer, profile.privacy.allows(PrMailSenderImageKind_Photo));
    prJsonWriterKey(writer, "senderLogos");
    prJsonWriterBool(writer, profile.privacy.allows(PrMailSenderImageKind_Logo));
    prJsonWriterKey(writer, "remoteContent");
    prJsonWriterBool(writer, profile.privacy.remoteContent);
    writeKept(writer, scratch, profile.privacyKept);
    prJsonWriterEndObject(writer);
    prJsonWriterKey(writer, "trusted");
    prJsonWriterBeginArray(writer);
    for (const String& address : profile.trusted)
        prJsonWriterString(writer, address);
    prJsonWriterEndArray(writer);
    writeKept(writer, scratch, profile.kept);
    prJsonWriterEndObject(writer);
    String path = pathIn(profile.directory, kProfileFile);
    bool written = prFileWriteDurable(profile.fs, path, prStringBytes(prJsonWriterText(writer)));
    prJsonWriterDestroy(writer);
    prJsonDestroy(scratch);
    return written;
}

const Account* PR_NULLABLE findAccount(const Profile& profile, PrMailAccountId id) {
    for (const Account& account : profile.accounts) {
        if (account.id == id)
            return &account;
    }
    return nullptr;
}

Account* PR_NULLABLE findAccount(Profile& profile, PrMailAccountId id) {
    return const_cast<Account*>(findAccount(static_cast<const Profile&>(profile), id));
}

String storePathOf(const Profile& profile) {
    return pathIn(profile.directory, "store");
}

String senderCachePathOf(const Profile& profile) {
    return pathIn(profile.directory, "senders");
}

String newCredential(Profile& profile, PrMailAccountId id) {
    return format("{}/account-{}.{}", profile.name, id, profile.nextSecret++);
}

} // namespace courier
