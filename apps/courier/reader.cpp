// Courier's reader: the message shown, its header, sender and attachments, and its remote content.

#include "apps/courier/reader.h"

#include "pr/app_data.h"
#include "pr/ascii.h"
#include "pr/count_of.h"
#include "pr/hash.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_image.h"
#include "pr/kit_input.h"
#include "pr/kit_menu.h"
#include "pr/kit_text.h"
#include "pr/layout_tree.h"
#include "pr/mail_identity.h"
#include "pr/mail_provider.h"
#include "pr/mime_header.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "apps/courier/format.h"
#include "apps/courier/message_list.h"
#include "apps/courier/problems.h"
#include "apps/courier/settings.h"

namespace courier {

namespace {

// Parses the reader's message body into its message, header fields and text.
void readMessage(Reading& r) {
    prMimeMessageDestroy(r.message);
    r.message = prMimeMessageCreate(r.bytes.view());
    const PrMimePart& root = prMimeMessageParts(r.message)[0];
    r.fromField = prMimePartField(&root, "from");
    // The fields that the account's trusted servers wrote are picked out where they are used (shownDmarc).
    r.authentication.clear();
    for (uint32_t i = 0; i < root.fieldCount; ++i) {
        if (prAsciiEqualsFold(root.fields[i].name, "authentication-results"))
            r.authentication.push(String(root.fields[i].value));
    }
    r.from = shownAddresses(r.fromField, PrMimeAddressShow_Full);
    r.to = shownAddresses(prMimePartField(&root, "to"), PrMimeAddressShow_Full);
    r.cc = shownAddresses(prMimePartField(&root, "cc"), PrMimeAddressShow_Full);
    r.subject = decodedField(root, "subject");
    r.dateField = String(prStringTrim(prMimePartField(&root, "date")));
    r.date = {};
    prMimeHeaderDate(r.dateField, &r.date);
    // The message's plain text and HTML bodies, if it has them.
    const PrMimePart* parts = prMimeMessageParts(r.message);
    PrTextBuffer text = {};
    uint32_t plain = prMimeMessageFindText(r.message, "text/plain");
    if (plain != kPrMimePartNone)
        prMimePartText(&parts[plain], &text);
    r.text = prTextBufferView(&text);
    prTextBufferReset(&text);
    r.htmlPart = prMimeMessageFindText(r.message, "text/html");
    // The attachments: the parts that ask to be, and the other parts with a file's name, as an image that the HTML
    // shows inline, which the user may still want to save, but neither the bodies nor what an attachment holds.
    r.attachments.clear();
    uint32_t count = prMimeMessagePartCount(r.message);
    for (uint32_t i = 1; i < count;) {
        const PrMimePart& part = parts[i];
        bool body = i == plain || i == r.htmlPart;
        bool named = !part.filename.isEmpty() && !prStringStartsWith(part.type, "multipart/");
        if (!body && (part.disposition == PrMimeDisposition_Attachment || named)) {
            r.attachments.push(i);
            i = part.end;
        } else {
            ++i;
        }
    }
    r.loaded = true;
}

// Returns the name of attachment `index` of the reader's message, as it shows and as a file saved from it is named.
String attachmentName(const Courier& c, uint32_t index) {
    const PrMimePart& part = prMimeMessageParts(c.reading.message)[c.reading.attachments[index]];
    PrTextBuffer name = {};
    prMimePartSafeFilename(&part, &name);
    String shown = name.size != 0 ? String(prTextBufferView(&name)) : String("attachment");
    prTextBufferReset(&name);
    return shown;
}

// Returns true if the reader shows the message's HTML, which it prefers when the owner provides a page.
bool showsHtml(const Courier& c) {
    return c.htmlReader != nullptr && c.reading.loaded && c.reading.htmlPart != kPrMimePartNone &&
        (!c.plainText || c.reading.text.isEmpty());
}

// Returns true if the page can display attachment `index` of the reader's message, as an image, video or text.
bool canView(const Courier& c, uint32_t index) {
    PrStringView type = prMimeMessageParts(c.reading.message)[c.reading.attachments[index]].type;
    return prStringStartsWith(type, "image/") || prStringStartsWith(type, "video/") ||
        prStringStartsWith(type, "audio/") || prStringStartsWith(type, "text/");
}

// Reads the reader's message from the store into `*out`, and returns true if the store has it.
bool shownSummary(const Courier& c, PrMailSummary* out) {
    return c.view != nullptr && c.reading.uid != 0 && prMailViewMessage(c.view, c.account, c.folder, c.reading.uid, out);
}

// Marks the reader's message read on the server, once its body is shown.
void markShownSeen(Courier& c) {
    PrMailSummary shown;
    if (c.session == nullptr || !shownSummary(c, &shown))
        return;
    if ((shownFlags(c, shown.uid, shown.flags) & PrMailFlag_Seen) != 0)
        return;
    Courier::Edit edit{.account = c.account, .folder = c.folder, .add = PrMailFlag_Seen};
    edit.uids.push(c.reading.uid);
    requestEdit(c, static_cast<Courier::Edit&&>(edit), c.uidValidity, "marking a message read",
        ProblemSource_Background);
}

// Describes a cached image's state, for display.
PrStringView describeCached(PrMailSenderImageState state) {
    switch (state) {
        case PrMailSenderImageState_Present: return "found";
        case PrMailSenderImageState_Absent: return "none";
        default: return "not looked up yet";
    }
}

// Whether reading a sender's images may look up what the cache lacks.
enum : uint8_t {
    SenderLookup_CacheOnly,         // the sender is not verified, so nothing leaves the machine
    SenderLookup_Ask,
};
typedef uint8_t SenderLookup;

// Reads the images for sender `address` from the cache, unless they are already loaded, and, with SenderLookup_Ask,
// queues a lookup for the kinds that the cache lacks and that `privacy` allows.
void readShownSender(Courier& c, PrStringView address, Privacy privacy, SenderLookup lookup) {
    if (c.senderShown != address) {
        c.senderShown = String(address);
        for (uint8_t kind = 0; kind < countOf(c.senderShownImages); ++kind)
            readCached(c, senderImageKey(kind, address), &c.senderShownImages[kind]);
    }
    if (lookup == SenderLookup_CacheOnly)
        return;
    // The kinds that the user allows and the cache lacks.
    PrMailSenderImageKindFlags wanted = 0;
    for (uint8_t kind = 0; kind < countOf(c.senderShownImages); ++kind) {
        if (privacy.allows(kind) && c.senderShownImages[kind].state == PrMailSenderImageState_Unknown)
            wanted |= PrMailSenderImageKindFlags(1u << kind);
    }
    // Each round shows the sender, so they are asked for once, until they or the kinds change, or the cache does.
    String asked = format("{} {}", wanted, address);
    if (wanted != 0 && c.wantSender && asked != c.senderAsked)
        c.wantSender(address, privacy);
    c.senderAsked = asked;
}

// Returns the authserv-id whose Authentication-Results fields the shown account trusts, or empty if none.
String shownAuthServer(Courier& c) {
    const Account* account = shownAccount(c);
    return account != nullptr ? String(prMailTrustedAuthServer(account->authServer, account->imapHost)) : String();
}

// Returns the DMARC results that the shown account's trusted server recorded in the Authentication-Results field values
// `authentication`. The caller destroys them.
PrMailDmarcResults* shownDmarc(Courier& c, const Array<String>& authentication) {
    Array<PrStringView> fields;
    for (const String& field : authentication)
        fields.push(field.view());
    return prMailDmarcResultsCreate(fields.data(), fields.count(), shownAuthServer(c));
}

// Returns true if the shown account's trusted server recorded in `authentication` that the message is from whom its
// From field, `fromField`, says (prMailDmarcVerifiesSender).
bool senderVerified(Courier& c, PrStringView fromField, const Array<String>& authentication) {
    PrMailDmarcResults* results = shownDmarc(c, authentication);
    bool verified = prMailDmarcVerifiesSender(results, fromField);
    prMailDmarcResultsDestroy(results);
    return verified;
}

// Lays out, under `parent`, the reader avatar's tooltip, which explains which image represents the sender and why: the
// sender, the cache state of their photo and their domain's logo, and the DMARC results from the user's server.
void buildSenderDetails(Courier& c, PrLayoutNode parent, const ShownHeader& shown, const Privacy& privacy) {
    String address = firstAddress(shown.fromField);
    PrStringView domain = prMimeAddressDomain(address);
    readShownSender(c, address, privacy, SenderLookup_CacheOnly);
    PrMailSenderImageState photo = c.senderShownImages[PrMailSenderImageKind_Photo].state;
    PrMailSenderImageState logo = c.senderShownImages[PrMailSenderImageKind_Logo].state;
    String trusted = shownAuthServer(c);
    PrMailDmarcResults* results = shownDmarc(c, shown.authentication);
    // The result that covers the sender's domain, which may be one for a parent domain.
    const PrMailDmarcEntry* covering = prMailDmarcResultsFor(results, domain);
    PrMailDmarc dmarc = covering != nullptr ? covering->result : PrMailDmarc_None;
    PrLayoutNode column = prKitBox(c.kit, parent, {}, {
        .direction = PrKitDirection_Column,
        .gap = kPrKitSpace1,
        .place = {.width = prKitPx(380)},
    });
    auto line = [&](PrStringView label, PrStringView value) {
        PrLayoutNode row = prKitInspectorRow(c.kit, column, {.key = prHashString(label, 0), .label = label}, {});
        prKitLabel(c.kit, row, {.text = value}, {.role = PrKitTextRole_BodySmall, .wrap = PrKitWrap_Wrap});
    };
    line("Sender", address);
    line("Photo", privacy.allows(PrMailSenderImageKind_Photo) ? describeCached(photo) : PrStringView("off"));
    // A logo shows once the loaded message shows that it passed DMARC for the domain.
    String logoText = "off";
    if (privacy.allows(PrMailSenderImageKind_Logo)) {
        logoText = format("{}: {}", domain, describeCached(logo));
        if (shown.loaded && dmarc != PrMailDmarc_Pass && logo == PrMailSenderImageState_Present)
            logoText.append("; hidden, as the message did not pass DMARC for it");
    }
    line("Logo", logoText);
    String verdict = format("no result for {}", domain);
    if (covering != nullptr)
        verdict = format("{} for {}", prMailDmarcName(covering->result), covering->domain);
    if (!shown.loaded)
        verdict = "the message is not loaded yet";
    else if (trusted.isEmpty())
        verdict = "no server is trusted to check it; set one in the account's settings";
    // A relay that rewrote the sender's address leaves a result for the domain that sent the message.
    for (uint32_t i = 0; i < prMailDmarcResultsCount(results); ++i) {
        const PrMailDmarcEntry& result = prMailDmarcResultsItems(results)[i];
        if (prMailDomainIsWithin(domain, result.domain))
            continue;
        PrStringView other = result.domain.isEmpty() ? PrStringView("no domain") : result.domain;
        verdict.append(format("; {} for {}, the domain that sent it", prMailDmarcName(result.result), other));
    }
    prMailDmarcResultsDestroy(results);
    line("DMARC", verdict);
}

// Adds a line to the reader's header: the field name, muted, and its value.
void headerLine(Courier& c, PrLayoutNode parent, PrStringView name, PrStringView value) {
    if (value.isEmpty())
        return;
    PrKitTextRun runs[] = {
        {.text = name, .role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted},
        {.text = "  ", .role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted},
        {.text = value, .role = PrKitTextRole_BodySmall, .tone = PrKitTone_Secondary},
    };
    prKitText(c.kit, parent, {.key = prHashString(name, 0), .runs = runs, .count = 3}, {.wrap = PrKitWrap_Wrap});
}

// Builds the reader's header: the subject, and a line for each field that the message has.
void buildHeader(Courier& c, PrLayoutNode header, const ShownHeader& shown) {
    PrStringView subject = shown.subject.isEmpty() ? PrStringView("(no subject)") : shown.subject.view();
    prKitLabel(c.kit, header, {.key = prHashString("subject", 0), .text = subject},
        {.role = PrKitTextRole_Heading, .wrap = PrKitWrap_Wrap});
    // The sender's avatar, beside the field lines.
    PrLayoutNode row = prKitBox(c.kit, header, {.key = prHashString("reader.sender", 0)},
        {.direction = PrKitDirection_Row, .align = PrKitAlign_Start, .gap = kPrKitSpace5});
    String name = senderName(shown.fromField);
    PrKitAvatar avatar{
        .key = prHashString("avatar", 0),
        .name = name,
        .seed = senderSeed(shown.fromField),
        .image = senderAvatar(c, shown),
    };
    PrLayoutNode picture = prKitAvatar(c.kit, row, avatar, {.size = 40});
    // The tooltip explaining the sender's image, if the user allows sender lookups.
    Privacy privacy = c.profile.privacy;
    if (privacy.images != 0 && c.senderCache != nullptr && !firstAddress(shown.fromField).isEmpty()) {
        PrLayoutNode tooltip = prKitTooltip(c.kit, picture, {.key = prHashString("avatar.details", 0)});
        if (tooltip != kPrLayoutNodeNone)
            buildSenderDetails(c, tooltip, shown, privacy);
    }
    PrLayoutNode lines = prKitBox(c.kit, row, {}, {
        .direction = PrKitDirection_Column,
        .gap = 6,
        .place = {.width = prKitFill(), .flex = PrKitFlex_Fill},
    });
    headerLine(c, lines, "From", shown.from);
    headerLine(c, lines, "To", shown.to);
    headerLine(c, lines, "Cc", shown.cc);
    headerLine(c, lines, "Date", shown.date);
}

// Builds the bar above a message whose remote content was blocked. It offers to load the content for this message, or
// for all mail from the sender. Trust in a sender applies only to mail that the account's trusted server verified as
// theirs, so without such a server the offer is disabled, and says what it needs.
void buildRemoteBar(Courier& c, PrLayoutNode pane) {
    PrLayoutNode bar = prKitBox(c.kit, pane, {.key = prHashString("reader.remote", 0)}, {
        .direction = PrKitDirection_Row,
        .align = PrKitAlign_Center,
        .wrap = true,
        .gap = kPrKitSpace2,
        .padding = prKitEdgesXY(kPrKitSpace2, 20),
        .place = {.flex = PrKitFlex_Fixed},
    });
    PrLayoutNode note = prKitLabel(c.kit, bar, {.text = "Remote content is hidden."},
        {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted});
    prKitTooltip(c.kit, note, {.key = 1, .text = "Its sender would learn when you read this, and from where."});
    PrKitButtonStyle small{.size = PrKitControlSize_Sm};
    PrLayoutNode load = prKitButton(c.kit, bar, {.key = prHashString("remote.load", 0), .text = "Load It"}, small);
    String address = firstAddress(c.reading.fromField);
    PrLayoutNode trust = kPrLayoutNodeNone;
    if (!address.isEmpty() && c.store != nullptr) {
        bool verifiable = !shownAuthServer(c).isEmpty();
        PrKitButton always{
            .key = prHashString("remote.trust", 0),
            .text = "Always for This Sender",
            .disabled = !verifiable,
        };
        trust = prKitButton(c.kit, bar, always, small);
        String tip("Set the account's \"Checked By\" server first, which verifies who sent each message");
        if (verifiable)
            tip = format("Load the remote content of each message from {}", address);
        prKitTooltip(c.kit, trust, {.key = 1, .text = tip});
    }
    if (trust != kPrLayoutNodeNone && prKitActivated(c.kit, trust))
        loadRemoteContent(c, RemoteScope_Sender);
    else if (prKitActivated(c.kit, load))
        loadRemoteContent(c, RemoteScope_Message);
    prKitDivider(c.kit, pane, {});
}

// An attachment for a Save dialog to write: its name, its bytes, and the URL of its message (messageUrl).
struct SaveWrite {
    Courier* c;
    String name;
    PrTextBuffer bytes;
    String origin;
    PrAppDataSource source;
};

void saveWritten(void* PR_NULLABLE context, PrStatus status) {
    SaveWrite* write = static_cast<SaveWrite*>(context);
    Courier& c = *write->c;
    if (status != PrStatus_Ok)
        reportProblem(c, 0, format("saving {}", write->name), prStatusName(status), ProblemSource_User);
    else
        c.notice = format("saved {}", write->name);
    prAppDataRelease(c.app, write->source);
    prTextBufferReset(&write->bytes);
    delete write;
    if (c.ui != nullptr)
        prUiRequestFrame(c.ui);
}

// Marks the empty file that a Save dialog chose as mail's download, so that the system checks it before it runs, as it
// would a download, and only then writes the attachment into it: no moment leaves its bytes unmarked.
void saveCreated(void* PR_NULLABLE context, PrStatus status) {
    SaveWrite* write = static_cast<SaveWrite*>(context);
    Courier& c = *write->c;
    if (status == PrStatus_Ok) {
        PrAppDownload download{.kind = PrAppDownloadKind_Mail, .origin = write->origin.view()};
        PrStatus marked = prAppDataMarkDownloaded(c.app, write->source, 0, &download);
        if (marked == PrStatus_Ok || marked == PrStatus_NotSupported) {
            PrByteView bytes = prStringBytes(prTextBufferView(&write->bytes));
            prAppDataWriteFile(c.app, write->source, 0, 0, bytes, saveWritten, write);
            return;
        }
        reportProblem(c, 0, format("marking {} as downloaded", write->name), prStatusName(marked), ProblemSource_User);
    } else {
        reportProblem(c, 0, format("saving {}", write->name), prStatusName(status), ProblemSource_User);
    }
    prAppDataRelease(c.app, write->source);
    prTextBufferReset(&write->bytes);
    delete write;
    if (c.ui != nullptr)
        prUiRequestFrame(c.ui);
}

void saveChosen(void* PR_NULLABLE context, PrStatus status, PrAppDataSource source) {
    SaveWrite* write = static_cast<SaveWrite*>(context);
    if (status != PrStatus_Ok || source == 0) {
        prTextBufferReset(&write->bytes);
        delete write;
        return;
    }
    write->source = source;
    prAppDataRetain(write->c->app, source);
    prAppDataWriteFile(write->c->app, source, 0, 0, PrByteView{}, saveCreated, write);
}

} // namespace

void showBody(Courier& c) {
    if (c.htmlReader == nullptr)
        return;
    if (c.reading.viewing != kPrMimePartNone)
        htmlReaderShowPart(c.htmlReader, c.reading.message, c.reading.attachments[c.reading.viewing]);
    else if (showsHtml(c))
        htmlReaderShow(c.htmlReader, c.reading.message, c.reading.htmlPart, remoteContentOf(c));
    else
        htmlReaderClear(c.htmlReader);
}

void showPolicy(Courier& c) {
    readStore(c);
    if (c.reading.loaded)
        showBody(c);
}

bool loadShown(Courier& c) {
    PrByteView bytes{};
    if (c.view == nullptr || c.reading.uid == 0 || !prMailViewBody(c.view, c.account, c.folder, c.reading.uid, &bytes))
        return false;
    c.reading.bytes = String(prStringFromBytes(bytes));
    readMessage(c.reading);
    showBody(c);
    markShownSeen(c);
    return true;
}

void clearReading(Courier& c) {
    if (c.htmlReader != nullptr)
        htmlReaderClear(c.htmlReader);
    prMimeMessageDestroy(c.reading.message);
    c.reading = Reading{};
}

void fetchShown(Courier& c) {
    if (c.session == nullptr)
        return;
    prMailSessionCancel(c.session, c.fetching);
    c.reading.unloaded.clear();
    c.fetching = prMailSessionFetchBodies(c.session, c.folder, &c.reading.uid, 1, PrMailPriority_Interactive);
}

void read(Courier& c, uint32_t uid) {
    if (uid == c.reading.uid) {
        if (!c.reading.loaded && c.fetching == 0)
            fetchShown(c);
        return;
    }
    clearReading(c);
    c.reading.uid = uid;
    if (c.session != nullptr) {
        prMailSessionCancel(c.session, c.fetching);
        c.fetching = 0;
    }
    if (!loadShown(c))
        fetchShown(c);
}

void readCached(Courier& c, String key, CachedSenderImage* image) {
    prBlobSourceRelease(image->bytes);
    *image = CachedSenderImage{.key = static_cast<String&&>(key)};
    if (c.senderCache != nullptr)
        image->state = prMailSenderImageRead(c.senderCache, image->key, &image->bytes);
}

const PrTextureSource* PR_NULLABLE cachedSource(Courier& c, const CachedSenderImage& image) {
    if (image.bytes == nullptr || c.senderTextures == nullptr)
        return nullptr;
    const PrTextureSource* source = nullptr;
    PrTextureCatalogState state = prTextureCatalogSourceFromBytes(c.senderTextures, image.key, image.bytes, &source);
    if (state != PrTextureCatalogState_Ready)
        return nullptr;
    c.senderSources.push(source);
    return source;
}

void buildReader(Courier& c, PrLayoutNode pane) {
    Reading& r = c.reading;
    if (c.selected.count() > 1) {
        String title = format("{} messages selected", grouped(c, c.selected.count()));
        prKitEmptyState(c.kit, pane, {
            .key = prHashString("reader.many", 0),
            .icon = PrIconKind_Copy,
            .title = title,
            .hint = "The message commands act on each of them.",
        });
        return;
    }
    if (r.uid == 0) {
        prKitEmptyState(c.kit, pane, {
            .key = prHashString("reader.empty", 0),
            .icon = PrIconKind_Folder,
            .title = "No message",
            .hint = "Choose a message to read it.",
        });
        return;
    }
    // The header, above an independently scrolling body: the plain text in a scrolling box, or the page, which scrolls
    // itself.
    PrLayoutNode header = prKitBox(c.kit, pane, {.key = prHashString("reader.header", 0)},
        {.gap = 6, .padding = {16, 20, 10, 20}, .place = {.flex = PrKitFlex_Fixed}});
    // Until the body arrives, the header comes from the stored summary, above a loading note.
    if (!r.loaded) {
        ShownHeader shown = summaryHeader(c);
        buildHeader(c, header, shown);
        prKitDivider(c.kit, pane, {});
        PrLayoutNode note = prKitBox(c.kit, pane, {.key = prHashString("reader.loading", 0)},
            {.padding = {16, 20, 16, 20}, .place = {.flex = PrKitFlex_Fixed}});
        if (!r.unloaded.isEmpty()) {
            String why = format("The message could not be loaded: {}.", r.unloaded);
            prKitLabel(c.kit, note, {.text = why}, {.tone = PrKitTone_Muted});
            PrKitButton retry{.key = prHashString("reader.retry", 0), .text = "Try again"};
            if (prKitActivated(c.kit, prKitButton(c.kit, note, retry, {})))
                fetchShown(c);
            return;
        }
        PrStringView waiting = "The message loads once Courier reaches the server.";
        if (c.state == PrMailState_Ready)
            waiting = "Loading the message\xE2\x80\xA6";
        prKitLabel(c.kit, note, {.text = waiting}, {.tone = PrKitTone_Muted});
        return;
    }
    buildHeader(c, header, ShownHeader{
        .subject = r.subject,
        .loaded = true,
        .authentication = r.authentication,
        .fromField = r.fromField,
        .from = r.from,
        .to = r.to,
        .cc = r.cc,
        .date = r.date.month != 0 ? fullDate(c, r.date) : r.dateField,
    });
    // Each attachment gets a button that shows it, if the page can, and a button that saves it.
    uint32_t viewed = kPrMimePartNone;
    uint32_t saved = kPrMimePartNone;
    if (!r.attachments.isEmpty()) {
        PrLayoutNode row = prKitBox(c.kit, header, {.key = prHashString("reader.attachments", 0)},
            {.direction = PrKitDirection_Row, .align = PrKitAlign_Center, .wrap = true, .gap = 4});
        prKitLabel(c.kit, row, {.text = "Attached"}, {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted});
        if (r.viewing != kPrMimePartNone) {
            PrLayoutNode back = prKitButton(c.kit, row, {
                .key = prHashString("back", 0),
                .text = "Message",
                .icon = PrIconKind_ArrowLeft,
            }, {.variant = PrKitButtonVariant_Default, .size = PrKitControlSize_Sm});
            if (prKitActivated(c.kit, back))
                viewed = kPrMimePartNone - 1;
        }
        for (uint32_t i = 0; i < r.attachments.count(); ++i) {
            PrLayoutNode open = prKitButton(c.kit, row, {
                .key = prHashString("view", i),
                .text = attachmentName(c, i),
                .selected = r.viewing == i,
                .disabled = !canView(c, i) || c.htmlReader == nullptr,
            }, {.variant = PrKitButtonVariant_Ghost, .size = PrKitControlSize_Sm});
            PrLayoutNode save = prKitButton(c.kit, row, {.key = prHashString("save", i), .icon = PrIconKind_ArrowRight},
                {.variant = PrKitButtonVariant_Ghost, .size = PrKitControlSize_Sm});
            if (prKitActivated(c.kit, open))
                viewed = i;
            if (prKitActivated(c.kit, save))
                saved = i;
        }
    }
    prKitDivider(c.kit, pane, {});
    if (viewed != kPrMimePartNone)
        viewAttachment(c, viewed == kPrMimePartNone - 1 ? kPrMimePartNone : viewed);
    if (saved != kPrMimePartNone)
        saveAttachment(c, saved);
    if (r.viewing != kPrMimePartNone) {
        htmlReaderPlace(c.htmlReader, c.kit, pane, prHashString("reader.page", 0));
        return;
    }
    if (showsHtml(c)) {
        if (htmlReaderBlockedRequests(c.htmlReader) != 0)
            buildRemoteBar(c, pane);
        htmlReaderPlace(c.htmlReader, c.kit, pane, prHashString("reader.page", 0));
        return;
    }
    PrLayoutNode scroller = prKitBox(c.kit, pane, {.key = prHashString("reader.body", 0)},
        {.overflow = PrKitOverflow_ScrollY, .padding = {12, 20, 16, 20}, .place = {.flex = PrKitFlex_Fill}});
    PrStringView body = r.text.view();
    if (body.isEmpty() && r.htmlPart == kPrMimePartNone)
        body = "This message has no text.";
    else if (body.isEmpty())
        body = "This message is written in HTML.";
    prKitLabel(c.kit, scroller, {.key = prHashString("body", 0), .text = body},
        {.role = PrKitTextRole_Body, .wrap = PrKitWrap_Wrap, .preserve = true});
}

bool trusts(const Profile& profile, PrStringView address) {
    String lower = lowercase(address);
    for (const String& trusted : profile.trusted) {
        if (trusted == lower)
            return true;
    }
    return false;
}

PrHtmlMailRemote remoteContentOf(Courier& c) {
    if (c.reading.loadRemote)
        return PrHtmlMailRemote_Load;
    if (c.profile.privacy.remoteContent)
        return PrHtmlMailRemote_Load;
    // A trusted sender's mail loads it only if the sender is verified, since anyone can write their address in From.
    String address = firstAddress(c.reading.fromField);
    bool trusted = !address.isEmpty() && trusts(c.profile, address) &&
        senderVerified(c, c.reading.fromField, c.reading.authentication);
    return trusted ? PrHtmlMailRemote_Load : PrHtmlMailRemote_Block;
}

void loadRemoteContent(Courier& c, RemoteScope scope) {
    String address = firstAddress(c.reading.fromField);
    if (scope == RemoteScope_Sender && !address.isEmpty()) {
        if (!trustSender(c, address, SenderTrust_Trusted))
            reportProblem(c, 0, "Trusting a sender", "the profile could not be saved", ProblemSource_User);
        c.stale = true;
    }
    c.reading.loadRemote = true;
    showBody(c);
}

String senderImageKey(PrMailSenderImageKind kind, PrStringView address) {
    PrTextBuffer key{};
    prMailSenderImageKey(kind, address, &key);
    String out(prTextBufferView(&key));
    prTextBufferReset(&key);
    return out;
}

void applySenderImages(Courier& c) {
    for (CachedSenderImage& image : c.senderShownImages) {
        prBlobSourceRelease(image.bytes);
        image = CachedSenderImage{};
    }
    c.senderShown = String();
    c.senderAsked = String();
    for (CachedSenderImage& entry : c.senderCacheEntries)
        prBlobSourceRelease(entry.bytes);
    c.senderCacheEntries.clear();
    c.senderCacheStale = true;
    // Release the shown sources, so that the next frame reopens them from the cache's current bytes.
    for (const PrTextureSource* source : c.senderSources)
        prTextureSourceRelease(source);
    c.senderSources.clear();
}

const PrTextureSource* PR_NULLABLE senderAvatar(Courier& c, const ShownHeader& shown) {
    Privacy privacy = c.profile.privacy;
    String address = firstAddress(shown.fromField);
    if (address.isEmpty())
        return nullptr;
    // A photo or a logo claims that its person or domain sent the message, so it is looked up and shown only once the
    // loaded message shows that the user's server verified the sender's domain: a lookup of a forged sender would tell
    // the sender's domain, or Gravatar, that the user opened the message.
    bool verified = shown.loaded && senderVerified(c, shown.fromField, shown.authentication);
    readShownSender(c, address, privacy, verified ? SenderLookup_Ask : SenderLookup_CacheOnly);
    if (!verified)
        return nullptr;
    if (privacy.allows(PrMailSenderImageKind_Photo)) {
        if (const PrTextureSource* photo = cachedSource(c, c.senderShownImages[PrMailSenderImageKind_Photo]))
            return photo;
    }
    if (!privacy.allows(PrMailSenderImageKind_Logo))
        return nullptr;
    return cachedSource(c, c.senderShownImages[PrMailSenderImageKind_Logo]);
}

String senderName(PrStringView fromField) {
    String name;
    PrMimeAddressList* list = prMimeAddressListCreate(fromField);
    if (prMimeAddressListCount(list) != 0) {
        const PrMimeAddress& sender = prMimeAddressListItems(list)[0];
        PrStringView shown = prMimeAddressShownName(&sender);
        name = String(shown.isEmpty() ? sender.address : shown);
    }
    prMimeAddressListDestroy(list);
    return name;
}

uint64_t senderSeed(PrStringView fromField) {
    uint64_t seed = 0;
    PrMimeAddressList* list = prMimeAddressListCreate(fromField);
    if (prMimeAddressListCount(list) != 0) {
        String address;
        for (char letter : prMimeAddressListItems(list)[0].address)
            address.append(prAsciiLower(letter));
        seed = prHashString(address, 0);
    }
    prMimeAddressListDestroy(list);
    return seed;
}

ShownHeader summaryHeader(Courier& c) {
    ShownHeader shown{};
    PrMailSummary summary;
    if (!shownSummary(c, &summary))
        return shown;
    shown.subject = subjectShown(summary);
    shown.fromField = summary.from;
    shown.from = shownAddresses(summary.from, PrMimeAddressShow_Full);
    shown.to = shownAddresses(summary.to, PrMimeAddressShow_Full);
    shown.cc = shownAddresses(summary.cc, PrMimeAddressShow_Full);
    shown.date = fullDate(c, summary.date);
    return shown;
}

void viewAttachment(Courier& c, uint32_t index) {
    Reading& r = c.reading;
    if (index != kPrMimePartNone && (index >= r.attachments.count() || !canView(c, index)))
        return;
    r.viewing = index;
    showBody(c);
}

void attachmentBytes(const Courier& c, uint32_t index, PrTextBuffer* out) {
    if (c.reading.message == nullptr || index >= c.reading.attachments.count())
        return;
    prMimePartDecode(&prMimeMessageParts(c.reading.message)[c.reading.attachments[index]], out);
}

String messageUrl(const Courier& c) {
    if (c.reading.message == nullptr)
        return String();
    PrStringView field = prMimePartField(&prMimeMessageParts(c.reading.message)[0], "message-id");
    PrStringView id{};
    if (!prMimeHeaderNextMessageId(&field, &id))
        return String();
    PrTextBuffer url{};
    prMimeHeaderAppendIdUrl("mid", id, &url);
    String result(prTextBufferView(&url));
    prTextBufferReset(&url);
    return result;
}

void saveAttachment(Courier& c, uint32_t index) {
    if (c.app == nullptr || c.reading.message == nullptr || index >= c.reading.attachments.count())
        return;
    SaveWrite* write = new SaveWrite{.c = &c, .name = attachmentName(c, index), .origin = messageUrl(c)};
    attachmentBytes(c, index, &write->bytes);
    PrAppFileDialogDesc desc = {
        .kind = PrAppFileDialogKind_Save,
        .parent = c.window,
        .title = "Save Attachment",
        .name = write->name,
    };
    prAppFileDialog(c.app, &desc, saveChosen, write);
}

} // namespace courier
