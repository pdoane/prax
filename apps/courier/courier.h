// Courier's interface: the folder pane, the message list of the open folder, and the reader, side by side, with a menu
// bar, a command palette and a status line.
//
// The interface shows the mail in its store (pr/mail_store.h) through a view, which it rereads when the session reports
// a change (applyMailEvent). It asks the session (pr/mail_session.h) to sync the open folder and to download the body
// of the message being read. It asks the session for the user's changes, such as marking read and deleting, and shows
// each at once, until the server reports it. It writes each open draft, and each message to send, to the store as a
// handoff, which the account's session delivers (pr/mail_store.h).
//
// This header holds the interface's state and what composes it. Each area of the interface has a module of its own: the
// folder pane (sidebar.h), the message list (message_list.h), the reader (reader.h), drafts (drafts.h), problems
// (problems.h), settings (settings.h), and the formats that they share (format.h).

#pragma once

#include "pr/app.h"
#include "pr/app_keymap.h"
#include "pr/array.h"
#include "pr/clock.h"
#include "pr/command.h"
#include "pr/function.h"
#include "pr/image.h"
#include "pr/intl_date_format.h"
#include "pr/intl_number.h"
#include "pr/kit.h"
#include "pr/kit_collection.h"
#include "pr/kit_text.h"
#include "pr/mail_search.h"
#include "pr/mail_sender_images.h"
#include "pr/mail_session.h"
#include "pr/mail_store.h"
#include "pr/map.h"
#include "pr/mime_message.h"
#include "pr/set.h"
#include "pr/storage.h"
#include "pr/string.h"
#include "pr/task.h"
#include "pr/text_editor.h"
#include "pr/texture.h"
#include "pr/texture_catalog.h"
#include "pr/time_zone.h"
#include "pr/time_zones.h"
#include "pr/ui.h"

#include "apps/courier/account.h"
#include "apps/courier/compose.h"
#include "apps/courier/html_reader.h"
#include "apps/courier/profile.h"

PR_ASSUME_NONNULL_BEGIN

namespace courier {

using namespace pr;

// The height of a row of the message list and of the folder pane.
constexpr float kRowHeight = 24;

// A menu bar menu: its command ids in order, with an empty id for a separator.
struct Menu {
    PrStringView title;
    Array<PrStringView> items;
};

// The message list columns.
enum {
    MessageColumn_Read,
    MessageColumn_Local,
    MessageColumn_From,
    MessageColumn_To,
    MessageColumn_Cc,
    MessageColumn_Subject,
    MessageColumn_Date,
    MessageColumn_Count,
};
typedef uint8_t MessageColumn;

// A folder as the folder pane shows it: a copy of the store's record.
struct Folder {
    String name;                // the full name, as used in IMAP commands
    String label;               // the full name in UTF-8, for display
    char delimiter = 0;
    PrMailRole role = PrMailRole_Other;
    bool selectable = true;
    uint32_t messages = 0;
    uint32_t unseen = 0;
};

// A row of the folder pane's tree: an account heading, when there are several accounts, or one of an account's folders.
// Folders with a role are at the top of their account's tree. Any other folder is nested under the folder whose name is
// a prefix of its own, if there is one.
struct SidebarRow {
    PrMailAccountId account = 0;
    bool heading = false;
    String text;                // for a heading, the account's address
    Folder folder;              // for a folder row
    PrKitTreeItem place{};      // its depth, and whether it has child rows that show when it is expanded
};

// A session event, copied from a PrMailEvent for the owner to deliver on the interface's thread.
struct MailNotice {
    PrMailAccountId account = 0;        // the account whose session reported it
    PrMailEventKind kind = PrMailEventKind_State;
    PrMailState state = PrMailState_Offline;
    PrStatus status = PrStatus_Ok;
    String text;
    String folder;
    uint32_t uid = 0;
    PrMailOperation operation = 0;
    PrMailWork work = PrMailWork_Sync;
    PrMailPhase phase = PrMailPhase_Checking;
    uint32_t done = 0;
    uint32_t total = 0;
    uint32_t tries = 0;                                 // PrMailEvent::tries
    String messageId;                                   // Sent: the message
    PrMailSendOutcome outcome = PrMailSendOutcome_Sent; // Sent: what became of it
};

// A failure listed in the problems dialog: its account, when it last happened, what was being done, what the server or
// system reported, and how many times in a row it happened.
struct Problem {
    PrMailAccountId account = 0;        // or zero for Courier's own failures
    PrTimeSystem time{};
    String what;
    String text;
    uint32_t count = 1;
};

// How many tries in a row of an account's connection, or of its sending, fail before Courier asks the user what to do:
// a failure or two may be only a passing one, which the next try gets past.
constexpr uint32_t kAskAfterTries = 3;

// An account that Courier keeps failing to reach, or to send through, which the retry dialog asks the user about once
// either run of failures reaches kAskAfterTries. Each run is asked about once, and ends once the connection settles,
// once the server decides a message or the sender counts its tries from the first again, or once the user tries again.
struct Retrying {
    PrMailAccountId account = 0;
    uint32_t connectTries = 0;          // the connections in a row that went offline with a reason
    String connectWhy;
    bool connectAsked = false;
    uint32_t sendTries = 0;             // the last deferred message's tries (PrMailEvent::tries)
    String sendWhy;
    bool sendAsked = false;
};

// The message details that the reader's header shows.
struct ShownHeader {
    String subject;
    bool loaded = false;                // the message body has been read, and so has its authentication
    Array<String> authentication;       // the Authentication-Results fields, topmost first
    String fromField;                   // the raw From field, which determines whom the avatar shows
    String from;
    String to;
    String cc;
    String date;
};

// An account record being edited in the settings, until it is saved. The ports are kept as the text the user typed.
struct AccountForm {
    PrMailAccountId id = 0;             // the account being edited, or zero for a new one
    String name;
    String address;
    String username;                    // empty to sign in with the address
    String imapHost;
    String imapPort;                    // empty for the default (FormDefaults), as each server field may be
    String smtpHost;
    String smtpPort;
    String password;                    // empty to keep the current one, for the same sign-in to the same servers
    String authServer;

    // How the account signs in: with its password, or with Microsoft, whose sign-in provides a refresh token to store.
    SignIn signIn;
    String refreshToken;                // from the last sign-in, stored on save, or empty
    SignIn signedIn;                    // the client ID and tenant that the last sign-in was for
    uint32_t signInSerial = 0;          // the serial of the last sign-in, whose reports alone apply
    bool signingIn = false;             // the owner is running a sign-in for the form
    String signInCode;                  // the code to enter at `signInUri` while the sign-in waits
    String signInUri;
    String signInStatus;                // the sign-in's progress, or why it failed

    String error;                       // why the last save failed
    bool confirmingRemoval = false;     // pressing Remove again removes the account
};

// An event from the owner's OAuth sign-in (PrOauthEvent), delivered on the interface's thread.
struct SignInNotice {
    uint32_t serial = 0;                // the serial of the sign-in that reports it, as beginSignIn gave it
    PrOauthEventKind kind = PrOauthEventKind_Failed;
    String userCode;
    String verificationUri;
    String refreshToken;
    String description;
};

// The message in the reader: its summary and, once its body arrives, the parsed message and its text.
struct Reading {
    uint32_t uid = 0;                   // zero for none
    uint32_t viewing = kPrMimePartNone; // the index in `attachments` of the attachment shown on its own, or none
    bool loaded = false;
    String unloaded;                    // why the body's fetch ended without it, until it is fetched again
    String bytes;
    PrMimeMessage* PR_NULLABLE message = nullptr;
    Array<String> authentication;       // the Authentication-Results fields, topmost first
    String from;
    String fromField;                   // the raw From field
    String to;
    String cc;
    PrDateTime date{};                  // the Date field, or zero where it is missing or does not parse
    String dateField;                   // the Date field as the message writes it
    String subject;
    String text;                         // the plain text body, if the message has one
    uint32_t htmlPart = kPrMimePartNone; // the part of the HTML body, if the message has one
    Array<uint32_t> attachments;         // the part indices of the message's attachments
    bool loadRemote = false;             // the user chose to load this message's remote content
};

// A sender image as the interface last read it from the cache: its key, the cache entry's state, and the image bytes if
// there are any, which the interface keeps while it shows them.
struct CachedSenderImage {
    String key;
    PrMailSenderImageState state = PrMailSenderImageState_Unknown;
    const PrBlobSource* PR_NULLABLE bytes = nullptr;
};

// A message list listing, computed on the owner's pool (courier.cpp).
struct Listing;

// How the interface writes dates, times and counts: in the user's locale, and in the local time zone (readLocale).
struct Formats {
    PrIntlLocale locale = kPrIntlLocaleMissing;
    PrTimeZone zone = PrTimeZone_UTC;
    PrIntlDateTimeFormat* PR_NULLABLE time = nullptr;       // a time of day, as the message list shows today's mail
    PrIntlDateTimeFormat* PR_NULLABLE seconds = nullptr;    // a time of day to the second, as problems are listed
    PrIntlDateTimeFormat* PR_NULLABLE day = nullptr;        // a month and day, as the list shows this year's mail
    PrIntlDateTimeFormat* PR_NULLABLE date = nullptr;       // a year, month and day, as the list shows older mail
    PrIntlDateTimeFormat* PR_NULLABLE full = nullptr;       // a date and time in full, as the reader's header shows
    PrIntlNumberFormat* PR_NULLABLE count = nullptr;        // a count, its digits grouped as the locale groups them
};

// The interface, and its state for what it shows from the store.
struct Courier {
    PrKit* PR_NULLABLE kit = nullptr;
    PrUi* PR_NULLABLE ui = nullptr;
    PrApp* PR_NULLABLE app = nullptr;
    PrAppWindow* PR_NULLABLE window = nullptr;      // the window that owns file dialogs
    const PrClock* PR_NULLABLE clock = nullptr;     // dates drafts and problems and paces autosaves; set by the owner
    Formats formats;

    // The profile, whose accounts and settings the interface shows, changes and saves (saveProfile), and the store that
    // the interface shows and changes. While `choosingProfile`, the window asks which of `profileChoices` to open, or
    // the name of a new one, and says why the profile chosen last did not open, if `profileProblem` holds why.
    // `startProfile`, which the owner sets, opens the profile chosen: it reads it into `profile`, sets `profileOpen`,
    // and opens its store (`openStore`). `openStore`, which the owner sets too, opens the open profile's store into
    // `store`, reads it and starts its accounts. Each returns why it could not, or the empty string, and `openStore`
    // sets `storeDamaged` if the store could not be opened because it is damaged. Without a store, the window says why,
    // and offers to try again, and to repair a damaged store.
    Profile profile;
    bool choosingProfile = false;
    Array<String> profileChoices;
    String newProfile;                  // the name entered for a new profile
    String profileProblem;
    bool profileOpen = false;
    Function<String(PrStringView name)> startProfile;
    Function<String()> openStore;
    PrMailStore* PR_NULLABLE store = nullptr;
    String storeFailure;
    bool storeDamaged = false;

    // `repairStore`, which the owner sets, stops the accounts, closes the store if it is open, and repairs it
    // (prMailStoreRepair) on another thread, which reports to applyRepair. Meanwhile there is no store, and `repairing`
    // is set.
    Function<void()> repairStore;
    bool repairing = false;

    // The account being shown, and that account's session, which the owner sets (setAccountSession).
    PrMailAccountId account = 0;
    PrMailSession* PR_NULLABLE session = nullptr;
    Map<PrMailAccountId, PrMailSession*> sessions;
    PrMailView* PR_NULLABLE view = nullptr;     // the store as the interface last read it
    PrMailOperation syncing = 0;                // the session's sync of the open folder
    PrMailOperation fetching = 0;               // the session's body fetch for the message being read

    // The page that renders a message's HTML, which the owner creates, or null to show only plain text.
    HtmlReader* PR_NULLABLE htmlReader = nullptr;
    bool plainText = false;             // prefer the plain text of a message that has both

    // The font for draft text, which the owner sets.
    PrTextFont* PR_NULLABLE bodyFont = nullptr;

    // The platform's credential store, which the owner sets, holding each account's secret under its credential name
    // (Account::credential). `keepSecret` stores a secret and returns false if it cannot, and `forgetSecret` removes
    // one and returns false if the store holds it still.
    Function<bool(PrStringView credential, PrStringView secret)> keepSecret;
    Function<bool(PrStringView credential)> forgetSecret;

    // Account callbacks that the owner sets, which start or stop an account's session as its record changes.
    Function<void(PrMailAccountId account)> startAccount;
    Function<void(PrMailAccountId account)> stopAccount;

    // OAuth sign-in callbacks for the settings form, which the owner sets. `beginSignIn` starts a sign-in for `signIn`,
    // ending any running one, and reports its progress through applySignIn, with `serial`, until it ends.
    // `cancelSignIn` ends the running sign-in.
    Function<void(const SignIn& signIn, uint32_t serial)> beginSignIn;
    uint32_t signIns = 0;               // the serial of the last sign-in begun
    Function<void()> cancelSignIn;

    // The settings dialog: the account being edited, and whether the privacy section is shown instead of the accounts.
    bool settingsRequested = false;
    bool settingsShown = false;         // the settings dialog was built open on the last frame
    AccountForm accountForm;
    bool privacyShown = false;

    // Sender images, which the owner sets up: the cache that lookups fill, the catalog that makes texture sources from
    // cache keys, and a callback that queues a sender for lookup of the kinds the user allows. The owner calls
    // applySenderImages when the cache gains new entries.
    PrStorage* PR_NULLABLE senderCache = nullptr;
    PrTextureCatalog* PR_NULLABLE senderTextures = nullptr;
    Function<void(PrStringView address, Privacy privacy)> wantSender;
    Function<void(Privacy privacy)> privacyChanged;  // the user changed the privacy settings to `privacy`
    Function<void()> lookUpSendersNow;               // runs the next batch now instead of at its random time
    uint32_t sendersWaiting = 0;                     // senders queued for the next batch, as last reported
    uint32_t sendersLookedUp = 0;                    // lookups in progress

    // What the interface read from the cache: the shown sender's images, by kind, and the images listed in the privacy
    // settings. Each is reread when its sender or the cache changes.
    String senderShown;
    String senderAsked;                          // the sender and kinds last asked for, which are not asked for again
    CachedSenderImage senderShownImages[2] = {}; // indexed by PrMailSenderImageKind
    Array<CachedSenderImage> senderCacheEntries;
    bool senderCacheStale = true;
    Array<const PrTextureSource*> senderSources;     // shown by this frame; released by the next frame

    // The draft text editor, and the draft being written, if any, which replaces the reader.
    PrTextEditor* PR_NULLABLE editor = nullptr;
    bool composing = false;
    Draft draft;
    PrTextEditorDocument* PR_NULLABLE draftText = nullptr;
    uint64_t draftGeneration = 0;       // counts drafts, so a file read late attaches to its own
    uint32_t attaching = 0;             // the draft's files being read to attach, which keep it from being sent
    String draftSaved;                  // the bytes of the draft's last save, which a save of the same skips
    PrClockTime draftSavedAt{};         // when the draft was last saved, on the clock
    String composeStatus;               // why the draft could not be sent or saved
    uint32_t toSend = 0;                // the accounts' messages to send that are not held, as of the last read
    PrLayoutNode editorBox = kPrLayoutNodeNone;
    PrVec2 editorExtent{};              // of the draft text, as of the last layout
    String notice;                      // the message from Courier's last background action
    Array<Problem> problems;            // failures since the user last cleared them, oldest first
    bool problemsRequested = false;     // open the problems dialog at the next build
    Array<Retrying> retrying;           // the accounts whose connection or sending fails, by account
    bool retryRequested = false;        // open the retry dialog at the next build

    // `tryNow`, which the owner sets, has `account` connect and send again at once, with its delays from the first
    // (prMailSessionResume).
    Function<void(PrMailAccountId)> tryNow;

    // Closing with a draft that cannot be saved waits for the user to choose: what closing loses, whether to ask at the
    // next build, and what closes Courier once the user chooses to close, which the owner sets.
    String closingWhy;
    bool closingRequested = false;
    Function<void()> quit;

    // The store's failure (prMailStoreStatus) that the user was last told of, and whether to tell them of it at the
    // next build: each new failure opens a dialog once.
    PrStatus storeStatus = PrStatus_Ok;
    bool storeStatusRequested = false;

    // The numbering of the shown folder's UIDs in `view` (PrMailFolder::uidValidity), which the selection and the
    // reader's message belong to, and changes to them name.
    uint32_t uidValidity = 0;

    // The edits of messages that the sessions have yet to finish, in the order asked. The interface shows them at once,
    // and what the server reports takes their place once each finishes.
    struct Edit {
        PrMailOperation operation = 0;
        PrMailAccountId account = 0;
        String folder;
        Array<uint32_t> uids;
        PrMailFlags add = 0;
        PrMailFlags remove = 0;
        bool moves = false;             // moves or deletes the messages, which leave `folder`
    };
    Array<Edit> edits;

    // A permanent deletion that waits for the user's confirmation: the messages of `folder` in `account`.
    struct Deleting {
        PrMailAccountId account = 0;
        String folder;
        uint32_t uidValidity = 0;       // the numbering of `uids` (PrMailFolder::uidValidity)
        Array<uint32_t> uids;
        bool requested = false;         // open the confirmation at the next build
    } deleting;
    MailNotice activity;                // the session's latest progress report, until its operation ends

    PrCommandRegistry* PR_NULLABLE commands = nullptr;
    PrAppKeymap* PR_NULLABLE keymap = nullptr;
    Array<Menu> menus;
    float menuHeight = 0;               // of the menu bar, as of the last layout
    PrLayoutNode menuBar = kPrLayoutNodeNone;
    bool paletteRequested = false;
    String paletteQuery;
    bool movePickerRequested = false;
    String moveQuery;                   // the move folder picker's filter text
    Array<String> recentMoves;          // folders recently chosen as move targets, most recent first

    PrMailState state = PrMailState_Connecting; // of the shown account's session
    String failure;                             // why the session is offline or was refused
    Map<PrMailAccountId, MailNotice> states;    // each account's latest session state report

    Array<Folder> folders;              // of the shown account
    Array<SidebarRow> sidebar;          // the folder pane's visible rows, for every account
    Array<PrKitTreeItem> sidebarItems;  // the tree position of each row in `sidebar`
    Set<PrMailAccountId> collapsed;     // accounts collapsed in the folder pane
    Set<String> collapsedFolders;       // folders collapsed in the folder pane, by sidebarFolderKey
    PrKitSelection folderCursor{};      // the folder pane's cursor and selection
    String folder;                      // the folder shown in the message list, or empty
    bool inboxWanted = false;           // the shown account opens its inbox once a listing finds it
    bool loadingMessages = false;       // the open folder's messages are not stored yet
    bool syncFailed = false;            // the open folder's last sync failed, so it syncs again at the next check

    uint32_t folderCount = 0;                   // messages in the open folder, in the current view
    uint32_t messageCount = 0;                  // list rows: the messages that pass the filter
    String filter;                              // words that each listed message contains, or empty
    PrMailSearch* PR_NULLABLE search = nullptr; // the search for the filter, whose words the list highlights
    bool filterRequested = false;               // move focus to the filter field at the next build

    // The pool that computes the message list for a filter or a non-default sort, which the owner sets, or null to
    // compute it immediately. `listingDone` runs on the pool's thread when a listing finishes; the owner then calls
    // takeListing on the interface's thread. Until a listing finishes, the list keeps showing the previous one.
    PrTaskPool* PR_NULLABLE pool = nullptr;
    Function<void()> listingDone;
    Listing* PR_NULLABLE listing = nullptr;
    uint64_t listRequest = 0;           // counts listing requests
    uint64_t listShown = 0;             // the request whose listing is in `order`
    PrMailAccountId orderAccount = 0;   // the account whose folder `order` lists
    String orderFolder;
    Set<uint32_t> selected;             // UIDs of the selected messages in the open folder
    bool stale = false;                 // the store has changed since the interface read it

    // The messages at the list cursor's anchor and lead, which keep the cursor on them as rows move.
    uint32_t anchorUid = 0;
    uint32_t leadUid = 0;

    // The message list's sort, initially newest first, its column widths, and the columns the user has hidden,
    // initially the recipient columns. With a filter, or a sort other than by date, `order` holds the listed UIDs in
    // order and `orderRows` maps each to its row; both are rebuilt when the store, the sort or the filter changes.
    PrKitTableSort sort{.keys = {{.column = MessageColumn_Date, .descending = true}}, .count = 1};
    float widths[MessageColumn_Count] = {};
    bool hiddenColumns[MessageColumn_Count] = {false, false, false, true, true, false, false};
    Array<uint32_t> order;
    Map<uint32_t, uint32_t> orderRows;

    // Without them, the list is the store's rows, but for `hiddenRows`, those of messages that edits not yet finished
    // take away, ascending.
    Array<uint32_t> hiddenRows;

    bool orderStale = true;
    PrKitSelection messageCursor{};
    Reading reading;

    float weights[3] = {1, 2, 3};       // each pane's share of the window width
};

// Creates Courier's commands and menus, and reads the locale. Set the kit, ui and app first.
void openCourier(Courier& c);

// Sets `account`'s session, or null while it is not running. The owner calls this as it starts and stops the account's
// session.
void setAccountSession(Courier& c, PrMailAccountId account, PrMailSession* PR_NULLABLE session);

// The folder that showAccount opens when it is given none.
enum {
    DefaultFolder_Inbox,
    DefaultFolder_None,
};
typedef uint8_t DefaultFolder;

// Shows `account` with `folder` open, or if `folder` is empty, the folder that `fallback` names. With no account, the
// interface shows only the settings.
void showAccount(Courier& c, PrMailAccountId account, PrStringView folder = {},
    DefaultFolder fallback = DefaultFolder_Inbox);

// Returns the connection state shown in `account`'s folder pane heading: "connecting", "signing in", "offline",
// "refused", "stopped" for a damaged store, "in use" while another session has the account, or "not running" while it
// has no session, and an empty string once it is ready.
PrStringView accountProgress(const Courier& c, PrMailAccountId account);

// How a folder pane row folds: collapsed, hiding the rows under it, or expanded, showing them.
enum : uint8_t {
    SidebarFold_Collapse,
    SidebarFold_Expand,
};
typedef uint8_t SidebarFold;

// Whether a sender's mail loads remote content.
enum {
    SenderTrust_Untrusted,
    SenderTrust_Trusted,
};
typedef uint8_t SenderTrust;

// Which mail loadRemoteContent loads remote content for.
enum {
    RemoteScope_Message,            // the message in the reader
    RemoteScope_Sender,             // all mail of its sender, whom it trusts
};
typedef uint8_t RemoteScope;

// Returns the shown account, or null if no account is shown.
const Account* PR_NULLABLE shownAccount(Courier& c);

// Closes the interface: saves the open draft, stops the listings, and frees the commands and the reader's resources.
void closeCourier(Courier& c);

// Returns a copy of `event`.
MailNotice mailNoticeOf(const PrMailEvent& event);

// Rereads the store: the folders, and the messages of the open folder.
void readStore(Courier& c);

// Rereads the store in response to a session event. The first folder listing opens the inbox, and a folder's first
// messages show with the newest selected.
void applyMailEvent(Courier& c, const MailNotice& notice);

// Applies an event of an account's session that has since stopped, as when the account restarted with new settings. Its
// state and operations say nothing of the account now, but its failures are problems all the same, a change that it
// sent or that the server refused is the user's, and what it wrote leaves the view stale.
void applyStoppedMailEvent(Courier& c, const MailNotice& notice);

// What a problem failed: work that Courier does by itself, or an action of the user.
enum {
    ProblemSource_Background,
    ProblemSource_User,
};
typedef uint8_t ProblemSource;

// Opens `url`, which the user followed, with the system's handler for it, and reports a failure as a problem.
void openLink(Courier& c, PrStringView url);

// A handoff that the store holds because a server refused it for good (PrMailHandoff::held).
struct HeldMessage {
    PrMailAccountId account = 0;
    PrMailHandoffKind kind = PrMailHandoffKind_Submit;
    String messageId;
    String reason;
    String subject;
};

// Whether a message is marked read.
enum {
    ReadMark_Read,
    ReadMark_Unread,
};
typedef uint8_t ReadMark;

// The longest that a changed draft goes unsaved, in milliseconds.
constexpr double kAutosaveMilliseconds = 30000;

// Answers a request to close Courier, from the user or the system. Returns true if it may close now: the store holds
// the draft, if there is one, with all of its files. Otherwise returns false and asks the user whether to keep Courier
// open, or to close anyway, which calls `quit`.
bool closeRequested(Courier& c);

// Asks the user which of the profiles `names` to open, or the name of a new one, and says why the profile chosen last
// did not open, if `problem` is not empty.
void askProfile(Courier& c, Array<String>&& names, String problem);

// Opens the profile `name` (Courier::startProfile), creating it if there is none. Does nothing if the name cannot name
// a profile.
void chooseProfile(Courier& c, PrStringView name);

// Tries again to open the open profile's store, which could not be opened (Courier::openStore).
void retryStore(Courier& c);

// Lets go of everything that reads the store, and of what Courier knows of it: the listing, the message being read, the
// view, and the draft's last save.
void releaseStore(Courier& c);

// Lets go of the store (releaseStore) and repairs it (Courier::repairStore), unless a repair is under way or the owner
// has none.
void repairStore(Courier& c);

// Ends a repair (Courier::repairStore) that returned `status` and lost what `repair` says: opens the store again, and
// tells the user what was lost, or why the repair failed.
void applyRepair(Courier& c, PrStatus status, const PrMailStoreRepair& repair);

// Returns what a repair that returned `status` and lost what `repair` says means for the user, or the empty string if
// it lost nothing.
String repairText(PrStatus status, const PrMailStoreRepair& repair);

// Declares one round of Courier's interface under `root`.
void buildCourier(Courier& c, PrLayoutNode root, PrVec2 extent);

// Records the menu bar's height from the frame's layout. Returns true if another frame would look different.
bool afterLayout(Courier& c);

// Returns the status line text: the session's connection state, the open folder and its message count, the session's
// current progress, and the latest notice.
String statusLine(const Courier& c);

} // namespace courier

PR_ASSUME_NONNULL_END
