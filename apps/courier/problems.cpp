// Courier's problems: the failures that the user is told of, the accounts that Courier keeps failing to reach, the
// messages that a server holds back, and the store's failures.

#include "apps/courier/problems.h"

#include "pr/app_data.h"
#include "pr/date_time.h"
#include "pr/hash.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_menu.h"
#include "pr/kit_text.h"
#include "pr/layout_tree.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/time.h"

#include "apps/courier/drafts.h"
#include "apps/courier/format.h"
#include "apps/courier/reader.h"

namespace courier {

namespace {

// Returns how a problem names `account`: its address, or "Courier" for Courier's own problems.
String accountName(Courier& c, PrMailAccountId account) {
    if (account == 0)
        return "Courier";
    if (const Account* found = findAccount(c.profile, account))
        return found->address;
    return format("account {}", account);
}

// Describes what an operation of `work` on `folder` was doing, for a problem report.
String workDescription(PrMailWork work, PrStringView folder) {
    switch (work) {
        case PrMailWork_ListFolders:
            return "listing the folders";
        case PrMailWork_Sync:
            return format("bringing {} up to date", folder);
        case PrMailWork_FetchBodies:
            return format("fetching messages of {}", folder);
        case PrMailWork_Arrivals:
            return format("reading the messages that arrived in {}", folder);

        case PrMailWork_SetFlags:
            return format("marking messages of {}", folder);
        case PrMailWork_Move:
            return format("moving messages of {}", folder);
        case PrMailWork_DiscardDraft:
            return format("discarding a draft from {}", folder.isEmpty() ? PrStringView("Drafts") : folder);
        case PrMailWork_Append:
            return format("saving a message to {}", folder.isEmpty() ? PrStringView("the server") : folder);
    }
    return "working";
}

// Returns `account`'s entry in the retries, adding it if there is none.
Retrying& retryingOf(Courier& c, PrMailAccountId account) {
    for (Retrying& entry : c.retrying) {
        if (entry.account == account)
            return entry;
    }
    c.retrying.push(Retrying{.account = account});
    return c.retrying.last();
}

// Follows the connections in a row of the account of `notice` that failed (PrMailEvent::tries), and asks the user once
// the run is long enough. A run ends with a loss that is no failure, which counts none, or a count that starts again.
void noteConnectTries(Courier& c, const MailNotice& notice) {
    if (notice.kind != PrMailEventKind_State || notice.state != PrMailState_Offline)
        return;
    Retrying& entry = retryingOf(c, notice.account);
    if (notice.tries == 0) {
        entry.connectTries = 0;
        entry.connectAsked = false;
        return;
    }
    if (notice.tries <= entry.connectTries)
        entry.connectAsked = false;
    entry.connectTries = notice.tries;
    entry.connectWhy = notice.text;
    if (entry.connectTries >= kAskAfterTries && !entry.connectAsked) {
        entry.connectAsked = true;
        c.retryRequested = true;
    }
}

// Has `account` connect and send again at once, and starts its runs of failures afresh.
void tryAccountNow(Courier& c, PrMailAccountId account) {
    Retrying& entry = retryingOf(c, account);
    entry = Retrying{.account = account};
    if (c.tryNow)
        c.tryNow(account);
}

} // namespace

bool storeTook(Courier& c, PrMailAccountId account, PrStringView what, bool took, ProblemSource source) {
    PrStatus status = prMailStoreStatus(c.store);
    if (!took && status != PrStatus_Ok)
        reportProblem(c, account, what, format("the store could not save it ({})", prStatusName(status)), source);
    return took;
}

void noteFailedWork(Courier& c, const MailNotice& notice) {
    if (notice.status == PrStatus_Ok)
        return;
    bool users = notice.work == PrMailWork_SetFlags || notice.work == PrMailWork_Move ||
        notice.work == PrMailWork_DiscardDraft || notice.work == PrMailWork_Append;
    reportProblem(c, notice.account, workDescription(notice.work, notice.folder), notice.text,
        users ? ProblemSource_User : ProblemSource_Background);
}

void noteProblem(Courier& c, const MailNotice& notice) {
    noteConnectTries(c, notice);
    switch (notice.kind) {
        case PrMailEventKind_Finished:
            noteFailedWork(c, notice);
            break;
        case PrMailEventKind_State:
            if (notice.state == PrMailState_Refused)
                reportProblem(c, notice.account, "signing in", notice.text, ProblemSource_Background);
            else if (notice.state == PrMailState_Held)
                reportProblem(c, notice.account, "starting", notice.text, ProblemSource_Background);
            else if (notice.state == PrMailState_Offline && !notice.text.isEmpty())
                reportProblem(c, notice.account, "connecting", notice.text, ProblemSource_Background);
            break;
        default:
            break;
    }
}

void buildStoreStatus(Courier& c, PrLayoutNode bar) {
    PrLayoutNode trigger = kPrLayoutNodeNone;
    if (c.storeStatus == PrStatus_Ok) {
        trigger = prKitBox(c.kit, bar, {.key = prHashString("store.status.anchor", 0)}, {});
    } else {
        PrKitButton button{
            .key = prHashString("store.status.anchor", 0),
            .text = "Mail not saved",
            .icon = PrIconKind_Alert,
        };
        trigger = prKitButton(c.kit, bar, button, {.variant = PrKitButtonVariant_Ghost, .size = PrKitControlSize_Sm});
        if (prKitActivated(c.kit, trigger))
            c.storeStatusRequested = true;
    }
    if (c.storeStatusRequested)
        prKitSetOpen(c.kit, trigger, true);
    c.storeStatusRequested = false;
    PrLayoutNode body = prKitDialog(c.kit, trigger,
        {.key = prHashString("store.status", 0), .title = "Courier Cannot Save Your Mail"}, {.width = 480});
    if (body == kPrLayoutNodeNone)
        return;
    prKitLabel(c.kit, body, {.text = storeStatusText(c.storeStatus)}, {.wrap = PrKitWrap_Wrap});
    // Damage stays until a repair, which the dialog offers in place of going on without one.
    bool repairable = c.storeStatus == PrStatus_InvalidData && c.repairStore;
    PrLayoutNode footer = prKitDialogFooter(c.kit, body);
    bool quitting = false;
    if (c.quit) {
        PrKitButton quit{.key = prHashString("store.status.quit", 0), .text = "Quit Courier"};
        quitting = prKitActivated(c.kit, prKitButton(c.kit, footer, quit, {}));
    }
    prKitSpacer(c.kit, footer, {});
    PrKitButton keep{.key = prHashString("store.status.keep", 0), .text = "Continue"};
    PrKitButtonVariant keepVariant = repairable ? PrKitButtonVariant_Default : PrKitButtonVariant_Primary;
    bool kept = prKitActivated(c.kit, prKitButton(c.kit, footer, keep, {.variant = keepVariant}));
    bool repairing = false;
    if (repairable) {
        PrKitButton repair{.key = prHashString("store.status.repair", 0), .text = "Repair"};
        repairing = prKitActivated(c.kit, prKitButton(c.kit, footer, repair, {.variant = PrKitButtonVariant_Primary}));
    }
    if (kept || quitting || repairing)
        prKitSetOpen(c.kit, trigger, false);
    // Quitting asks first about a draft that cannot be saved, as every other way to quit does.
    if (quitting && closeRequested(c))
        c.quit();
    else if (repairing)
        repairStore(c);
}

void buildProblems(Courier& c, PrLayoutNode bar) {
    Array<HeldMessage> held = heldMessages(c);
    if (c.problems.isEmpty() && held.isEmpty()) {
        c.problemsRequested = false;
        return;
    }
    uint32_t total = c.problems.count() + held.count();
    String count = total == 1 ? String("1 problem") : format("{} problems", total);
    PrKitButton button{.key = prHashString("problems", 0), .text = count, .icon = PrIconKind_Alert};
    PrLayoutNode trigger =
        prKitButton(c.kit, bar, button, {.variant = PrKitButtonVariant_Ghost, .size = PrKitControlSize_Sm});
    if (prKitActivated(c.kit, trigger) || c.problemsRequested)
        prKitSetOpen(c.kit, trigger, true);
    c.problemsRequested = false;
    PrLayoutNode body = prKitDialog(c.kit, trigger, {.key = prHashString("problems.dialog", 0), .title = "Problems"},
        {.width = 680});
    if (body == kPrLayoutNodeNone)
        return;
    PrLayoutNode list = prKitBox(c.kit, body, {}, {
        .direction = PrKitDirection_Column,
        .overflow = PrKitOverflow_ScrollY,
        .gap = kPrKitSpace4,
        .place = {.maxHeight = prKitPx(360), .flex = PrKitFlex_Fixed},
    });
    // The held messages come first, each offering to send it again, to edit it, or to give it up. Each action takes the
    // message off the list, which the store, read again, shows.
    for (const HeldMessage& message : held) {
        PrLayoutNode entry = prKitBox(c.kit, list, {}, {.direction = PrKitDirection_Column, .gap = kPrKitSpace1});
        prKitLabel(c.kit, entry, {.text = accountName(c, message.account)},
            {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted});
        PrStringView doing = "sending";
        if (message.kind == PrMailHandoffKind_Draft)
            doing = "saving the draft";
        else if (message.kind == PrMailHandoffKind_Sent)
            doing = "saving to Sent the copy of";
        prKitLabel(c.kit, entry, {.text = format("{} \"{}\"", doing, message.subject)}, {});
        prKitLabel(c.kit, entry, {.text = message.reason}, {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Danger});
        PrLayoutNode actions = prKitBox(c.kit, entry, {}, {.direction = PrKitDirection_Row, .gap = kPrKitSpace2});
        uint64_t number = prHashString(message.messageId, 0);
        PrKitButton retry{.key = messageKey("held.retry", message.account, number), .text = "Try Again"};
        PrKitButton discard{.key = messageKey("held.discard", message.account, number), .text = "Discard"};
        if (prKitActivated(c.kit, prKitButton(c.kit, actions, retry, {.size = PrKitControlSize_Sm})))
            retryHeld(c, message.messageId);
        // A copy for Sent is of a message that went: there is nothing to edit.
        if (message.kind != PrMailHandoffKind_Sent) {
            PrKitButton edit{
                .key = messageKey("held.edit", message.account, number),
                .text = "Edit",
                .disabled = c.composing,
            };
            if (prKitActivated(c.kit, prKitButton(c.kit, actions, edit, {.size = PrKitControlSize_Sm})))
                editHeld(c, message.account, message.messageId);
        }
        if (prKitActivated(c.kit, prKitButton(c.kit, actions, discard, {.size = PrKitControlSize_Sm})))
            discardHeld(c, message.messageId);
    }
    // Then the problems, most recent first.
    for (uint32_t i = c.problems.count(); i-- > 0;) {
        const Problem& problem = c.problems[i];
        PrLayoutNode entry = prKitBox(c.kit, list, {}, {.direction = PrKitDirection_Column, .gap = kPrKitSpace1});
        String heading = format("{}   {}", formatted(c.formats.seconds, problem.time), accountName(c, problem.account));
        if (problem.count > 1)
            formatTo(heading, "   {} times", problem.count);
        prKitLabel(c.kit, entry, {.text = heading}, {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted});
        prKitLabel(c.kit, entry, {.text = problem.what}, {});
        prKitLabel(c.kit, entry, {.text = problem.text}, {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Danger});
    }
    prKitLabel(c.kit, body, {
        .text = "Courier logs each connection's protocol to a directory that the environment "
            "variable COURIER_TRACE names, leaving out what signs in.",
    }, {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted});
    PrLayoutNode footer = prKitDialogFooter(c.kit, body);
    PrKitButton clear{.key = prHashString("problems.clear", 0), .text = "Clear"};
    bool cleared = prKitActivated(c.kit, prKitButton(c.kit, footer, clear, {}));
    prKitSpacer(c.kit, footer, {});
    PrKitButton copy{.key = prHashString("problems.copy", 0), .text = "Copy", .icon = PrIconKind_Copy};
    if (prKitActivated(c.kit, prKitButton(c.kit, footer, copy, {.variant = PrKitButtonVariant_Primary})) && c.app) {
        String report = problemsReport(c);
        prAppDataWriteText(c.app, kPrAppDataSourceClipboard, report.view());
    }
    // Clearing empties the list that the dialog shows, so do it after the dialog is built.
    if (cleared) {
        c.problems.clear();
        prKitSetOpen(c.kit, trigger, false);
    }
}

void buildRetrying(Courier& c, PrLayoutNode bar) {
    PrLayoutNode trigger = prKitBox(c.kit, bar, {.key = prHashString("retry.anchor", 0)}, {});
    if (c.retryRequested)
        prKitSetOpen(c.kit, trigger, true);
    c.retryRequested = false;
    PrLayoutNode body = prKitDialog(c.kit, trigger, {.key = prHashString("retry.dialog", 0), .title = "Still Trying"},
        {.width = 560});
    if (body == kPrLayoutNodeNone)
        return;
    bool any = false, closing = false;
    for (uint32_t i = 0; i < c.retrying.count(); ++i) {
        // An action may change the entries, so each is read by index, and copied.
        Retrying entry = c.retrying[i];
        // A run of failures is shown until the account reaches its server again.
        const MailNotice* latest = c.states.get(entry.account);
        bool reached = latest != nullptr && latest->state == PrMailState_Ready;
        bool connecting = entry.connectTries >= kAskAfterTries && !reached;
        bool sending = entry.sendTries >= kAskAfterTries;
        if (!connecting && !sending)
            continue;
        any = true;
        PrLayoutNode section = prKitBox(c.kit, body, {}, {.direction = PrKitDirection_Column, .gap = kPrKitSpace1});
        prKitLabel(c.kit, section, {.text = accountName(c, entry.account)},
            {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted});
        if (connecting) {
            prKitLabel(c.kit, section, {
                .text = format("Courier has tried {} times to reach the server, and keeps trying.", entry.connectTries),
            }, {.wrap = PrKitWrap_Wrap});
            prKitLabel(c.kit, section, {.text = entry.connectWhy},
                {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Danger, .wrap = PrKitWrap_Wrap});
        }
        if (sending) {
            prKitLabel(c.kit, section,
                {.text = format("Courier has tried {} times to send, and keeps trying.", entry.sendTries)},
                {.wrap = PrKitWrap_Wrap});
            prKitLabel(c.kit, section, {.text = entry.sendWhy},
                {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Danger, .wrap = PrKitWrap_Wrap});
            // The messages that wait to go, each of which the user may edit as a draft again, or give up.
            Array<PrMailHandoff> sends(c.view != nullptr ? prMailViewHandoffs(c.view, entry.account, nullptr, 0) : 0);
            if (c.view != nullptr)
                prMailViewHandoffs(c.view, entry.account, sends.data(), sends.count());
            for (const PrMailHandoff& send : sends) {
                if (send.kind != PrMailHandoffKind_Submit || send.held)
                    continue;
                uint64_t number = prHashString(send.messageId, 0);
                PrLayoutNode row = prKitBox(c.kit, section, {}, {
                    .direction = PrKitDirection_Row,
                    .align = PrKitAlign_Center,
                    .gap = kPrKitSpace2,
                });
                prKitLabel(c.kit, row, {.text = format("\"{}\"", subjectOf(send.bytes))}, {.wrap = PrKitWrap_Ellipsis});
                prKitSpacer(c.kit, row, {});
                PrKitButton edit{
                    .key = messageKey("retry.edit", entry.account, number),
                    .text = "Edit",
                    .disabled = c.composing,
                };
                PrKitButton discard{.key = messageKey("retry.discard", entry.account, number), .text = "Discard"};
                // The dialog stays open on a message that could not be edited, where the problem shows.
                if (prKitActivated(c.kit, prKitButton(c.kit, row, edit, {.size = PrKitControlSize_Sm})) &&
                        editHeld(c, entry.account, send.messageId))
                    closing = true;
                if (prKitActivated(c.kit, prKitButton(c.kit, row, discard, {.size = PrKitControlSize_Sm})))
                    discardHeld(c, send.messageId);
            }
        }
        PrKitButton now{.key = prHashString("retry.now", entry.account), .text = sending ? "Send Now" : "Try Now"};
        PrLayoutNode actions = prKitBox(c.kit, section, {}, {.direction = PrKitDirection_Row, .gap = kPrKitSpace2});
        if (prKitActivated(c.kit, prKitButton(c.kit, actions, now, {.size = PrKitControlSize_Sm}))) {
            tryAccountNow(c, entry.account);
            closing = true;
        }
    }
    PrLayoutNode footer = prKitDialogFooter(c.kit, body);
    prKitSpacer(c.kit, footer, {});
    PrKitButton keep{.key = prHashString("retry.keep", 0), .text = "Keep Trying"};
    bool kept = prKitActivated(c.kit, prKitButton(c.kit, footer, keep, {.variant = PrKitButtonVariant_Primary}));
    // A dialog with nothing left to ask about, as once every run ended, closes.
    if (kept || closing || !any)
        prKitSetOpen(c.kit, trigger, false);
}

void reportProblem(Courier& c, PrMailAccountId account, PrStringView what, PrStringView text, ProblemSource source) {
    bool interactive = source == ProblemSource_User;
    PrTimeSystem now = prClockSystemNow(c.clock);
    if (!c.problems.isEmpty()) {
        Problem& last = c.problems.last();
        if (last.account == account && last.what == what && last.text == text) {
            ++last.count;
            last.time = now;
            c.problemsRequested = c.problemsRequested || interactive;
            return;
        }
    }
    // Drop the oldest problems once there are many.
    constexpr uint32_t kKept = 200;
    if (c.problems.count() == kKept)
        c.problems.erase(0);
    c.problems.push(Problem{.account = account, .time = now, .what = what, .text = text});
    c.problemsRequested = c.problemsRequested || interactive;
}

void noteStoreStatus(Courier& c, PrStatus status) {
    if (status == c.storeStatus)
        return;
    c.storeStatus = status;
    c.storeStatusRequested = status != PrStatus_Ok;
    if (status == PrStatus_Ok)
        return;
    reportProblem(c, 0, "saving your mail", storeStatusText(status), ProblemSource_Background);
}

String storeStatusText(PrStatus status) {
    switch (status) {
        case PrStatus_InvalidData:
            return String("Part of the mail that Courier keeps on this computer is damaged, so changes to it cannot be "
                "saved. The rest of your mail is unaffected, and so is the mail on your servers.");
        default:
            return format("The disk did not save a change to the mail that Courier keeps on this computer ({}). If the "
                "disk is full, free some space: until then, changes may be lost.", prStatusName(status));
    }
}

Array<HeldMessage> heldMessages(Courier& c) {
    Array<HeldMessage> held;
    if (c.view == nullptr)
        return held;
    for (const Account& from : c.profile.accounts) {
        Array<PrMailHandoff> handoffs(prMailViewHandoffs(c.view, from.id, nullptr, 0));
        prMailViewHandoffs(c.view, from.id, handoffs.data(), handoffs.count());
        for (const PrMailHandoff& handoff : handoffs) {
            if (!handoff.held)
                continue;
            held.push(HeldMessage{
                .account = from.id,
                .kind = handoff.kind,
                .messageId = handoff.messageId,
                .reason = handoff.reason,
                .subject = subjectOf(handoff.bytes),
            });
        }
    }
    return held;
}

void retryHeld(Courier& c, PrStringView messageId) {
    if (c.store == nullptr || !prMailStoreRetry(c.store, messageId))
        reportProblem(c, 0, "trying a message again", "the store no longer holds it, or could not be written",
            ProblemSource_User);
    c.stale = true;
}

bool editHeld(Courier& c, PrMailAccountId account, PrStringView messageId) {
    if (c.composing || c.editor == nullptr || c.store == nullptr)
        return false;
    PrMailView* view = prMailStoreView(c.store);
    Array<PrMailHandoff> handoffs(prMailViewHandoffs(view, account, nullptr, 0));
    prMailViewHandoffs(view, account, handoffs.data(), handoffs.count());
    String bytes;
    for (const PrMailHandoff& handoff : handoffs) {
        if (handoff.messageId == messageId)
            bytes = prStringFromBytes(handoff.bytes);
    }
    prMailViewRelease(view);
    c.stale = true;
    if (bytes.isEmpty()) {
        reportProblem(c, account, "editing a message", "the store no longer holds it", ProblemSource_User);
        return false;
    }
    PrMimeMessage* message = prMimeMessageCreate(bytes.view());
    PrTextBuffer text = {};
    uint32_t plain = prMimeMessageFindText(message, "text/plain");
    if (plain != kPrMimePartNone)
        prMimePartText(&prMimeMessageParts(message)[plain], &text);
    bool opened = openDraft(c, PrMailCompose_Continue, message, prTextBufferView(&text), account);
    prTextBufferReset(&text);
    prMimeMessageDestroy(message);
    if (!opened) {
        reportProblem(c, account, "editing a message", "the editor could not open it", ProblemSource_User);
        return false;
    }
    // The draft keeps the message's Message-ID, so its save replaces the held message in the store: until then, the
    // store holds the message as it was.
    String why;
    if (!saveDraft(c, ProblemSource_User, &why)) {
        closeDraft(c);
        reportProblem(c, account, "editing a message", format("the draft could not be saved: {}", why),
            ProblemSource_User);
        return false;
    }
    return true;
}

void discardHeld(Courier& c, PrStringView messageId) {
    if (c.store == nullptr || !prMailStoreDiscard(c.store, messageId))
        reportProblem(c, 0, "discarding a message", "the store could not be written", ProblemSource_User);
    c.stale = true;
}

String problemsReport(Courier& c) {
    String report;
    for (const Problem& problem : c.problems) {
        PrDateTime when = localTime(c, problem.time);
        formatTo(report, "{}-{:02}-{:02} {:02}:{:02}:{:02}  {}  {}: {}", when.year, when.month, when.day, when.hour,
            when.minute, when.second, accountName(c, problem.account), problem.what, problem.text);
        if (problem.count > 1)
            formatTo(report, " ({} times)", problem.count);
        report.append('\n');
    }
    return report;
}

uint64_t messageKey(PrStringView name, PrMailAccountId account, uint64_t number) {
    return prHashMixKeys(prHashString(name, account), number);
}

void applySent(Courier& c, const MailNotice& notice) {
    c.stale = true;
    PrMailAccountId account = notice.account;
    PrStringView reason = notice.text;
    // A run of tries that fail, a message left waiting, asks the user once it is long enough, and ends once the server
    // decides a message, or the sender counts from the first again, as once the computer wakes or the account starts
    // again.
    Retrying& entry = retryingOf(c, account);
    if (notice.outcome == PrMailSendOutcome_Deferred) {
        if (notice.tries <= 1)
            entry.sendAsked = false;
        entry.sendTries = notice.tries;
        entry.sendWhy = reason;
        if (notice.tries >= kAskAfterTries && !entry.sendAsked) {
            entry.sendAsked = true;
            c.retryRequested = true;
        }
    } else {
        entry.sendTries = 0;
        entry.sendAsked = false;
    }
    switch (notice.outcome) {
        case PrMailSendOutcome_Sent:
            if (!reason.isEmpty())
                reportProblem(c, account, "sending a message", reason, ProblemSource_Background);
            break;
        case PrMailSendOutcome_Deferred:
            reportProblem(c, account, "sending a message", format("{}; it is tried again shortly", reason),
                ProblemSource_Background);
            break;
        default:
            // A held message waits for the user in the problems dialog.
            reportProblem(c, account, "sending a message", reason, ProblemSource_User);
            break;
    }
}

} // namespace courier
