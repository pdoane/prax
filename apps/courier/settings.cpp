// Courier's settings: the accounts, their sign-in, the privacy settings and the senders that the user trusts.

#include "apps/courier/settings.h"

#include "pr/ascii.h"
#include "pr/hash.h"
#include "pr/integer.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_image.h"
#include "pr/kit_input.h"
#include "pr/kit_menu.h"
#include "pr/kit_panel.h"
#include "pr/kit_text.h"
#include "pr/layout_tree.h"
#include "pr/mail_provider.h"
#include "pr/sort.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "apps/courier/format.h"
#include "apps/courier/message_list.h"
#include "apps/courier/problems.h"
#include "apps/courier/reader.h"

namespace courier {

namespace {

// Removes `account`'s secret under `credential` from the credential store, which no account names now, and tells the
// user of one that stays there, which they may remove themselves.
void dropSecret(Courier& c, PrMailAccountId account, PrStringView credential) {
    if (!c.forgetSecret || c.forgetSecret(credential))
        return;
    reportProblem(c, account, "removing a secret", format("the credential store keeps the secret that Courier no "
        "longer uses, under the service \"{}\" and the account \"{}\", which you may remove", kCredentialService,
        credential), ProblemSource_User);
}

// The settings dialog's account choice when the user chose no row: the form keeps its current account. Zero is the row
// that adds an account.
constexpr PrMailAccountId kNoAccountChosen = 0xffffffffu;

// Builds an account form row: a field that shows `text`. Returns true, with the edited text in `*changed`, if the user
// changed it.
bool buildFormField(Courier& c, PrLayoutNode form, PrStringView label, PrStringView text, PrStringView placeholder,
        PrAppTextInputKind kind, PrStringView* changed) {
    PrLayoutNode row = prKitInspectorRow(c.kit, form, {.key = prHashString(label, 0), .label = label}, {});
    PrKitTextField field{.text = text, .placeholder = placeholder, .inputKind = kind};
    PrLayoutNode edited = prKitTextField(c.kit, row, field, {});
    return prKitTextChanged(c.kit, edited, changed);
}

// Builds an account form row: a field that edits `text`.
void buildFormField(Courier& c, PrLayoutNode form, PrStringView label, String& text, PrStringView placeholder,
        PrAppTextInputKind kind = PrAppTextInputKind_Text) {
    PrStringView changed{};
    if (buildFormField(c, form, label, text, placeholder, kind, &changed))
        text = changed;
}

// The privacy settings' list of cached sender images, each of which the user can remove.
void buildSenderCache(Courier& c, PrLayoutNode pane) {
    if (c.senderCache == nullptr)
        return;
    PrKitTextStyle quiet{.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted, .wrap = PrKitWrap_Wrap};
    PrLayoutNode heading = prKitBox(c.kit, pane, {}, {.direction = PrKitDirection_Row, .align = PrKitAlign_Center});
    prKitLabel(c.kit, heading, {.text = "Cached Images"}, {.role = PrKitTextRole_Heading});
    prKitSpacer(c.kit, heading, {});
    PrKitButton clear{.key = prHashString("privacy.clear", 0), .text = "Clear"};
    if (prKitActivated(c.kit, prKitButton(c.kit, heading, clear, {}))) {
        prStorageClear(c.senderCache);
        applySenderImages(c);
    }
    // List the entries in key order, which groups them by kind.
    if (c.senderCacheStale) {
        for (CachedSenderImage& entry : c.senderCacheEntries)
            prBlobSourceRelease(entry.bytes);
        c.senderCacheEntries.clear();
        for (uint32_t i = 0; i < prStorageCount(c.senderCache); ++i) {
            PrRawString key = prStorageKey(c.senderCache, i);
            CachedSenderImage entry{};
            readCached(c, String(prRawStringView(&key)), &entry);
            prRawStringReset(&key);
            if (entry.state != PrMailSenderImageState_Unknown)
                c.senderCacheEntries.push(static_cast<CachedSenderImage&&>(entry));
        }
        sortItems(c.senderCacheEntries.span(), [](const CachedSenderImage& a, const CachedSenderImage& b) {
            return prStringCompare(a.key, b.key) < 0;
        });
        c.senderCacheStale = false;
    }
    if (c.senderCacheEntries.isEmpty()) {
        prKitLabel(c.kit, pane, {.text = "The cache is empty."}, quiet);
        return;
    }
    enum {
        CacheColumn_Image,
        CacheColumn_Kind,
        CacheColumn_Subject,
        CacheColumn_Result,
        CacheColumn_Forget,
        CacheColumn_Count,
    };
    const PrKitTableColumn columns[CacheColumn_Count] = {
        {.width = 24, .align = PrKitTextAlign_Center},
        {.label = "Kind", .width = 44},
        {.label = "Sender", .width = 140, .flex = PrKitFlex_Fill, .weight = 1},
        {.label = "Result", .width = 56},
        {.width = 56, .align = PrKitTextAlign_End},
    };
    PrLayoutNode table = prKitTable(c.kit, pane, {
        .key = prHashString("privacy.cache", 0),
        .count = c.senderCacheEntries.count(),
        .columns = columns,
        .columnCount = CacheColumn_Count,
    }, {.rowHeight = 28, .place = {.height = prKitPx(180), .flex = PrKitFlex_Fixed}});
    PrKitRowWindow window = prKitListWindow(c.kit, table);
    String forgotten;
    for (uint32_t i = window.first; i < window.first + window.count && i < c.senderCacheEntries.count(); ++i) {
        const CachedSenderImage& entry = c.senderCacheEntries[i];
        PrLayoutNode row = prKitTableRow(c.kit, table, {.index = i, .item = prHashString(entry.key.view(), 0)});
        PrLayoutNode picture = prKitTableCell(c.kit, row, {.column = CacheColumn_Image});
        if (const PrTextureSource* image = cachedSource(c, entry)) {
            PrKitAvatar avatar{.key = 1, .seed = 0, .image = image};
            prKitAvatar(c.kit, picture, avatar, {.size = 20});
        }
        // A key is the kind, a colon, and the address or domain (senderImageKey).
        size_t colon = prStringFindByte(entry.key, ':');
        PrKitTextRole small = PrKitTextRole_BodySmall;
        prKitTableCell(c.kit, row, {
            .column = CacheColumn_Kind,
            .text = prStringStartsWith(entry.key, "logo:") ? "Logo" : "Photo",
            .role = small,
            .tone = PrKitTone_Muted,
        });
        PrStringView subject = prStringFrom(entry.key, colon + 1);
        prKitTableCell(c.kit, row, {.column = CacheColumn_Subject, .text = subject, .role = small});
        bool found = entry.state == PrMailSenderImageState_Present;
        PrKitTone tone = found ? PrKitTone_Primary : PrKitTone_Muted;
        prKitTableCell(c.kit, row, {.column = CacheColumn_Result, .text = found ? "Found" : "None", .role = small, .tone = tone});
        PrLayoutNode forget = prKitTableCell(c.kit, row, {.column = CacheColumn_Forget});
        PrKitButton button{.key = 1, .text = "Forget"};
        if (prKitActivated(c.kit, prKitButton(c.kit, forget, button, {.variant = PrKitButtonVariant_Link})))
            forgotten = entry.key;
    }
    if (!forgotten.isEmpty()) {
        prStorageRemove(c.senderCache, forgotten);
        applySenderImages(c);
    }
}

// The privacy settings' list of senders trusted to load remote content, each of which the user can untrust.
void buildTrustedSenders(Courier& c, PrLayoutNode pane) {
    const Array<String>& senders = c.profile.trusted;
    PrKitTextStyle quiet{.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted, .wrap = PrKitWrap_Wrap};
    if (senders.isEmpty()) {
        prKitLabel(c.kit, pane, {.text = "No sender is trusted yet. A message's bar of hidden content trusts its sender."},
            quiet);
        return;
    }
    const PrKitTableColumn columns[] = {
        {.label = "Trusted Sender", .width = 200, .flex = PrKitFlex_Fill},
        {.width = 64, .align = PrKitTextAlign_End},
    };
    float height = float(senders.count() < 5 ? senders.count() : 5) * 28 + 24;
    PrLayoutNode table = prKitTable(c.kit, pane, {
        .key = prHashString("privacy.trusted", 0),
        .count = senders.count(),
        .columns = columns,
        .columnCount = 2,
    }, {.rowHeight = 28, .place = {.height = prKitPx(height), .flex = PrKitFlex_Fixed}});
    PrKitRowWindow window = prKitListWindow(c.kit, table);
    String removed;
    for (uint32_t i = window.first; i < window.first + window.count && i < senders.count(); ++i) {
        PrLayoutNode row = prKitTableRow(c.kit, table, {.index = i, .item = prHashString(senders[i].view(), 0)});
        prKitTableCell(c.kit, row, {.column = 0, .text = senders[i], .role = PrKitTextRole_BodySmall});
        PrLayoutNode cell = prKitTableCell(c.kit, row, {.column = 1});
        PrKitButton remove{.key = 1, .text = "Remove"};
        if (prKitActivated(c.kit, prKitButton(c.kit, cell, remove, {.variant = PrKitButtonVariant_Link})))
            removed = senders[i];
    }
    if (!removed.isEmpty()) {
        if (!trustSender(c, removed, SenderTrust_Untrusted))
            reportProblem(c, 0, "Trusting a sender", "the profile could not be saved", ProblemSource_User);
        showPolicy(c);
    }
}

// The privacy settings: what Courier may load from the web and look up about senders, and what each choice reveals to
// others.
void buildPrivacy(Courier& c, PrLayoutNode body) {
    PrLayoutNode pane = prKitBox(c.kit, body, {}, {.direction = PrKitDirection_Column, .gap = kPrKitSpace3});
    Privacy privacy = c.profile.privacy;
    Privacy chosen = privacy;
    PrKitTextStyle quiet{.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted, .wrap = PrKitWrap_Wrap};
    prKitLabel(c.kit, pane, {.text = "Remote Content"}, {.role = PrKitTextRole_Heading});
    prKitLabel(c.kit, pane, {
        .text = "A message's images, styles and fonts on the web tell its sender when you read it, and from where. "
            "Courier loads them for the senders you trust, and for a message when you ask it to.",
    }, quiet);
    PrKitCheck remote{
        .key = prHashString("privacy.remote", 0),
        .value = &chosen.remoteContent,
        .label = "Load remote content in all mail",
    };
    prKitToggle(c.kit, pane, remote, {});
    buildTrustedSenders(c, pane);
    prKitLabel(c.kit, pane, {.text = "Sender Images"}, {.role = PrKitTextRole_Heading});
    prKitLabel(c.kit, pane, {
        .text = "Courier can show a picture for a sender in place of their initials. It looks "
            "up the sender of a message that you open later, in a batch at a random time, so that the lookup does not "
            "tell when you read it, and keeps what it finds for a week.",
    }, quiet);
    bool photo = privacy.allows(PrMailSenderImageKind_Photo);
    bool logo = privacy.allows(PrMailSenderImageKind_Logo);
    PrKitCheck photos{.key = prHashString("privacy.photos", 0), .value = &photo, .label = "People's photos"};
    prKitToggle(c.kit, pane, photos, {});
    prKitLabel(c.kit, pane, {.text = "From Gravatar, which learns the address of each person who writes to you."}, quiet);
    PrKitCheck logos{.key = prHashString("privacy.logos", 0), .value = &logo, .label = "Brands' logos"};
    prKitToggle(c.kit, pane, logos, {});
    prKitLabel(c.kit, pane, {
        .text = "From the brand's BIMI record, and hidden for mail that fails DMARC. DNS servers and the "
            "logo's host learn the domains that write to you.",
    }, quiet);
    // The senders waiting for the next batch, which the user can run now instead of at its random time.
    if (c.lookUpSendersNow) {
        PrLayoutNode status = prKitBox(c.kit, pane, {}, {
            .direction = PrKitDirection_Row,
            .align = PrKitAlign_Center,
            .gap = kPrKitSpace3,
        });
        String text = "No senders wait for a lookup.";
        if (c.sendersLookedUp != 0)
            text = format("Looking up {} {}.", c.sendersLookedUp, c.sendersLookedUp == 1 ? "image" : "images");
        else if (c.sendersWaiting != 0)
            text = format("{} {} for the next batch.", c.sendersWaiting, c.sendersWaiting == 1 ? "image waits" : "images wait");
        prKitLabel(c.kit, status, {.text = text}, {.role = PrKitTextRole_BodySmall});
        prKitSpacer(c.kit, status, {});
        PrKitButton now{
            .key = prHashString("privacy.now", 0),
            .text = "Look Up Now",
            .disabled = c.sendersWaiting == 0,
        };
        if (prKitActivated(c.kit, prKitButton(c.kit, status, now, {})))
            c.lookUpSendersNow();
        prKitLabel(c.kit, pane, {.text = "Looking up now tells the servers when you asked, rather than a random time."}, quiet);
    }
    buildSenderCache(c, pane);
    chosen.images = PrMailSenderImageKindFlags((photo ? PrMailSenderImageKindFlag_Photo : 0) |
        (logo ? PrMailSenderImageKindFlag_Logo : 0));
    bool changed = chosen.images != privacy.images || chosen.remoteContent != privacy.remoteContent;
    // The settings in force are those that the profile keeps, which the pane shows: settings that could not be kept
    // change nothing.
    if (changed && !setPrivacy(c, chosen)) {
        reportProblem(c, 0, "Keeping the privacy settings", "the profile could not be saved", ProblemSource_User);
    } else if (changed) {
        // Lookups that the user no longer allows are dropped before they run.
        if (c.privacyChanged)
            c.privacyChanged(chosen);
        applySenderImages(c);
        showPolicy(c);
    }
}

// Parses a port number that the user typed into `*out`, and returns false if it is invalid.
bool readPort(PrStringView text, uint16_t* out) {
    PrStringView digits = prStringTrim(text);
    uint64_t value = 0;
    if (!prU64Parse(digits.data, digits.size, &value, 10) || value == 0 || value > 0xffff)
        return false;
    *out = uint16_t(value);
    return true;
}

// Returns true if the form holds anything that the user entered for a new account, as a sign-in's refresh token.
bool formEntered(const AccountForm& form) {
    return !form.name.isEmpty() || !form.address.isEmpty() || !form.username.isEmpty() || !form.imapHost.isEmpty() ||
        !form.imapPort.isEmpty() || !form.smtpHost.isEmpty() || !form.smtpPort.isEmpty() || !form.password.isEmpty() ||
        !form.authServer.isEmpty() || !form.signIn.clientId.isEmpty() || !form.signIn.tenant.isEmpty() ||
        !form.refreshToken.isEmpty();
}

} // namespace

void buildSettings(Courier& c, PrLayoutNode trigger) {
    if (c.settingsRequested) {
        prKitSetOpen(c.kit, trigger, true);
        c.settingsRequested = false;
    }
    PrLayoutNode body = prKitDialog(c.kit, trigger, {.key = prHashString("settings", 0), .title = "Settings"}, {.width = 680});
    // A sign-in waits for the user, who no longer sees its code once the dialog closes, so it ends with the dialog.
    bool closed = body == kPrLayoutNodeNone && c.settingsShown;
    c.settingsShown = body != kPrLayoutNodeNone;
    AccountForm& signing = c.accountForm;
    if (closed && signing.signingIn) {
        signing.signingIn = false;
        signing.signInCode.clear();
        signing.signInStatus.clear();
        if (c.cancelSignIn)
            c.cancelSignIn();
    }
    if (body == kPrLayoutNodeNone)
        return;
    // The settings sections: accounts, and privacy.
    PrLayoutNode sections = prKitSegmented(c.kit, body, {.key = prHashString("settings.sections", 0)}, {});
    PrKitChoice accountsChoice{.key = 1, .label = "Accounts", .selected = !c.privacyShown};
    PrKitChoice privacyChoice{.key = 2, .label = "Privacy", .selected = c.privacyShown};
    if (prKitActivated(c.kit, prKitSegment(c.kit, sections, accountsChoice)))
        c.privacyShown = false;
    if (prKitActivated(c.kit, prKitSegment(c.kit, sections, privacyChoice)))
        c.privacyShown = true;
    if (c.privacyShown) {
        buildPrivacy(c, body);
        return;
    }
    PrLayoutNode columns = prKitBox(c.kit, body, {}, {.direction = PrKitDirection_Row, .gap = kPrKitSpace5});
    // The accounts, plus an entry for adding one.
    PrLayoutNode list = prKitBox(c.kit, columns, {}, {
        .direction = PrKitDirection_Column,
        .gap = kPrKitSpace1,
        .place = {.width = prKitPx(200), .flex = PrKitFlex_Fixed},
    });
    PrMailAccountId edit = kNoAccountChosen;
    // Each row shows an account's address, or the add entry, and selects it for editing.
    auto row = [&](PrUiKey key, PrIconKind icon, PrStringView text, bool selected) {
        PrKitBoxStyle style{
            .direction = PrKitDirection_Row,
            .align = PrKitAlign_Center,
            .gap = kPrKitSpace3,
            .padding = prKitEdgesXY(kPrKitSpace2, kPrKitSpace3),
        };
        PrLayoutNode item = prKitSelectable(c.kit, list, {.key = key, .selected = selected}, style);
        PrKitTone tone = selected ? PrKitTone_Accent : PrKitTone_Auto;
        prKitIcon(c.kit, item, {.icon = icon}, {.size = 14, .tone = tone});
        prKitLabel(c.kit, item, {.text = text}, {.tone = tone, .wrap = PrKitWrap_Ellipsis});
        return prKitActivated(c.kit, item);
    };
    for (const Account& account : c.profile.accounts) {
        bool selected = account.id == c.accountForm.id;
        if (row(prHashString("account", account.id), PrIconKind_Mail, account.address, selected))
            edit = account.id;
    }
    if (row(prHashString("account.add", 0), PrIconKind_Plus, "Add Account", c.accountForm.id == 0))
        edit = 0;

    // The form for the account being edited.
    AccountForm& form = c.accountForm;
    PrLayoutNode fields = prKitBox(c.kit, columns, {}, {
        .direction = PrKitDirection_Column,
        .gap = kPrKitSpace2,
        .place = {.width = prKitFill(), .flex = PrKitFlex_Fill},
    });
    buildFormField(c, fields, "Name", form.name, "Your name, as others see it");
    buildFormField(c, fields, "Address", form.address, "you@example.com", PrAppTextInputKind_Email);
    // An empty field shows, as a placeholder, the value that the account uses instead.
    PrStringView address = prStringTrim(form.address);
    buildFormField(c, fields, "Username", form.username, address.isEmpty() ? PrStringView{"The address"} : address);
    PrKitInspectorRow methodRow{.key = prHashString("Sign In", 0), .label = "Sign In"};
    PrLayoutNode method = prKitInspectorRow(c.kit, fields, methodRow, {});
    PrLayoutNode choices = prKitSegmented(c.kit, method, {.key = prHashString("signin", 0)}, {});
    PrKitChoice password{.key = 1, .label = "Password", .selected = form.signIn.by != PrMailSignIn_Token};
    PrKitChoice microsoft{.key = 2, .label = "Microsoft 365", .selected = form.signIn.by == PrMailSignIn_Token};
    PrLayoutNode byPassword = prKitSegment(c.kit, choices, password);
    PrLayoutNode byMicrosoft = prKitSegment(c.kit, choices, microsoft);
    if (prKitActivated(c.kit, byPassword))
        form.signIn.by = PrMailSignIn_Password;
    if (prKitActivated(c.kit, byMicrosoft))
        form.signIn.by = PrMailSignIn_Token;
    // Microsoft accounts need the application and organization IDs and a sign-in, before the server fields, which have
    // Microsoft's defaults.
    if (form.signIn.by == PrMailSignIn_Token) {
        buildFormField(c, fields, "Client ID", form.signIn.clientId, "The application's ID, from Microsoft Entra");
        buildFormField(c, fields, "Tenant", form.signIn.tenant, "Your organization's ID or domain");
        PrLayoutNode signInRow = prKitInspectorRow(c.kit, fields, {.key = prHashString("Microsoft", 0), .label = ""}, {});
        PrKitButton signIn{
            .key = prHashString("account.signin", 0),
            .text = form.signingIn ? "Cancel" : "Sign in with Microsoft",
        };
        if (prKitActivated(c.kit, prKitButton(c.kit, signInRow, signIn, {}))) {
            if (!form.signingIn) {
                signInAccount(c);
            } else {
                form.signingIn = false;
                form.signInCode.clear();
                form.signInStatus.clear();
                if (c.cancelSignIn)
                    c.cancelSignIn();
            }
        }
        // The code, and the page where the user enters it, which opens in the browser.
        if (!form.signInCode.isEmpty()) {
            PrLayoutNode prompt = prKitBox(c.kit, fields, {}, {
                .direction = PrKitDirection_Row,
                .align = PrKitAlign_Center,
                .wrap = true,
                .gap = kPrKitSpace2,
            });
            prKitLabel(c.kit, prompt, {.text = format("Enter {} at", form.signInCode)}, {.role = PrKitTextRole_Body});
            PrKitButton page{.key = prHashString("account.signin.page", 0), .text = form.signInUri};
            if (prKitActivated(c.kit, prKitButton(c.kit, prompt, page, {.variant = PrKitButtonVariant_Link})))
                openLink(c, form.signInUri);
        }
        if (!form.signInStatus.isEmpty()) {
            PrKitTextStyle quiet{.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted};
            prKitLabel(c.kit, fields, {.text = form.signInStatus}, quiet);
        }
    }
    // Each server field shows its default as its placeholder: the provider's for a provider that the address or IMAP
    // server names.
    FormDefaults defaults = formDefaults(form);
    String imapPort = format("{}", defaults.imapPort);
    String smtpPort = format("{}", defaults.smtpPort);
    PrStringView imapPlaceholder = defaults.imapHost;
    if (imapPlaceholder.isEmpty())
        imapPlaceholder = "imap.example.com";
    PrStringView smtpPlaceholder = defaults.smtpHost;
    if (smtpPlaceholder.isEmpty())
        smtpPlaceholder = "The IMAP server";
    buildFormField(c, fields, "IMAP Server", form.imapHost, imapPlaceholder, PrAppTextInputKind_Url);
    buildFormField(c, fields, "IMAP Port", form.imapPort, imapPort, PrAppTextInputKind_Number);
    buildFormField(c, fields, "SMTP Server", form.smtpHost, smtpPlaceholder, PrAppTextInputKind_Url);
    buildFormField(c, fields, "SMTP Port", form.smtpPort, smtpPort, PrAppTextInputKind_Number);
    // The servers whose checks of a sender are trusted, which decide whether a sender's logo shows.
    PrStringView authPlaceholder =
        defaults.authServer.isEmpty() ? PrStringView{"None: no sender logos"} : defaults.authServer.view();
    buildFormField(c, fields, "Checked By", form.authServer, authPlaceholder, PrAppTextInputKind_Url);
    if (form.signIn.by != PrMailSignIn_Token) {
        buildFormField(c, fields, "Password", form.password, form.id != 0 ? "Unchanged" : "",
            PrAppTextInputKind_Password);
    }
    if (!form.error.isEmpty())
        prKitLabel(c.kit, fields, {.text = form.error}, {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Danger});
    // What removal deletes, said before the user confirms it: what Courier keeps of the account here, and the messages
    // that the store holds for it because they have not reached a server yet, which no server gives back.
    if (form.id != 0 && form.confirmingRemoval) {
        prKitLabel(c.kit, fields, {.text = removalText(c, form.id)},
            {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Danger, .wrap = PrKitWrap_Wrap});
    }
    PrLayoutNode footer = prKitDialogFooter(c.kit, body);
    bool remove = false;
    if (form.id != 0) {
        // Removing an account deletes its stored mail, so the first press asks for confirmation.
        PrStringView text = form.confirmingRemoval ? "Remove It and Its Mail Here" : "Remove Account";
        PrKitButton removal{.key = prHashString("account.remove", 0), .text = text};
        PrLayoutNode button = prKitButton(c.kit, footer, removal, {.variant = PrKitButtonVariant_Danger});
        if (prKitActivated(c.kit, button)) {
            remove = form.confirmingRemoval;
            form.confirmingRemoval = !form.confirmingRemoval;
        }
        prKitSpacer(c.kit, footer, {});
    }
    PrKitButton save{.key = prHashString("account.save", 0), .text = form.id != 0 ? "Save" : "Add"};
    bool saved = prKitActivated(c.kit, prKitButton(c.kit, footer, save, {.variant = PrKitButtonVariant_Primary}));
    // The buttons change the accounts that the dialog read, so apply them after the dialog is built.
    if (remove)
        removeAccount(c, form.id);
    else if (saved)
        saveAccount(c);
    else if (edit != kNoAccountChosen)
        chooseSettingsAccount(c, edit);
}

FormDefaults formDefaults(const AccountForm& form) {
    PrTextBuffer text = {};
    PrMailAccountServers servers;
    prMailAccountServers(form.address, form.imapHost, form.signIn.by, &text, &servers);
    FormDefaults defaults{
        .imapHost = servers.imap.host,
        .imapPort = servers.imap.port,
        .smtpHost = servers.smtp.host,
        .smtpPort = servers.smtp.port,
        .authServer = servers.authServer,
    };
    prTextBufferReset(&text);
    return defaults;
}

void editAccount(Courier& c, PrMailAccountId account) {
    AccountForm form;
    if (const Account* record = account != 0 ? findAccount(c.profile, account) : nullptr) {
        form.id = account;
        form.name = record->name;
        form.address = record->address;
        form.username = record->username == record->address ? PrStringView{} : record->username.view();
        form.imapHost = record->imapHost;
        form.signIn = record->signIn;
        form.authServer = record->authServer;
        // The fields that hold the defaults are left empty, as they are when the account is added.
        FormDefaults defaults = formDefaults(form);
        if (record->imapPort != defaults.imapPort)
            form.imapPort = format("{}", record->imapPort);
        if (!prAsciiEqualsFold(record->smtpHost, defaults.smtpHost))
            form.smtpHost = record->smtpHost;
        if (record->smtpPort != defaults.smtpPort)
            form.smtpPort = format("{}", record->smtpPort);
    }
    if (c.accountForm.signingIn && c.cancelSignIn)
        c.cancelSignIn();
    c.accountForm = static_cast<AccountForm&&>(form);
    c.settingsRequested = true;
}

void chooseSettingsAccount(Courier& c, PrMailAccountId account) {
    if (account != c.accountForm.id)
        editAccount(c, account);
}

void openSettings(Courier& c) {
    // The form that the dialog closed with stays, with what the user entered and a sign-in that they have not saved, if
    // it edits the shown account or adds one; otherwise the dialog opens on the shown account.
    const AccountForm& form = c.accountForm;
    bool editsShown = form.id != 0 && form.id == c.account;
    bool adds = form.id == 0 && formEntered(form);
    if (editsShown || adds)
        c.settingsRequested = true;
    else
        editAccount(c, c.account);
}

bool saveAccount(Courier& c) {
    AccountForm& form = c.accountForm;
    // Each empty field takes its default.
    FormDefaults defaults = formDefaults(form);
    PrStringView address = prStringTrim(form.address);
    PrStringView imapHost = prStringTrim(form.imapHost);
    if (imapHost.isEmpty())
        imapHost = defaults.imapHost;
    PrStringView smtpHost = prStringTrim(form.smtpHost);
    if (smtpHost.isEmpty())
        smtpHost = defaults.smtpHost;
    PrStringView username = prStringTrim(form.username);
    // An account keeps its secret while it signs in the same way to the same servers: a password is no refresh token,
    // nor the reverse, a refresh token belongs to the application and organization that it was issued for, and a secret
    // goes only to the servers that it was entered for.
    const Account* was = form.id != 0 ? findAccount(c.profile, form.id) : nullptr;
    bool keepsSecret = false;
    bool sameServers = false;
    if (was != nullptr) {
        const SignIn& stored = was->signIn;
        const SignIn& entered = form.signIn;
        sameServers = prAsciiEqualsFold(was->imapHost, imapHost) && prAsciiEqualsFold(was->smtpHost, smtpHost);
        keepsSecret = sameServers && stored.by == entered.by && (entered.by != PrMailSignIn_Token ||
            (stored.clientId == prStringTrim(entered.clientId) && stored.tenant == prStringTrim(entered.tenant)));
    }
    Account account;
    account.name = prStringTrim(form.name);
    account.address = address;
    account.username = username.isEmpty() ? address : username;
    account.imapHost = imapHost;
    account.imapPort = defaults.imapPort;
    account.smtpHost = smtpHost;
    account.smtpPort = defaults.smtpPort;
    account.signIn = SignIn{
        .by = form.signIn.by,
        .clientId = prStringTrim(form.signIn.clientId),
        .tenant = prStringTrim(form.signIn.tenant),
    };
    account.authServer = prStringTrim(form.authServer);
    // What this build does not read of the account stays, for the builds that do.
    if (was != nullptr) {
        account.kept = was->kept;
        account.imapKept = was->imapKept;
        account.smtpKept = was->smtpKept;
    }
    if (c.store == nullptr)
        form.error = "The mail store is not open.";
    else if (form.id != 0 && was == nullptr)
        form.error = "The account is no longer there.";
    else if (prStringFindByte(address, '@') == address.size)
        form.error = "The address needs an @.";
    else if (imapHost.isEmpty())
        form.error = "The IMAP server is missing.";
    else if (form.signIn.by == PrMailSignIn_Token &&
            (!prAsciiEqualsFold(imapHost, defaults.imapHost) || !prAsciiEqualsFold(smtpHost, defaults.smtpHost)))
        form.error = "A Microsoft sign-in connects only to Microsoft's servers.";
    else if (!prStringTrim(form.imapPort).isEmpty() && !readPort(form.imapPort, &account.imapPort))
        form.error = "The IMAP port is not a port.";
    else if (!prStringTrim(form.smtpPort).isEmpty() && !readPort(form.smtpPort, &account.smtpPort))
        form.error = "The SMTP port is not a port.";
    else if (form.signIn.by == PrMailSignIn_Token &&
            (prStringTrim(form.signIn.clientId).isEmpty() || prStringTrim(form.signIn.tenant).isEmpty()))
        form.error = "Microsoft needs the application's client ID and the organization's tenant.";
    else if (form.signIn.by == PrMailSignIn_Token && !keepsSecret && form.refreshToken.isEmpty())
        form.error = "Sign in with Microsoft first.";
    else if (form.signIn.by == PrMailSignIn_Token && !form.refreshToken.isEmpty() &&
            (form.signedIn.clientId != prStringTrim(form.signIn.clientId) ||
                form.signedIn.tenant != prStringTrim(form.signIn.tenant)))
        form.error = "The sign-in was for another client ID or tenant. Sign in again.";
    else if (form.signIn.by != PrMailSignIn_Token && !keepsSecret && form.password.isEmpty())
        form.error = was != nullptr && !sameServers ? "The servers changed: enter the password for them." :
            "The password is missing.";
    else
        form.error.clear();
    if (!form.error.isEmpty())
        return false;
    // Restart the session so it signs in with the new settings.
    if (form.id != 0 && c.stopAccount)
        c.stopAccount(form.id);
    // The secret to store in the credential store: the refresh token from the sign-in, or the password. An empty one
    // keeps the account's current secret.
    String secret = form.signIn.by == PrMailSignIn_Token ? form.refreshToken : form.password;
    // The account as the profile will hold it: a new one takes the next id, and an existing one keeps its id. A new
    // secret takes a new name, and is kept before the profile names it, so that the profile never names a secret that
    // is not there, and an account's saved settings never sign in with a secret given for others, as for servers that
    // the save did not keep.
    Profile saved = c.profile;
    account.id = was != nullptr ? was->id : saved.nextAccount++;
    String previous = was != nullptr ? was->credential : String();
    account.credential = was != nullptr && secret.isEmpty() ? previous : newCredential(saved, account.id);
    if (Account* replaced = findAccount(saved, account.id))
        *replaced = account;
    else
        saved.accounts.push(account);
    if (!secret.isEmpty() && c.keepSecret &&
            !c.keepSecret(account.credential, storedSecret(form.signIn.by, secret.view()).view())) {
        form.error = "The account's secret could not be kept in the credential store.";
        if (was != nullptr && c.startAccount)
            c.startAccount(account.id);
        return false;
    }
    if (!saveProfile(c, static_cast<Profile&&>(saved))) {
        // The new secret goes again, and an existing account restarts as it was, with its settings and its secret.
        form.error = "The account could not be saved.";
        if (!secret.isEmpty())
            dropSecret(c, account.id, account.credential);
        if (was != nullptr && c.startAccount)
            c.startAccount(account.id);
        return false;
    }
    // The secret that the account no longer names goes.
    if (!previous.isEmpty() && previous != account.credential)
        dropSecret(c, account.id, previous.view());
    PrMailAccountId id = account.id;
    form.id = id;
    form.password.clear();
    form.refreshToken.clear();
    // The sign-in is the account's now, so nothing of it is left to say.
    form.signedIn = SignIn{};
    form.signInCode.clear();
    form.signInUri.clear();
    form.signInStatus.clear();
    readStore(c);
    if (c.startAccount)
        c.startAccount(id);
    if (c.account == 0)
        showAccount(c, id);
    return true;
}

void signInAccount(Courier& c) {
    AccountForm& form = c.accountForm;
    if (prStringTrim(form.signIn.clientId).isEmpty() || prStringTrim(form.signIn.tenant).isEmpty()) {
        form.signInStatus = "Enter the client ID and the tenant first.";
        return;
    }
    SignIn signIn{
        .by = PrMailSignIn_Token,
        .clientId = prStringTrim(form.signIn.clientId),
        .tenant = prStringTrim(form.signIn.tenant),
    };
    form.signingIn = true;
    form.signedIn = signIn;
    form.signInSerial = ++c.signIns;
    form.refreshToken.clear();
    form.signInCode.clear();
    form.signInUri.clear();
    form.signInStatus = "Asking Microsoft for a code\xE2\x80\xA6";
    if (c.beginSignIn)
        c.beginSignIn(signIn, form.signInSerial);
}

void applySignIn(Courier& c, const SignInNotice& notice) {
    AccountForm& form = c.accountForm;
    // A report of an earlier sign-in, which a cancel or a new sign-in ended, changes nothing.
    if (!form.signingIn || notice.serial != form.signInSerial)
        return;
    switch (notice.kind) {
        case PrOauthEventKind_Code:
            form.signInCode = notice.userCode;
            form.signInUri = notice.verificationUri;
            form.signInStatus = "Waiting for you to enter the code\xE2\x80\xA6";
            break;
        case PrOauthEventKind_Tokens:
            form.signingIn = false;
            form.refreshToken = notice.refreshToken;
            form.signInCode.clear();
            form.signInStatus = "Signed in. Save the account to keep it.";
            if (notice.refreshToken.isEmpty())
                form.signInStatus = "Microsoft gave no refresh token.";
            break;
        default:
            form.signingIn = false;
            form.signInCode.clear();
            form.signInStatus = format("Signing in failed: {}", notice.description);
            break;
    }
}

String removalText(Courier& c, PrMailAccountId account) {
    uint32_t handoffs = c.view != nullptr ? prMailViewHandoffs(c.view, account, nullptr, 0) : 0;
    String text("Removing the account deletes its mail on this computer. Its mail on the server stays.");
    if (handoffs == 1)
        text.append(" A message of it, a draft or a message to send, has not reached the server, and is lost.");
    else if (handoffs > 1)
        formatTo(text, " {} messages of it, drafts or messages to send, have not reached the server, and are lost.", handoffs);
    return text;
}

void removeAccount(Courier& c, PrMailAccountId account) {
    const Account* removed = findAccount(c.profile, account);
    if (removed == nullptr)
        return;
    // The account's mail goes with it, the autosave of a draft from it among it: the open draft, if it is from the
    // account, keeps it.
    if (c.composing && c.draft.account == account) {
        reportProblem(c, account, "removing the account",
            "the open draft is from it: send it, discard it, or choose another account for it first",
            ProblemSource_User);
        return;
    }
    String credential = removed->credential;
    Profile kept = c.profile;
    for (uint32_t i = 0; i < kept.accounts.count(); ++i) {
        if (kept.accounts[i].id == account)
            kept.accounts.erase(i);
    }
    if (!saveProfile(c, static_cast<Profile&&>(kept))) {
        reportProblem(c, account, "removing the account", "the profile could not be saved", ProblemSource_User);
        return;
    }
    if (c.stopAccount)
        c.stopAccount(account);
    dropSecret(c, account, credential.view());
    c.states.erase(account);
    if (account == c.account)
        showAccount(c, 0);
    // The account's mail goes with it. A store that could not drop it now drops it when it next opens.
    if (c.store != nullptr)
        keepAccountsMail(c);
    readStore(c);
    // Show another account in its place, and load it into the form.
    PrMailAccountId next = c.profile.accounts.isEmpty() ? 0 : c.profile.accounts[0].id;
    if (c.account == 0 && next != 0)
        showAccount(c, next);
    editAccount(c, next);
}

bool saveProfile(Courier& c, Profile&& profile) {
    if (!writeProfile(profile))
        return false;
    c.profile = static_cast<Profile&&>(profile);
    return true;
}

bool keepAccountsMail(Courier& c) {
    Array<PrMailAccountId> ids;
    for (const Account& account : c.profile.accounts)
        ids.push(account.id);
    for (const KeptAccount& account : c.profile.keptAccounts)
        ids.push(account.id);
    return c.store != nullptr && prMailStoreKeepAccounts(c.store, ids.data(), ids.count());
}

bool setPrivacy(Courier& c, Privacy privacy) {
    Profile changed = c.profile;
    changed.privacy = privacy;
    return saveProfile(c, static_cast<Profile&&>(changed));
}

bool trustSender(Courier& c, PrStringView address, SenderTrust trust) {
    String lower = lowercase(address);
    Profile changed = c.profile;
    uint32_t at = 0;
    while (at < changed.trusted.count() && prStringCompare(changed.trusted[at].view(), lower.view()) < 0)
        ++at;
    bool listed = at < changed.trusted.count() && changed.trusted[at] == lower;
    if (listed == (trust == SenderTrust_Trusted))
        return true;
    if (listed)
        changed.trusted.erase(at);
    else
        changed.trusted.insert(at, static_cast<String&&>(lower));
    return saveProfile(c, static_cast<Profile&&>(changed));
}

} // namespace courier
