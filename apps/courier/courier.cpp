// Courier's interface: the window that composes the folder pane, message list and reader, the menu bar, the command
// palette and the status line, and what Courier does as the store and its sessions report.

#include "apps/courier/courier.h"

#include "pr/app_shell.h"
#include "pr/hash.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_command.h"
#include "pr/kit_dock.h"
#include "pr/kit_input.h"
#include "pr/kit_menu.h"
#include "pr/kit_profile.h"
#include "pr/kit_text.h"
#include "pr/layout_query.h"
#include "pr/layout_tree.h"
#include "pr/ui_command.h"

#include "apps/courier/drafts.h"
#include "apps/courier/format.h"
#include "apps/courier/message_list.h"
#include "apps/courier/problems.h"
#include "apps/courier/reader.h"
#include "apps/courier/settings.h"
#include "apps/courier/sidebar.h"

namespace courier {

namespace {

// The heights of the status line and of a list row, in px.
constexpr float kStatusHeight = 24;

Courier& courierOf(void* context) {
    return *static_cast<Courier*>(context);
}

void addCommand(Courier& c, const char* id, const char* title, const char* chord, PrCommandRunFn run,
        const char* category = "Courier", PrCommandStateFn PR_NULLABLE state = nullptr) {
    PrCommandDesc desc{.id = id, .title = title, .category = category, .run = run, .state = state, .context = &c};
    prCommandRegistryAdd(c.commands, &desc);
    if (chord[0] != 0)
        prAppKeymapBind(c.keymap, chord, id, "", PrAppKeyBindingKind_Normal);
}

template <uint32_t N>
Menu menuOf(PrStringView title, const PrStringView (&items)[N]) {
    return Menu{.title = title, .items = Array<PrStringView>(items)};
}

Array<Menu> courierMenus() {
    Array<Menu> menus;
    menus.push(menuOf("File", {"view.palette", "app.settings", "", "app.quit"}));
    menus.push(menuOf("Edit", {"edit.undo", "edit.redo", "", "edit.cut", "edit.copy", "edit.paste", "", "edit.selectAll"}));
    menus.push(menuOf("Message", {
        "message.new", "message.reply", "message.replyAll", "message.forward", "message.editDraft", "",
        "message.attach", "message.send",
        "message.discard", "",
        "message.toggleRead", "message.moveToInbox", "message.moveTo", "message.delete", "", "message.download",
        "message.purge", "",
        "message.next",
        "message.previous",
    }));
    menus.push(menuOf("View", {"view.filter", "", "view.plainText"}));
    return menus;
}

// Declares the menu bar. afterLayout records its height for the content below it.
void buildMenus(Courier& c, PrLayoutNode root) {
    c.menuBar = prKitMenuBar(c.kit, root, {});
    for (const Menu& menu : c.menus) {
        PrLayoutNode title = prKitMenuBarItem(c.kit, c.menuBar, {.text = menu.title});
        PrLayoutNode popover = prKitPopover(c.kit, title, {}, {});
        if (popover == kPrLayoutNodeNone)
            continue;
        PrLayoutNode list = prKitMenu(c.kit, popover, {}, {.minWidth = 240});
        for (PrStringView id : menu.items) {
            if (id.isEmpty())
                prKitMenuSeparator(c.kit, list, {});
            else
                prKitRegistryMenuItem(c.kit, list, c.commands, c.keymap, id, {});
        }
    }
}

// Builds the question of whether to close with a draft that cannot be saved, or while a message is being sent
// (closeRequested), which opens from an empty box in `bar`.
void buildCloseConfirmation(Courier& c, PrLayoutNode bar) {
    PrLayoutNode trigger = prKitBox(c.kit, bar, {.key = prHashString("close.confirm.anchor", 0)}, {});
    if (c.closingRequested)
        prKitSetOpen(c.kit, trigger, true);
    c.closingRequested = false;
    PrLayoutNode body = prKitDialog(c.kit, trigger, {.key = prHashString("close.confirm", 0), .title = "Close Courier"}, {});
    // The question gone, however it went, Courier stays open.
    if (body == kPrLayoutNodeNone)
        return;
    prKitLabel(c.kit, body, {.text = c.closingWhy}, {.wrap = PrKitWrap_Wrap});
    PrLayoutNode footer = prKitDialogFooter(c.kit, body);
    PrKitButton keep{.key = prHashString("close.keep", 0), .text = "Keep Courier Open"};
    bool kept = prKitActivated(c.kit, prKitButton(c.kit, footer, keep, {}));
    PrKitButton lose{.key = prHashString("close.lose", 0), .text = "Close Anyway"};
    bool lost = prKitActivated(c.kit, prKitButton(c.kit, footer, lose, {.variant = PrKitButtonVariant_Danger}));
    if (kept || lost)
        prKitSetOpen(c.kit, trigger, false);
    if (lost) {
        // The draft is saved once more as it closes, as what kept it from a save when the question was asked may have
        // passed since.
        saveDraft(c, ProblemSource_Background);
        closeDraft(c);
        if (c.quit)
            c.quit();
    }
}

// Asks again for what the server would not give the interface: the open folder's sync, and the body of the message
// shown, once the session reaches the server again, without the user.
void retryShown(Courier& c) {
    if (c.session == nullptr)
        return;
    if (c.syncFailed && c.syncing == 0 && !c.folder.isEmpty()) {
        c.syncFailed = false;
        c.loadingMessages = !openFolderKept(c);
        c.syncing = prMailSessionSync(c.session, c.folder, PrMailPriority_Interactive);
    }
    if (c.reading.uid != 0 && !c.reading.loaded && c.fetching == 0 && !c.reading.unloaded.isEmpty())
        fetchShown(c);
}

// Applies the state that an account's session reported.
void applyState(Courier& c, const MailNotice& notice) {
    bool reached = notice.state == PrMailState_Ready && c.state != PrMailState_Ready;
    c.state = notice.state;
    c.failure = notice.text;
    if (reached)
        retryShown(c);
}

// Declares the choice of the profile to open (pr/kit_profile.h).
void buildProfileChoice(Courier& c, PrLayoutNode root) {
    Array<PrStringView> names;
    for (const String& name : c.profileChoices)
        names.push(name.view());
    PrLayoutNode chooser = prKitProfileChooser(c.kit, root, {
        .key = prHashString("profiles", 0),
        .names = names.data(),
        .nameCount = names.count(),
        .newName = c.newProfile,
        .nameValid = profileNameValid,
        .nameHint = "Letters, digits, spaces, - and _.",
        .problem = c.profileProblem,
    });
    PrStringView text{};
    if (prKitTextChanged(c.kit, chooser, &text))
        c.newProfile = text;
    PrStringView chosen{};
    if (prKitProfileChosen(c.kit, chooser, &chosen))
        chooseProfile(c, chosen);
}

} // namespace

void openCourier(Courier& c) {
    readLocale(c);
    c.commands = prCommandRegistryCreate();
    c.keymap = prAppKeymapCreate();
    c.menus = courierMenus();
    addCommand(c, "app.settings", "Settings\xE2\x80\xA6", "Cmd ,", [](void* context, PrCommandCall*) {
        openSettings(courierOf(context));
    });
    addCommand(c, "view.palette", "Show All Commands", "Cmd Shift P", [](void* context, PrCommandCall*) {
        courierOf(context).paletteRequested = true;
    });
    // Quit is the app host's app.quit, which asks the application to quit. The QuitRequested event that follows asks
    // first about a draft that cannot be saved, as closing the window does (closeRequested).
    prAppKeymapBind(c.keymap, "Cmd Q", "app.quit", "", PrAppKeyBindingKind_Normal);
    addCommand(c, "message.next", "Next Message", "Alt Down", [](void* context, PrCommandCall*) {
        stepMessage(courierOf(context), 1);
    }, "Message");
    addCommand(c, "message.previous", "Previous Message", "Alt Up", [](void* context, PrCommandCall*) {
        stepMessage(courierOf(context), -1);
    }, "Message");
    addCommand(c, "message.new", "New Message", "Cmd N", [](void* context, PrCommandCall*) {
        startDraft(courierOf(context), PrMailCompose_New);
    }, "Message");
    addCommand(c, "message.reply", "Reply", "Cmd R", [](void* context, PrCommandCall*) {
        startDraft(courierOf(context), PrMailCompose_Reply);
    }, "Message");
    addCommand(c, "message.replyAll", "Reply All", "Cmd Shift R", [](void* context, PrCommandCall*) {
        startDraft(courierOf(context), PrMailCompose_ReplyAll);
    }, "Message");
    addCommand(c, "message.forward", "Forward", "Cmd Shift F", [](void* context, PrCommandCall*) {
        startDraft(courierOf(context), PrMailCompose_Forward);
    }, "Message");
    // A message in the Drafts folder continues as the draft that it is.
    addCommand(c, "message.editDraft", "Edit Draft", "", [](void* context, PrCommandCall*) {
        startDraft(courierOf(context), PrMailCompose_Continue);
    }, "Message", [](void* context) -> PrCommandStateFlags {
        Courier& c = courierOf(context);
        bool inDrafts = false;
        for (const Folder& folder : c.folders)
            inDrafts = inDrafts || (folder.name == c.folder && folder.role == PrMailRole_Drafts);
        return inDrafts && c.reading.loaded && !c.composing ? 0 : PrCommandStateFlag_Disabled;
    });
    addCommand(c, "message.send", "Send", "Cmd Enter", [](void* context, PrCommandCall*) {
        sendDraft(courierOf(context));
    }, "Message");
    addCommand(c, "message.discard", "Discard Draft", "", [](void* context, PrCommandCall*) {
        discardDraft(courierOf(context));
    }, "Message", [](void* context) -> PrCommandStateFlags {
        return courierOf(context).composing ? 0 : PrCommandStateFlag_Disabled;
    });
    addCommand(c, "message.attach", "Attach Files", "Cmd Shift A", [](void* context, PrCommandCall*) {
        chooseAttachments(courierOf(context));
    }, "Message");
    // Draft text is edited in Studio's text editor, which adds its own commands, such as those in the Edit menu.
    if (c.bodyFont != nullptr) {
        PrTextEditorDesc desc{
            .ui = c.ui,
            .font = c.bodyFont,
            .app = c.app,
            .clock = c.clock,
            .launcher = nullptr,
            .languages = nullptr,
            .commands = c.commands,
            .keymap = c.keymap,
        };
        c.editor = prTextEditorCreate(&desc);
        PrTextEditorOptions options = prTextEditorOptions(c.editor);
        options.wrap = true;
        options.lineNumbers = false;
        prTextEditorSetOptions(c.editor, &options);
    }
    addCommand(c, "view.plainText", "Show Plain Text", "Cmd Shift T", [](void* context, PrCommandCall*) {
        Courier& c = courierOf(context);
        c.plainText = !c.plainText;
        showBody(c);
    }, "View");
    addCommand(c, "message.toggleRead", "Mark as Read or Unread", "Cmd Shift U", [](void* context, PrCommandCall*) {
        // If any target is unread, mark them all read. Otherwise mark them all unread. A message that cannot be read
        // shows as read, so a selection of only such messages has nothing to toggle.
        Courier& c = courierOf(context);
        bool unread = false, readable = false;
        PrMailSummary message;
        for (uint32_t uid : targetMessages(c)) {
            if (c.view == nullptr || !prMailViewMessage(c.view, c.account, c.folder, uid, &message) ||
                    message.unreadable)
                continue;
            readable = true;
            unread = unread || (shownFlags(c, uid, message.flags) & PrMailFlag_Seen) == 0;
        }
        if (readable)
            markTargets(c, unread ? ReadMark_Read : ReadMark_Unread);
    }, "Message");
    addCommand(c, "message.delete", "Delete", "Cmd Backspace", [](void* context, PrCommandCall*) {
        deleteTargets(courierOf(context));
    }, "Message");
    addCommand(c, "message.download", "Download for Offline Reading", "Cmd Shift D",
        [](void* context, PrCommandCall*) { downloadTargets(courierOf(context)); }, "Message");
    addCommand(c, "message.purge", "Remove Local Copy", "", [](void* context, PrCommandCall*) {
        purgeTargets(courierOf(context));
    }, "Message");
    // Moving to the inbox restores a message from the trash or junk folder.
    addCommand(c, "message.moveToInbox", "Move to Inbox", "Cmd Shift I", [](void* context, PrCommandCall*) {
        Courier& c = courierOf(context);
        moveTargets(c, inboxOf(c));
    }, "Message", [](void* context) -> PrCommandStateFlags {
        const Courier& c = courierOf(context);
        bool movable = hasTargets(c) && moveTarget(c, inboxOf(c)) != nullptr;
        return movable ? 0 : PrCommandStateFlag_Disabled;
    });
    addCommand(c, "view.filter", "Filter Messages", "Cmd F", [](void* context, PrCommandCall*) {
        courierOf(context).filterRequested = true;
    }, "View");
    addCommand(c, "message.moveTo", "Move To\xE2\x80\xA6", "Cmd Shift M", [](void* context, PrCommandCall*) {
        courierOf(context).movePickerRequested = true;
    }, "Message", [](void* context) -> PrCommandStateFlags {
        return hasTargets(courierOf(context)) ? 0 : PrCommandStateFlag_Disabled;
    });
}

void setAccountSession(Courier& c, PrMailAccountId account, PrMailSession* PR_NULLABLE session) {
    if (session != nullptr)
        c.sessions.set(account, session);
    else
        c.sessions.erase(account);
    // The old session's edits ended with it, unreported, and what the store holds shows instead.
    for (uint32_t i = 0; i < c.edits.count();) {
        if (c.edits[i].account == account) {
            c.edits.erase(i);
            c.stale = true;
        } else {
            ++i;
        }
    }
    if (account != c.account)
        return;
    // A new session knows nothing of the old one's operations.
    c.session = session;
    c.syncing = 0;
    c.syncFailed = false;
    c.fetching = 0;
    c.activity = MailNotice{};
    c.states.erase(account);
    applyState(c, MailNotice{.account = account, .state = PrMailState_Connecting});
    if (session == nullptr)
        return;
    if (!c.folder.isEmpty())
        c.syncing = prMailSessionSync(session, c.folder, PrMailPriority_Interactive);
    // Fetch the body of a message shown without one, such as a message shown before the session started.
    uint32_t uid = c.reading.uid;
    if (uid != 0 && !c.reading.loaded && !loadShown(c))
        c.fetching = prMailSessionFetchBodies(session, c.folder, &uid, 1, PrMailPriority_Interactive);
}

void showAccount(Courier& c, PrMailAccountId account, PrStringView folder, DefaultFolder fallback) {
    // The shown session's operations end with it: another session numbers its operations apart, so a number kept from
    // this one would name another operation there.
    if (c.session != nullptr) {
        prMailSessionCancel(c.session, c.syncing);
        prMailSessionCancel(c.session, c.fetching);
    }
    clearReading(c);
    c.selected.clear();
    c.folder.clear();
    c.messageCursor = PrKitSelection{};
    c.anchorUid = 0;
    c.leadUid = 0;
    c.syncing = 0;
    c.syncFailed = false;
    c.fetching = 0;
    c.activity = MailNotice{};
    c.account = account;
    PrMailSession** engine = c.sessions.get(account);
    c.session = engine != nullptr ? *engine : nullptr;
    const MailNotice* state = c.states.get(account);
    applyState(c, state != nullptr ? *state : MailNotice{.account = account, .state = PrMailState_Connecting});
    readStore(c);
    // An account shown before its inbox is known opens it once the first listing finds it; one whose heading the user
    // chose stays on its heading, whatever later listings find.
    c.inboxWanted = folder.isEmpty() && fallback == DefaultFolder_Inbox;
    for (uint32_t i = 0; i < c.folders.count(); ++i) {
        bool inbox = fallback == DefaultFolder_Inbox && c.folders[i].role == PrMailRole_Inbox;
        bool wanted = folder.isEmpty() ? inbox : c.folders[i].name == folder;
        if (wanted) {
            openFolder(c, i);
            break;
        }
    }
}

PrStringView accountProgress(const Courier& c, PrMailAccountId account) {
    const MailNotice* state = c.states.get(account);
    if (state != nullptr && state->state == PrMailState_Refused)
        return "refused";
    if (state != nullptr && state->state == PrMailState_Damaged)
        return "stopped";
    if (state != nullptr && state->state == PrMailState_Held)
        return "in use";
    // A session that cannot reach its sign-in's server is offline before it has a session.
    if (state != nullptr && state->state == PrMailState_Offline)
        return "offline";
    if (c.sessions.get(account) == nullptr)
        return "not running";
    switch (state != nullptr ? state->state : PrMailState_Connecting) {
        case PrMailState_Offline:
            return "offline";
        case PrMailState_Connecting:
            return "connecting";
        case PrMailState_SigningIn:
            return "signing in";
        default:
            break;
    }
    for (const Problem& problem : c.problems) {
        if (problem.account == account)
            return "error";
    }
    return {};
}

const Account* PR_NULLABLE shownAccount(Courier& c) {
    return findAccount(c.profile, c.account);
}

void closeCourier(Courier& c) {
    prMailSearchDestroy(c.search);
    c.search = nullptr;
    // An open draft is saved, so that it survives Courier closing, unless its last save holds it as it is.
    if (c.composing)
        saveDraft(c, ProblemSource_Background);
    closeDraft(c);
    prTextEditorDestroy(c.editor);
    c.editor = nullptr;
    releaseStore(c);
    prAppKeymapDestroy(c.keymap);
    prCommandRegistryDestroy(c.commands);
    destroyFormats(c.formats);
}

MailNotice mailNoticeOf(const PrMailEvent& event) {
    return MailNotice{
        .kind = event.kind,
        .state = event.state,
        .status = event.status,
        .text = String(event.text),
        .folder = String(event.folder),
        .uid = event.uid,
        .operation = event.operation,
        .work = event.work,
        .phase = event.phase,
        .done = event.done,
        .total = event.total,
        .tries = event.tries,
        .messageId = String(event.messageId),
        .outcome = event.outcome,
    };
}

void readStore(Courier& c) {
    if (c.store == nullptr)
        return;
    prMailViewRelease(c.view);
    c.view = prMailStoreView(c.store);
    c.folders = foldersOf(c.view, c.account);
    countEdits(c);
    readSidebar(c);
    c.folderCount = c.folder.isEmpty() ? 0 : prMailViewMessageCount(c.view, c.account, c.folder);
    c.toSend = 0;
    for (const Account& account : c.profile.accounts) {
        // A message waits to be sent only by an account that runs: those of one that does not wait for its sign-in,
        // which is a problem of its own.
        if (c.sessions.get(account.id) == nullptr)
            continue;
        Array<PrMailHandoff> sends(prMailViewHandoffs(c.view, account.id, nullptr, 0));
        prMailViewHandoffs(c.view, account.id, sends.data(), sends.count());
        for (const PrMailHandoff& send : sends)
            c.toSend += send.kind == PrMailHandoffKind_Submit && !send.held ? 1 : 0;
    }
    c.stale = false;
    c.orderStale = true;
    orderMessages(c);
    // A folder that the server numbered afresh gives the UIDs of the selection and of the reader's message to other
    // messages, or none: they are cleared, so that nothing changes a message that the user did not choose.
    PrMailFolder shown{};
    uint32_t numbering = prMailViewFindFolder(c.view, c.account, c.folder, &shown) ? shown.uidValidity : 0;
    if (numbering != c.uidValidity) {
        c.selected.clear();
        if (c.reading.uid != 0)
            clearReading(c);
        c.uidValidity = numbering;
    }
    // The selection keeps the messages that still exist; if the reader's message is gone, the reader is cleared.
    Set<uint32_t> kept;
    for (uint32_t uid : c.selected) {
        if (prMailViewMessageIndex(c.view, c.account, c.folder, uid) != kPrMailNone)
            kept.add(uid);
    }
    if (kept.count() != c.selected.count())
        c.selected = static_cast<Set<uint32_t>&&>(kept);
    if (c.reading.uid != 0 && prMailViewMessageIndex(c.view, c.account, c.folder, c.reading.uid) == kPrMailNone)
        clearReading(c);
}

void applyMailEvent(Courier& c, const MailNotice& notice) {
    if (notice.kind == PrMailEventKind_Sent) {
        applySent(c, notice);
        return;
    }
    // Record every account's state for when it is shown. Other accounts' reports are applied once they are shown. Every
    // account's failures become problems.
    if (notice.kind == PrMailEventKind_State)
        c.states.set(notice.account, notice);
    // An edit that finished shows as the server reports it: the store holds what it did, and a failure is a problem.
    bool edited = notice.kind == PrMailEventKind_Finished &&
        (notice.work == PrMailWork_SetFlags || notice.work == PrMailWork_Move);
    for (uint32_t i = 0; edited && i < c.edits.count(); ++i) {
        if (c.edits[i].account == notice.account && c.edits[i].operation == notice.operation) {
            c.edits.erase(i);
            c.stale = true;
            break;
        }
    }
    noteProblem(c, notice);
    // The interface's view holds every account's mail, which it reads for more than the shown account, as for the
    // folders that drafts are saved to, so another account's changes leave it stale too. The other account's bodies
    // change nothing that the interface shows.
    if (notice.account != c.account) {
        if (notice.kind == PrMailEventKind_Folders || notice.kind == PrMailEventKind_Messages)
            c.stale = true;
        return;
    }
    switch (notice.kind) {
        case PrMailEventKind_State:
            applyState(c, notice);
            break;
        case PrMailEventKind_Folders:
            readStore(c);
            if (c.folder.isEmpty() && c.inboxWanted) {
                for (uint32_t i = 0; i < c.folders.count(); ++i) {
                    if (c.folders[i].role == PrMailRole_Inbox) {
                        openFolder(c, i);
                        break;
                    }
                }
            }
            break;
        case PrMailEventKind_Messages:
            readStore(c);
            // A folder that opened with nothing stored shows its first message as the first fill brings it. Mail that
            // arrives later is not opened, which would mark it read.
            if (notice.folder == c.folder && c.loadingMessages && c.selected.isEmpty() && c.messageCount != 0)
                showMessage(c, 0);
            break;
        case PrMailEventKind_Body:
            if (notice.folder != c.folder || notice.uid != c.reading.uid || c.reading.loaded) {
                c.stale = true;
                break;
            }
            readStore(c);
            loadShown(c);
            break;
        case PrMailEventKind_Progress:
            c.activity = notice;
            break;

        case PrMailEventKind_Finished:
            if (notice.operation == c.activity.operation)
                c.activity = MailNotice{};
            if (notice.operation == c.syncing) {
                c.syncing = 0;
                c.loadingMessages = false;
                c.syncFailed = notice.status != PrStatus_Ok;
            } else if (notice.operation == c.fetching) {
                c.fetching = 0;
                // A fetch that ends without the body says why, and the message is fetched again when it is chosen
                // again, or once the session reaches the server again.
                if (!c.reading.loaded && !loadShown(c)) {
                    if (notice.status == PrStatus_Ok)
                        c.reading.unloaded = "the server did not send it";
                    else if (notice.text.isEmpty())
                        c.reading.unloaded = prStatusName(notice.status);
                    else
                        c.reading.unloaded = notice.text;
                }
            } else {
                break;
            }
            break;
        default:
            break;
    }
}

void applyStoppedMailEvent(Courier& c, const MailNotice& notice) {
    switch (notice.kind) {
        case PrMailEventKind_Sent:
            applySent(c, notice);
            break;
        case PrMailEventKind_Finished:
            noteFailedWork(c, notice);
            break;
        case PrMailEventKind_Folders:
        case PrMailEventKind_Messages:
        case PrMailEventKind_Body:
            c.stale = true;
            break;
        default:
            break;
    }
}

void openLink(Courier& c, PrStringView url) {
    PrStatus status = c.app != nullptr ? prAppOpenUrl(c.app, url) : PrStatus_NotSupported;
    if (status != PrStatus_Ok)
        reportProblem(c, 0, format("opening {}", url), prStatusName(status), ProblemSource_User);
}

bool closeRequested(Courier& c) {
    String why;
    bool unsaved = !saveDraft(c, ProblemSource_Background, &why);
    // Files that the user chose for the open draft and that are still being read are in none of its saves.
    bool attaching = c.composing && c.attaching != 0;
    if (!unsaved && !attaching)
        return true;
    c.closingWhy.clear();
    if (unsaved)
        c.closingWhy = format("The draft cannot be saved: {}, and closing Courier loses it.", why);
    if (attaching) {
        c.closingWhy.append(c.closingWhy.isEmpty() ? "" : " ");
        c.closingWhy.append("The files chosen to attach to the draft are still being read, and closing Courier leaves "
            "them out of it.");
    }
    c.closingWhy.append(" Close Courier anyway?");
    c.closingRequested = true;
    if (c.ui != nullptr)
        prUiRequestFrame(c.ui);
    return false;
}

void askProfile(Courier& c, Array<String>&& names, String problem) {
    c.choosingProfile = true;
    c.profileChoices = static_cast<Array<String>&&>(names);
    c.newProfile.clear();
    c.profileProblem = static_cast<String&&>(problem);
}

void chooseProfile(Courier& c, PrStringView name) {
    if (!profileNameValid(name))
        return;
    // The name may point into the choices, which go.
    String chosen(name);
    c.choosingProfile = false;
    c.profileChoices.clear();
    c.newProfile.clear();
    c.profileProblem.clear();
    c.storeFailure = c.startProfile ? c.startProfile(chosen) : String();
}

void retryStore(Courier& c) {
    if (c.store != nullptr || c.repairing)
        return;
    if (c.profileOpen && c.openStore)
        c.storeFailure = c.openStore();
}

void releaseStore(Courier& c) {
    stopListing(c);
    clearReading(c);
    prMailViewRelease(c.view);
    c.view = nullptr;
    // The draft's last save is the released store's: a store that opens in its place, as after a repair, need not hold
    // it.
    c.draftSaved.clear();
}

void repairStore(Courier& c) {
    if (c.repairing || !c.profileOpen || !c.repairStore)
        return;
    c.repairing = true;
    releaseStore(c);
    c.repairStore();
}

void applyRepair(Courier& c, PrStatus status, const PrMailStoreRepair& repair) {
    c.repairing = false;
    String text = repairText(status, repair);
    if (!text.isEmpty())
        reportProblem(c, 0, "repairing your mail", text, ProblemSource_User);
    retryStore(c);
}

String repairText(PrStatus status, const PrMailStoreRepair& repair) {
    if (status == PrStatus_InvalidState)
        return String("Another program has the mail open, so Courier could not repair it. Quit it, and try again.");
    if (status != PrStatus_Ok) {
        return format("Courier could not repair the mail that it keeps on this computer ({}). Your mail on your servers "
            "is unaffected.", prStatusName(status));
    }
    String text("Courier downloads your mail from your servers again.");
    if (repair.handoffsLost)
        text.append(" Some messages that had not reached your servers yet may be lost: check your recent drafts and "
            "the messages that you sent.");
    return text;
}

void buildCourier(Courier& c, PrLayoutNode root, PrVec2 extent) {
    if (c.choosingProfile) {
        buildProfileChoice(c, root);
        return;
    }
    // A Courier whose store could not be opened says why, and offers to try again, which a store that a permission or a
    // full disk kept closed may need. Nothing is moved or removed, whether or not the store is damaged. One whose store
    // is being repaired says so.
    if (c.store == nullptr && c.repairing) {
        PrLayoutNode body = prKitBox(c.kit, root, {}, {
            .direction = PrKitDirection_Column,
            .justify = PrKitJustify_Center,
            .align = PrKitAlign_Center,
            .gap = kPrKitSpace3,
            .padding = prKitEdgesXY(kPrKitSpace6, kPrKitSpace6),
            .place = {.flex = PrKitFlex_Fill},
        });
        prKitLabel(c.kit, body, {.text = "Repairing your mail"}, {.role = PrKitTextRole_Title});
        prKitLabel(c.kit, body, {.text = "Courier is keeping everything that it can read of the mail on this computer."},
            {.tone = PrKitTone_Muted, .wrap = PrKitWrap_Wrap});
        buildProblems(c, body);
        // A draft that was open stays open, and cannot be saved until the store opens, so closing asks first.
        buildCloseConfirmation(c, body);
        return;
    }
    if (c.store == nullptr) {
        PrLayoutNode body = prKitBox(c.kit, root, {}, {
            .direction = PrKitDirection_Column,
            .justify = PrKitJustify_Center,
            .align = PrKitAlign_Center,
            .gap = kPrKitSpace3,
            .padding = prKitEdgesXY(kPrKitSpace6, kPrKitSpace6),
            .place = {.flex = PrKitFlex_Fill},
        });
        prKitLabel(c.kit, body, {.text = "Courier could not open your mail"}, {.role = PrKitTextRole_Title});
        prKitLabel(c.kit, body, {.text = c.storeFailure}, {.tone = PrKitTone_Muted, .wrap = PrKitWrap_Wrap});
        // A damaged store opens only once it is repaired, which keeps what can be read of it.
        bool repairable = c.storeDamaged && c.repairStore;
        if (repairable) {
            PrStringView why = "Repairing it keeps everything that can be read. Your mail on your servers is unaffected.";
            prKitLabel(c.kit, body, {.text = why}, {.tone = PrKitTone_Muted, .wrap = PrKitWrap_Wrap});
        }
        PrLayoutNode actions = prKitBox(c.kit, body, {}, {.direction = PrKitDirection_Row, .gap = kPrKitSpace2});
        PrKitButton retry{.key = prHashString("store.retry", 0), .text = "Try Again"};
        PrKitButtonVariant retryVariant = repairable ? PrKitButtonVariant_Default : PrKitButtonVariant_Primary;
        if (prKitActivated(c.kit, prKitButton(c.kit, actions, retry, {.variant = retryVariant})))
            retryStore(c);
        if (repairable) {
            PrKitButton repair{.key = prHashString("store.repair", 0), .text = "Repair"};
            if (prKitActivated(c.kit, prKitButton(c.kit, actions, repair, {.variant = PrKitButtonVariant_Primary})))
                repairStore(c);
        }
        // Problems reported meanwhile, as why a repair failed, are shown here too.
        buildProblems(c, body);
        buildCloseConfirmation(c, body);
        return;
    }
    noteStoreStatus(c, prMailStoreStatus(c.store));
    // Reread the store at most once per round, to pick up all changes since the last read, such as downloaded bodies.
    if (c.stale)
        readStore(c);
    autosaveDraft(c);
    // The last frame's sender images have been drawn by now, so release them, and let the catalog evict the ones no
    // frame uses.
    for (const PrTextureSource* source : c.senderSources)
        prTextureSourceRelease(source);
    c.senderSources.clear();
    if (c.senderTextures != nullptr)
        prTextureCatalogTrim(c.senderTextures);
    prUiCommandScope(c.ui, root, c.commands, c.keymap, "");
    buildMenus(c, root);
    float height = extent.y - kStatusHeight - c.menuHeight;
    PrLayoutNode split = prKitSplit(c.kit, root, {.key = prHashString("panes", 0), .count = 3, .weights = c.weights}, {
        .direction = PrKitDirection_Row,
        .minShare = 0.1f,
        .place = {.height = prKitPx(height > 0 ? height : 0), .flex = PrKitFlex_Fixed},
    });
    buildFolders(c, prKitSplitPane(c.kit, split, 0));
    buildMessages(c, prKitSplitPane(c.kit, split, 1));
    if (c.composing)
        buildDraft(c, prKitSplitPane(c.kit, split, 2));
    else
        buildReader(c, prKitSplitPane(c.kit, split, 2));
    if (c.paletteRequested) {
        prKitSetOpen(c.kit, root, true);
        c.paletteRequested = false;
    }
    if (c.movePickerRequested) {
        prKitSetOpen(c.kit, split, true);
        c.movePickerRequested = false;
    }
    buildMovePicker(c, split);
    PrLayoutNode palette = prKitRegistryPalette(c.kit, root, c.commands, c.keymap, c.paletteQuery);
    PrStringView query{};
    if (palette == kPrLayoutNodeNone)
        c.paletteQuery.clear();
    else if (prKitTextChanged(c.kit, palette, &query))
        c.paletteQuery = query;
    PrLayoutNode bar = prKitBox(c.kit, root, {}, {
        .direction = PrKitDirection_Row,
        .align = PrKitAlign_Center,
        .gap = kPrKitSpace3,
        .padding = prKitEdgesXY(0, kPrKitSpace4),
        .place = {.height = prKitPx(kStatusHeight), .flex = PrKitFlex_Fixed},
    });
    PrLayoutNode status = prKitLabel(c.kit, bar, {.text = statusLine(c)},
        {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted, .wrap = PrKitWrap_Ellipsis});
    prKitSpacer(c.kit, bar, {});
    if (c.toSend != 0) {
        String sending = c.toSend == 1 ? String("Sending 1 message") : format("Sending {} messages", c.toSend);
        prKitLabel(c.kit, bar, {.text = sending}, {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted});
    }
    buildProblems(c, bar);
    buildRetrying(c, bar);
    buildDeleteConfirmation(c, bar);
    buildCloseConfirmation(c, bar);
    buildStoreStatus(c, bar);
    buildSettings(c, status);
}

bool afterLayout(Courier& c) {
    bool again = false;
    PrLayoutTree* tree = prUiTree(c.ui);
    PrRect bar = prLayoutRectToPx(prLayoutNodeBounds(tree, c.menuBar, PrLayoutCoordinates_Viewport));
    if (bar.bottom - bar.top != c.menuHeight) {
        c.menuHeight = bar.bottom - bar.top;
        again = true;
    }
    // The draft text fills the box from the last layout.
    if (c.composing && c.editor != nullptr) {
        PrRect box = prLayoutRectToPx(prLayoutNodeBounds(tree, c.editorBox, PrLayoutCoordinates_Viewport));
        PrVec2 extent{box.right - box.left, box.bottom - box.top};
        if (extent.x != c.editorExtent.x || extent.y != c.editorExtent.y) {
            c.editorExtent = extent;
            again = true;
        }
        again = prTextEditorLaidOut(c.editor) || again;
    }
    return again;
}

String statusLine(const Courier& c) {
    if (c.account == 0)
        return "no account: add one in Settings";
    switch (c.state) {
        case PrMailState_Connecting:
            return "connecting";
        case PrMailState_SigningIn:
            return "signing in";
        case PrMailState_Offline:
            return c.failure.isEmpty() ? String("offline") : format("offline: {}", c.failure);
        case PrMailState_Refused:
            return format("signing in failed: {}", c.failure);
        case PrMailState_Damaged:
            return "stopped: the mail kept on this computer is damaged";
        case PrMailState_Held:
            return format("waiting: {}", c.failure);
        default:
            break;
    }
    String line = "connected";
    if (!c.folder.isEmpty())
        line = format("{}   {} messages", folderTitle(c, c.folder), grouped(c, c.messageCount));
    if (!c.folder.isEmpty() && !c.filter.isEmpty()) {
        line = format("{}   {} of {} messages", folderTitle(c, c.folder), grouped(c, c.messageCount),
            grouped(c, c.folderCount));
    }
    if (!c.folder.isEmpty() && c.listShown != c.listRequest)
        line.append(c.filter.isEmpty() ? "   Sorting" : "   Filtering");
    const MailNotice& activity = c.activity;
    PrStringView title = folderTitle(c, activity.folder);
    if (activity.operation != 0 && activity.phase == PrMailPhase_Checking)
        formatTo(line, "   Checking {}  {} of {}", title, grouped(c, activity.done), grouped(c, activity.total));
    else if (activity.operation != 0 && activity.phase == PrMailPhase_Downloading)
        formatTo(line, "   Downloading {}  {} of {}", title, grouped(c, activity.done), grouped(c, activity.total));
    else if (activity.operation != 0)
        formatTo(line, "   Fetching {}  {} of {} new", title, grouped(c, activity.done), grouped(c, activity.total));
    if (!c.notice.isEmpty())
        formatTo(line, "   {}", c.notice);
    return line;
}

} // namespace courier
