// Courier's drafts: writing, saving and sending a draft, and the files that the user attaches to it.

#include "apps/courier/drafts.h"

#include "pr/app_data.h"
#include "pr/date_time.h"
#include "pr/hash.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_input.h"
#include "pr/kit_menu.h"
#include "pr/kit_text.h"
#include "pr/layout_tree.h"
#include "pr/mime_format.h"
#include "pr/mime_header.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/text_edit.h"
#include "pr/time.h"

#include "apps/courier/format.h"
#include "apps/courier/problems.h"
#include "apps/courier/reader.h"

namespace courier {

namespace {

// The state for reading files chosen in an Open dialog: the draft they attach to, and how many remain unread.
struct AttachRead {
    Courier* c;
    uint64_t generation;
    PrAppDataSource source;
    uint32_t remaining;
};

// A file from an Open dialog, being read.
struct FileRead {
    AttachRead* read;
    String name;
};

void fileRead(void* PR_NULLABLE context, PrStatus status, PrByteView bytes) {
    FileRead* file = static_cast<FileRead*>(context);
    AttachRead* read = file->read;
    Courier& c = *read->c;
    if (c.composing && c.draftGeneration == read->generation) {
        --c.attaching;
        if (status == PrStatus_Ok)
            attachFile(c, file->name, prStringFromBytes(bytes));
        else
            c.composeStatus = format("{} could not be read", file->name);
    }
    delete file;
    if (--read->remaining == 0) {
        prAppDataRelease(c.app, read->source);
        delete read;
    }
    if (c.ui != nullptr)
        prUiRequestFrame(c.ui);
}

void filesListed(void* PR_NULLABLE context, PrStatus status, const PrAppDataFile* PR_NULLABLE files, uint32_t count) {
    AttachRead* read = static_cast<AttachRead*>(context);
    Courier& c = *read->c;
    // The listing that filesChosen counted is done; each file read counts from here.
    bool current = c.composing && c.draftGeneration == read->generation;
    if (current && c.attaching != 0)
        --c.attaching;
    if (current && status != PrStatus_Ok)
        c.composeStatus = "The chosen files could not be read.";
    if (c.ui != nullptr)
        prUiRequestFrame(c.ui);
    uint32_t regular = 0;
    for (uint32_t i = 0; status == PrStatus_Ok && i < count; ++i)
        regular += files[i].directory ? 0 : 1;
    if (regular == 0) {
        prAppDataRelease(c.app, read->source);
        delete read;
        return;
    }
    read->remaining = regular;
    for (uint32_t i = 0; i < count; ++i) {
        if (files[i].directory)
            continue;
        FileRead* file = new FileRead{.read = read, .name = files[i].name};
        if (current)
            ++c.attaching;
        prAppDataReadFile(c.app, read->source, i, 0, files[i].size, fileRead, file);
    }
}

void filesChosen(void* PR_NULLABLE context, PrStatus status, PrAppDataSource source) {
    AttachRead* read = static_cast<AttachRead*>(context);
    // No source is the user's cancel; a failure, the dialog's, which the draft says.
    Courier& c = *read->c;
    if (status != PrStatus_Ok && c.composing && c.draftGeneration == read->generation) {
        c.composeStatus = "Files cannot be chosen here.";
        if (c.ui != nullptr)
            prUiRequestFrame(c.ui);
    }
    if (status != PrStatus_Ok || source == 0) {
        delete read;
        return;
    }
    read->source = source;
    // The chosen files are the draft's from now on, though their listing comes later: the draft waits for them, so that
    // it is not sent without them.
    if (c.composing && c.draftGeneration == read->generation)
        ++c.attaching;
    prAppDataRetain(c.app, source);
    prAppDataReadFiles(c.app, source, filesListed, read);
}

// Adds a line to the draft's header: the field name, and a text field that edits `value`.
void fieldLine(Courier& c, PrLayoutNode parent, PrStringView name, String& value) {
    PrUiKey key = prHashString(name, 0);
    PrLayoutNode row =
        prKitBox(c.kit, parent, {.key = key}, {.direction = PrKitDirection_Row, .align = PrKitAlign_Center, .gap = 8});
    PrLayoutNode label =
        prKitLabel(c.kit, row, {.text = name}, {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted});
    prKitPlace(c.kit, label, {.width = prKitPx(56), .flex = PrKitFlex_Fixed});
    PrLayoutNode field = prKitTextField(c.kit, row, {.key = key, .text = value}, {});
    PrStringView text{};
    if (prKitTextChanged(c.kit, field, &text))
        value = text;
}

// Returns how the From line names `account`: its name and address, or its address alone.
String fromLabel(const Account& account) {
    if (account.name.isEmpty())
        return String(account.address);
    return format("{} <{}>", account.name, account.address);
}

// Adds the draft's From line: a select of the accounts, showing the one that the draft is from.
void fromLine(Courier& c, PrLayoutNode parent) {
    PrUiKey key = prHashString("From", 0);
    PrLayoutNode row =
        prKitBox(c.kit, parent, {.key = key}, {.direction = PrKitDirection_Row, .align = PrKitAlign_Center, .gap = 8});
    PrLayoutNode label =
        prKitLabel(c.kit, row, {.text = "From"}, {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted});
    prKitPlace(c.kit, label, {.width = prKitPx(56), .flex = PrKitFlex_Fixed});
    const Account* chosen = findAccount(c.profile, c.draft.account);
    String shown = chosen != nullptr ? fromLabel(*chosen) : String();
    PrLayoutNode select = prKitSelect(c.kit, row, {.key = key, .label = shown}, {});
    PrLayoutNode menu = prKitSelectMenu(c.kit, select);
    if (menu == kPrLayoutNodeNone)
        return;
    for (const Account& account : c.profile.accounts) {
        String text = fromLabel(account);
        PrLayoutNode item = prKitMenuItem(c.kit, menu, {
            .key = prHashString("account", account.id),
            .text = text,
            .checked = chosen != nullptr && account.id == chosen->id,
        }, {});
        if (prKitActivated(c.kit, item))
            setDraftAccount(c, account.id);
    }
}

// Gives `draft` a new Message-ID in the domain of `address`, the address that it is from.
void newMessageId(Draft& draft, PrStringView address) {
    PrTextBuffer id = {};
    prMailDraftNewMessageId(prStringFrom(address, prStringFindByte(address, '@') + 1), &id);
    draft.messageId = prTextBufferView(&id);
    prTextBufferReset(&id);
}

// Removes `account`'s copies of the draft `messageId` from its Drafts folder on the server, if the account has an
// session. One that no session runs for, as offline, stays a draft there, which the user may delete.
void discardServerDraft(Courier& c, PrMailAccountId account, PrStringView messageId) {
    PrMailSession* const* engine = c.sessions.get(account);
    if (engine != nullptr && *engine != nullptr)
        prMailSessionDiscardDraft(*engine, messageId);
}

// Removes what was saved of the draft `messageId` from `account`: its handoff, and its copies on the server. A failure
// of the store is a problem of `source`.
void discardSaves(Courier& c, PrMailAccountId account, PrStringView messageId, ProblemSource source) {
    if (c.store != nullptr && !prMailStoreDiscard(c.store, messageId))
        reportProblem(c, account, "discarding a draft", "the store could not be written", source);
    discardServerDraft(c, account, messageId);
}

} // namespace

void buildDraft(Courier& c, PrLayoutNode pane) {
    PrLayoutNode header = prKitBox(c.kit, pane, {.key = prHashString("draft.header", 0)},
        {.gap = 6, .padding = {12, 16, 10, 16}, .place = {.flex = PrKitFlex_Fixed}});
    fromLine(c, header);
    fieldLine(c, header, "To", c.draft.to);
    fieldLine(c, header, "Cc", c.draft.cc);
    fieldLine(c, header, "Bcc", c.draft.bcc);
    fieldLine(c, header, "Subject", c.draft.subject);
    // Each attachment is a button that removes it.
    if (!c.draft.attachments.isEmpty()) {
        PrLayoutNode row = prKitBox(c.kit, header, {.key = prHashString("draft.attachments", 0)},
            {.direction = PrKitDirection_Row, .align = PrKitAlign_Center, .wrap = true, .gap = 6});
        prKitLabel(c.kit, row, {.text = "Attached"}, {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted});
        uint32_t removed = c.draft.attachments.count();
        for (uint32_t i = 0; i < c.draft.attachments.count(); ++i) {
            PrLayoutNode button = prKitButton(c.kit, row, {
                .key = prHashString("remove", i),
                .text = c.draft.attachments[i].filename,
                .icon = PrIconKind_Close,
            }, {.variant = PrKitButtonVariant_Ghost, .size = PrKitControlSize_Sm});
            if (prKitActivated(c.kit, button))
                removed = i;
        }
        if (removed != c.draft.attachments.count())
            removeAttachment(c, removed);
    }
    PrLayoutNode buttons = prKitBox(c.kit, header, {.key = prHashString("draft.buttons", 0)},
        {.direction = PrKitDirection_Row, .align = PrKitAlign_Center, .gap = 8});
    PrLayoutNode send = prKitButton(c.kit, buttons,
        {.key = prHashString("send", 0), .text = "Send", .disabled = c.attaching != 0},
        {.variant = PrKitButtonVariant_Primary});
    PrLayoutNode attach = prKitButton(c.kit, buttons, {.key = prHashString("attach", 0), .text = "Attach"},
        {.variant = PrKitButtonVariant_Default});
    if (prKitActivated(c.kit, attach))
        chooseAttachments(c);
    PrLayoutNode discard = prKitButton(c.kit, buttons, {.key = prHashString("discard", 0), .text = "Discard"},
        {.variant = PrKitButtonVariant_Ghost});
    if (!c.composeStatus.isEmpty())
        prKitLabel(c.kit, buttons, {.text = c.composeStatus},
            {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Danger});
    prKitDivider(c.kit, pane, {});
    c.editorBox = prKitBox(c.kit, pane, {.key = prHashString("draft.text", 0)}, {.place = {.flex = PrKitFlex_Fill}});
    if (c.editor != nullptr) {
        PrUiPalette palette = prKitUiPalette(&c.kit->theme.palette);
        prTextEditorFrame(c.editor, c.editorBox, c.editorExtent, &palette);
    }
    if (prKitActivated(c.kit, send))
        sendDraft(c);
    else if (prKitActivated(c.kit, discard))
        discardDraft(c);
}

void startDraft(Courier& c, PrMailCompose kind) {
    bool fromMessage = kind != PrMailCompose_New;
    if (c.composing || c.editor == nullptr || (fromMessage && !c.reading.loaded))
        return;
    // The draft is from the shown account, which holds the message that it answers, until the user chooses another.
    if (!openDraft(c, kind, fromMessage ? c.reading.message : nullptr, c.reading.text, c.account))
        reportProblem(c, c.account, "opening a draft", "the editor could not open it", ProblemSource_User);
}

bool openDraft(Courier& c, PrMailCompose kind, const PrMimeMessage* PR_NULLABLE original, PrStringView text,
        PrMailAccountId account) {
    const Account* from = findAccount(c.profile, account);
    PrStringView own = from != nullptr ? from->address.view() : PrStringView{};
    c.draft = draftFrom(kind, original, text, own);
    c.draft.account = account;
    // A draft that does not continue a saved one gets the Message-ID that its saves and its message share, and the date
    // of its saves: one for all of them, so that a save of an unchanged draft writes the same bytes.
    if (c.draft.messageId.isEmpty())
        newMessageId(c.draft, own);
    if (c.draft.date.year == 0) {
        PrTimeSystem now = prTimeSystemNow();
        c.draft.date = localTime(c, now);
    }
    c.draftSaved.clear();
    c.draftSavedAt = prTimeMonotonicMilliseconds();
    PrTextEditorDocumentDesc desc{.text = c.draft.body, .name = "message.txt"};
    if (prTextEditorDocumentCreate(c.editor, &desc, &c.draftText) != PrStatus_Ok) {
        c.draft = Draft{};
        return false;
    }
    prTextEditorShow(c.editor, c.draftText);
    c.composing = true;
    ++c.draftGeneration;
    c.composeStatus.clear();
    return true;
}

void sendDraft(Courier& c) {
    if (!c.composing || c.draftText == nullptr)
        return;
    // A file that the user chose is part of the message, so the message waits for it to be read.
    if (c.attaching != 0) {
        c.composeStatus = "Waiting for the attachments to be read.";
        return;
    }
    PrStringView body = prTextEditBufferText(prTextEditorDocumentBuffer(c.draftText));
    const Account* chosen = findAccount(c.profile, c.draft.account);
    if (chosen == nullptr) {
        c.composeStatus = "Choose the account to send from.";
        return;
    }
    const Account& account = *chosen;
    PrMimeAddress from = {.name = account.name, .address = account.address, .group = ""};
    PrTimeSystem now = prTimeSystemNow();
    PrStringView address = account.address;
    PrStringView domain = prStringFrom(address, prStringFindByte(address, '@') + 1);
    WrittenDraft message;
    String error;
    PrDateTime date = localTime(c, now);
    if (!draftWrite(c.draft, body, PrMailDraftUse_Send, from, date, domain, &message, &error)) {
        c.composeStatus = error;
        return;
    }
    // The message is the store's from here: it goes as soon as the account's sender can send it, whether Courier stays
    // open or not. It shares the draft's Message-ID, so the same write replaces the draft's handoff.
    if (c.store == nullptr) {
        c.composeStatus = "the mail could not be opened";
        return;
    }
    Array<PrStringView> recipients;
    for (const String& recipient : message.recipients)
        recipients.push(recipient.view());
    PrMailHandoffDesc handoff{
        .account = account.id,
        .kind = PrMailHandoffKind_Submit,
        .bytes = prStringBytes(message.bytes.view()),
        .from = message.from,
        .recipients = recipients.data(),
        .recipientCount = recipients.count(),
    };
    if (!prMailStoreHandoff(c.store, &handoff)) {
        c.composeStatus = "the message could not be saved to send: the store could not be written";
        reportProblem(c, account.id, "sending a message", "the store could not be written", ProblemSource_User);
        return;
    }
    // The draft's copies on the server go too.
    discardServerDraft(c, account.id, c.draft.messageId);
    closeDraft(c);
    c.stale = true;
}

bool saveDraft(Courier& c, ProblemSource source, String* PR_NULLABLE why) {
    c.draftSavedAt = prTimeMonotonicMilliseconds();
    auto unsaved = [&](PrStringView reason) {
        if (why != nullptr)
            *why = String(reason);
        return false;
    };
    if (!c.composing || c.draftText == nullptr)
        return true;
    if (c.store == nullptr)
        return unsaved("the mail could not be opened");
    // What the draft's status says, as a send's failure, stays: the draft says what to do only when it has nothing to
    // say.
    const Account* chosen = findAccount(c.profile, c.draft.account);
    if (chosen == nullptr) {
        if (c.composeStatus.isEmpty())
            c.composeStatus = "Choose the account to save the draft in.";
        return unsaved("no account is chosen for it");
    }
    const Account& account = *chosen;
    PrStringView body = prTextEditBufferText(prTextEditorDocumentBuffer(c.draftText));
    PrMimeAddress from = {.name = account.name, .address = account.address, .group = ""};
    WrittenDraft message;
    String error;
    if (!draftWrite(c.draft, body, PrMailDraftUse_Save, from, c.draft.date, "", &message, &error))
        return unsaved(error);
    if (message.bytes == c.draftSaved)
        return true;
    // The store keeps the draft, and the account's session saves it to the server's Drafts.
    PrMailHandoffDesc handoff{
        .account = account.id,
        .kind = PrMailHandoffKind_Draft,
        .bytes = prStringBytes(message.bytes.view()),
    };
    if (!prMailStoreHandoff(c.store, &handoff)) {
        reportProblem(c, account.id, "saving a draft", "the store could not be written", source);
        return unsaved("the store could not be written");
    }
    c.draftSaved = static_cast<String&&>(message.bytes);
    c.stale = true;
    return true;
}

void autosaveDraft(Courier& c, double time) {
    if (!c.composing)
        return;
    double since = prTimeMonotonicMilliseconds() - c.draftSavedAt;
    if (since >= kAutosaveSeconds * 1000) {
        saveDraft(c, ProblemSource_Background);
        since = 0;
    }
    if (c.ui != nullptr)
        prUiRequestFrameAt(c.ui, time + (kAutosaveSeconds * 1000 - since) / 1000);
}

void closeDraft(Courier& c) {
    if (c.draftText != nullptr)
        prTextEditorDocumentDestroy(c.draftText);
    c.draftText = nullptr;
    c.composing = false;
    // Files still being read belong to no draft now (draftGeneration).
    c.attaching = 0;
    c.draft = Draft{};
    c.draftSaved.clear();
    c.composeStatus.clear();
}

void setDraftAccount(Courier& c, PrMailAccountId account) {
    if (!c.composing || account == c.draft.account)
        return;
    PrMailAccountId was = c.draft.account;
    String wasId = c.draft.messageId;
    c.draft.account = account;
    c.draftSaved.clear();
    // The Message-ID names the domain of the account that the draft is from, and the account that it left would tie the
    // two together for whoever reads it.
    if (const Account* record = findAccount(c.profile, account))
        newMessageId(c.draft, record->address);
    // The user chose the account, so a save that fails says so at once, beside the draft.
    String why;
    if (!saveDraft(c, ProblemSource_User, &why)) {
        c.composeStatus = format("Not saved in this account yet: {}.", why);
        return;
    }
    c.composeStatus.clear();
    if (was != 0)
        discardSaves(c, was, wasId, ProblemSource_Background);
}

void discardDraft(Courier& c) {
    if (c.composing && c.draft.account != 0)
        discardSaves(c, c.draft.account, c.draft.messageId, ProblemSource_User);
    closeDraft(c);
}

void attachFile(Courier& c, PrStringView name, PrStringView bytes) {
    PrMimeFormat format = prMimeFormatFromBytes(prStringBytes(bytes), name);
    c.draft.attachments.push(Attachment{.filename = name, .type = prMimeFormatInfo(format).type, .bytes = bytes});
}

void removeAttachment(Courier& c, uint32_t index) {
    if (index < c.draft.attachments.count())
        c.draft.attachments.erase(index);
}

void chooseAttachments(Courier& c) {
    if (!c.composing || c.app == nullptr)
        return;
    PrAppFileDialogDesc desc = {
        .kind = PrAppFileDialogKind_Open,
        .flags = PrAppFileDialogFlag_Multiple,
        .parent = c.window,
        .title = "Attach Files",
    };
    prAppFileDialog(c.app, &desc, filesChosen, new AttachRead{.c = &c, .generation = c.draftGeneration});
}

} // namespace courier
