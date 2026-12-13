// Courier's settings: the accounts, their sign-in, the privacy settings and the senders that the user trusts.

#pragma once

#include "apps/courier/courier.h"

PR_ASSUME_NONNULL_BEGIN

namespace courier {

// Builds the settings dialog, which `trigger` opens: the account list, with a form beside it that edits the selected
// account, and the privacy settings.
void buildSettings(Courier& c, PrLayoutNode trigger);

// The servers that an account uses where the settings form leaves them empty, as the mail library has them for the
// form's address, IMAP server and sign-in (prMailAccountServers).
struct FormDefaults {
    String imapHost;
    uint16_t imapPort = 993;
    String smtpHost;
    uint16_t smtpPort = 465;
    String authServer;                  // empty if no server is trusted
};
FormDefaults formDefaults(const AccountForm& form);

// Loads `account` into the settings form, or a new account if `account` is zero, and opens the settings.
void editAccount(Courier& c, PrMailAccountId account);

// Edits `account` in the settings, or a new account if it is zero, as the user chooses it in their list, unless the
// form edits it already: what the user entered in the form, and a sign-in that they have not saved, stay.
void chooseSettingsAccount(Courier& c, PrMailAccountId account);

// Opens the settings: on the form that they closed with, if it edits the shown account or holds a new account that the
// user began, and otherwise on the shown account (editAccount).
void openSettings(Courier& c);

// Saves the settings form: adds or replaces the account record, stores the password, and restarts the account's
// session. If no account was shown, shows the new one. Returns false, and sets the form's error, if a field is missing
// or invalid, or if the store or the credential store cannot save it.
bool saveAccount(Courier& c);

// Signs the settings form in with Microsoft. The owner shows a code to enter on Microsoft's page, and the form keeps
// the refresh token from the sign-in, which saving stores.
void signInAccount(Courier& c);

// Applies an event from the owner's sign-in to the settings form.
void applySignIn(Courier& c, const SignInNotice& notice);

// Returns what removing `account` deletes, which the settings say before the user confirms it: its mail here, and the
// count of its handoffs, which have not reached a server and are lost with it.
String removalText(Courier& c, PrMailAccountId account);

// Stops `account`'s session and removes the account with its mail. If it was shown, shows another account.
void removeAccount(Courier& c, PrMailAccountId account);

// Saves `profile` as the profile in place of the one that the interface shows. Returns false, and changes neither, if
// it cannot be written.
bool saveProfile(Courier& c, Profile&& profile);

// Drops the mail of the accounts that the store holds and the profile does not. Returns false if the store cannot be
// written, which leaves that mail for a later call.
bool keepAccountsMail(Courier& c);

// Sets the user's privacy settings, and saves them. Returns false if the profile cannot be written.
bool setPrivacy(Courier& c, Privacy privacy);

// Sets whether sender `address` is trusted, so that their mail loads remote content, and saves it. Returns false if the
// profile cannot be written.
bool trustSender(Courier& c, PrStringView address, SenderTrust trust);

} // namespace courier

PR_ASSUME_NONNULL_END
