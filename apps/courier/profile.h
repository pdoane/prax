// Courier's profiles. A profile holds what Courier keeps for one use of it, such as a person's own mail or a test's, in
// a directory of its own among Courier's profiles (profilesDirectory), which holds nothing else that is named as a
// profile:
//
// - profile.json: the accounts and the settings, which the user made and no server gives back. Courier rewrites it
//   whole on each change, durably (prFileWriteDurable), so that a crash or a power loss leaves either the change or
//   what came before it. Every build of Courier, earlier or later, reads it: it changes only by gaining members, which
//   a build that does not know them keeps as they are when it rewrites the file.
// - store: the mail store (pr/mail_store.h), which holds what the accounts' servers give back, and the handoffs.
// - senders: the cache of senders' images.
//
// The store and the cache are only as lasting as the build that wrote them: a build that cannot read them starts them
// empty, and the accounts download their mail again.
// - profile.lock: the file whose lock the process that has the profile open holds, until it closes the profile or exits
//   for any reason, so that no other opens it meanwhile, in that process or another. Two Courier processes never use
//   one profile's data at once, as each would send to a server what the data holds.
//
// The secrets of the accounts are in the platform's credential store, each under a name that the profile records with
// its account, so that two profiles never share one.

#pragma once

#include "pr/array.h"
#include "pr/file.h"
#include "pr/mail_sender_images.h"
#include "pr/mail_session.h"
#include "pr/status.h"
#include "pr/string.h"
#include "pr/string_view.h"

#include "apps/courier/account.h"

PR_ASSUME_NONNULL_BEGIN

namespace courier {

using namespace pr;

// The user's privacy settings: which sender images Courier may look up (pr/mail_sender_images.h), and whether all mail
// loads remote content. Otherwise a message's remote content loads if its sender is trusted (trustSender) and the
// account's trusted server verified that the sender's domain sent it, which is all that mail proves of who sent it.
// Everything is off until the user turns it on.
struct Privacy {
    // The kinds of sender image to look up: people's photos from Gravatar, and brand logos from their domains' BIMI
    // records.
    PrMailSenderImageKindFlags images = 0;
    bool remoteContent = false;         // load remote content in all mail

    bool allows(PrMailSenderImageKind kind) const { return (images & (1u << kind)) != 0; }
};

// A member of an object in profile.json that this build does not read, which it writes back as it was: its key and the
// JSON text of its value.
struct KeptMember {
    String key;
    String json;
};

// An account in profile.json that this build cannot use, as one that signs in in a way that a later build added. It is
// neither shown nor started, and is written back as it was.
struct KeptAccount {
    PrMailAccountId id = 0;
    String json;
};

// An account: its servers and identity, how it signs in, and the name of its secret in the credential store.
struct Account {
    PrMailAccountId id = 0;
    String name;                    // the sender's display name, or empty
    String address;
    String username;
    String imapHost;
    uint16_t imapPort = 0;
    String smtpHost;
    uint16_t smtpPort = 0;
    SignIn signIn;
    String authServer;              // the domain of the servers whose Authentication-Results it trusts, or empty for
                                    // its provider's (prMailTrustedAuthServer)
    String credential;              // the name of its secret in the credential store
    Array<KeptMember> kept;         // the members of its record that this build does not read (KeptMember)
    Array<KeptMember> imapKept;     // and of its servers' records
    Array<KeptMember> smtpKept;

    // Returns the account as lib/mail describes it, whose views remain valid as long as this object.
    PrMailAccount mailAccount() const;
};

// A profile's accounts and settings, and where it keeps them.
struct Profile {
    String name;
    PrFileSystem* PR_NULLABLE fs;    // the file system of `directory`
    String directory;                // where its files are, or empty for a profile kept only in memory, as a test's
    Array<Account> accounts;         // in order of their ids
    PrMailAccountId nextAccount = 1; // the id of the next account added, which no account had before
    uint32_t nextSecret = 1;         // the number of the next secret kept, which names it (newCredential)
    Privacy privacy;
    Array<String> trusted;           // the senders whose mail loads remote content, as lowercase addresses, sorted
    Array<KeptAccount> keptAccounts; // in order of their ids
    Array<KeptMember> kept;          // the members of the profile's record that this build does not read (KeptMember)
    Array<KeptMember> privacyKept;   // and of its privacy settings' record
};

// The most bytes in a profile's name.
constexpr uint32_t kProfileNameMax = 64;

// Returns true if `name` can name a profile: 1 to kProfileNameMax ASCII letters, digits, spaces, '-' and '_', neither
// starting nor ending with a space, that names no device on Windows (prFilePathNameIsDevice). Such a name is a valid
// file name on every platform.
bool profileNameValid(PrStringView name);

// Returns the directory on `fs` that holds Courier's profiles, courier/profiles in the user's data directory
// (PrFileLocation_Data), or the empty string if `fs` has no data directory.
String profilesDirectory(PrFileSystem* fs);

// Returns the names of the profiles in the profiles directory `profiles` of `fs`, in the order of their bytes: its
// directories that a profile can be named by. A directory that does not exist holds none.
Array<String> profileNames(PrFileSystem* fs, PrStringView profiles);

// Opens the profile named `name` in the profiles directory `profiles` of `fs`, which must outlive it, creating its
// directory, which only the user can read, and the profile in it, empty, if there is none, and holds it: sets `*held`
// to its lock file, locked, which the caller closes once it is done with the profile's data, and reads it into `*out`.
// Names that differ only in ASCII case name one profile, as they do on a file system that ignores case, so a profile
// that exists under another case opens under its own. Opening waits only for another opening in `profiles` to find or
// make its profile, never for a profile's holder. Returns Ok, NotAllowed if the name cannot name a profile,
// InvalidState if another holds the profile, as another Courier that has it open, InvalidData if its file cannot be
// read as a profile, or Io if it cannot be read, made or locked. On failure, `*held` is null.
PrStatus openProfile(PrFileSystem* fs, PrStringView profiles, PrStringView name, PrFileHandle* PR_NULLABLE* PR_NONNULL held,
    Profile* out);

// Reads the profile in `directory` of `fs`, which must outlive it, into `*out`. Returns Ok, NotFound if the directory
// holds no profile, InvalidData if its file cannot be read as a profile, or Io if it cannot be read.
PrStatus readProfile(PrFileSystem* fs, PrStringView directory, Profile* out);

// Writes `profile` to its directory, durably, in place of what was there. Returns true without writing anything for a
// profile kept only in memory, and false if the file cannot be written.
bool writeProfile(const Profile& profile);

// Returns the profile's account `id`, or null if it has none.
const Account* PR_NULLABLE findAccount(const Profile& profile, PrMailAccountId id);
Account* PR_NULLABLE findAccount(Profile& profile, PrMailAccountId id);

// Returns the directory of the profile's mail store, and of its cache of senders' images.
String storePathOf(const Profile& profile);
String senderCachePathOf(const Profile& profile);

// Returns a name in the credential store for a new secret of the profile's account `id`, which no secret had before,
// and advances the profile past it. An account that replaces its secret keeps the new one under a new name, which the
// profile names once it is saved, so that the account's saved settings and its secret change together.
String newCredential(Profile& profile, PrMailAccountId id);

} // namespace courier

PR_ASSUME_NONNULL_END
