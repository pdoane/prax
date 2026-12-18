// Courier's message list: the open folder's messages in the list's order and filter, the edits that the interface shows
// before the server reports them, the selection, and the commands on messages.

#include "apps/courier/message_list.h"

#include "pr/date_time.h"
#include "pr/hash.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_command.h"
#include "pr/kit_input.h"
#include "pr/kit_menu.h"
#include "pr/kit_text.h"
#include "pr/layout_tree.h"
#include "pr/mutex.h"
#include "pr/sort.h"
#include "pr/string_ops.h"
#include "pr/thread.h"
#include "pr/time.h"
#include "pr/ui_command.h"

#include "apps/courier/format.h"
#include "apps/courier/problems.h"
#include "apps/courier/reader.h"
#include "apps/courier/sidebar.h"

namespace courier {

// A message list query: the messages in `account`'s `folder` that match `filter`'s search, in `sort` order.
struct ListQuery {
    PrMailAccountId account = 0;
    String folder;
    String filter;
    bool filtered = false;              // the filter has at least one word
    PrKitTableSort sort{};
    Set<uint32_t> hidden;               // the messages that edits not yet finished take out of the folder
    Map<uint32_t, bool> seen;           // whether each message that they mark read or unread is read
};

// Computes message list listings on the owner's pool. One listing runs at a time and picks up the latest request when
// it starts, so a request that a later one replaces never runs. A listing stops early if the list asks for a different
// query, but not for a newer view of the same query, so listings still finish while a sync keeps changing the store.
// The mutex guards every field, shared by the pool's thread and the interface's.
struct Listing {
    PrMutex mutex{};
    PrCondition idle{};                 // signaled when the runner stops
    Function<void()> done;
    bool running = false;
    bool closed = false;

    // The pending request, with its own view.
    bool waiting = false;
    ListQuery next;
    PrMailView* PR_NULLABLE nextView = nullptr;
    uint64_t nextRequest = 0;

    // The most recently finished listing, until the interface takes it.
    bool finished = false;
    ListQuery result;
    uint64_t resultRequest = 0;
    Array<uint32_t> order;
};

namespace {

// Returns true if the list uses the store's order: by date, newest first, or reversed.
bool storeOrder(const Courier& c) {
    return c.sort.count == 0 || c.sort.keys[0].column == MessageColumn_Date;
}

// Returns `flags`, of message `uid` of `account`'s `folder`, with the edits not yet finished applied, in the order
// asked.
PrMailFlags editedFlags(const Courier& c, PrMailAccountId account, PrStringView folder, uint32_t uid, PrMailFlags flags) {
    for (const Courier::Edit& edit : c.edits) {
        if (!edit.moves && edit.account == account && edit.folder == folder && edit.uids.contains(uid))
            flags = (flags | edit.add) & ~edit.remove;
    }
    return flags;
}

// Returns true if an edit not yet finished takes message `uid` out of `account`'s `folder`.
bool editMoves(const Courier& c, PrMailAccountId account, PrStringView folder, uint32_t uid) {
    for (const Courier::Edit& edit : c.edits) {
        if (edit.moves && edit.account == account && edit.folder == folder && edit.uids.contains(uid))
            return true;
    }
    return false;
}

bool reversed(const Courier& c) {
    return c.sort.count != 0 && c.sort.keys[0].column == MessageColumn_Date && !c.sort.keys[0].descending;
}

// A message's sort keys: its row in the store's order, and its column values.
struct OrderedMessage {
    uint32_t uid;
    uint32_t row;
    bool seen;
    bool kept;
    String from;
    String to;
    String cc;
    String subject;
};

// Compares `a` and `b` by `column`, ascending. Date compares by the store's order, which is newest first.
int compareMessages(const OrderedMessage& a, const OrderedMessage& b, uint32_t column) {
    switch (column) {
        case MessageColumn_Read:
            return int(a.seen) - int(b.seen);
        case MessageColumn_Local:
            return int(b.kept) - int(a.kept);
        case MessageColumn_From:
            return prStringCompareNatural(a.from, b.from);
        case MessageColumn_To:
            return prStringCompareNatural(a.to, b.to);
        case MessageColumn_Cc:
            return prStringCompareNatural(a.cc, b.cc);
        case MessageColumn_Subject:
            return prStringCompareNatural(a.subject, b.subject);
        default:
            return a.row < b.row ? 1 : a.row > b.row ? -1 : 0;
    }
}

bool sameQuery(const ListQuery& a, const ListQuery& b) {
    if (a.account != b.account || a.folder != b.folder || a.filter != b.filter || a.sort.count != b.sort.count ||
            a.hidden.count() != b.hidden.count())
        return false;
    for (uint32_t uid : a.hidden) {
        if (!b.hidden.contains(uid))
            return false;
    }
    for (uint32_t i = 0; i < a.sort.count; ++i) {
        if (a.sort.keys[i].column != b.sort.keys[i].column || a.sort.keys[i].descending != b.sort.keys[i].descending)
            return false;
    }
    return true;
}

// Returns the list's current query.
ListQuery queryOf(const Courier& c) {
    bool filtered = c.search != nullptr && prMailSearchWordCount(c.search) != 0;
    ListQuery query{.account = c.account, .folder = c.folder, .filter = c.filter, .filtered = filtered, .sort = c.sort};
    for (const Courier::Edit& edit : c.edits) {
        if (edit.account != c.account || edit.folder != c.folder)
            continue;
        for (uint32_t uid : edit.uids) {
            if (edit.moves)
                query.hidden.add(uid);
            else if ((edit.add & PrMailFlag_Seen) != 0)
                query.seen.set(uid, true);
            else if ((edit.remove & PrMailFlag_Seen) != 0)
                query.seen.set(uid, false);
        }
    }
    return query;
}

// Writes the UIDs of the messages in `view` that match `query`, in its order, to `out`. Each sort key breaks ties left
// by the keys before it, and messages that tie on every key are ordered newest first. Checks `stop` between chunks of
// messages; once it returns true, returns false and leaves `out` partial.
bool listMessages(PrMailView* view, const ListQuery& query, Array<uint32_t>& out, const Function<bool()>& stop) {
    out.clear();
    // Format the recipients only if the sort uses them.
    bool recipients = false;
    for (uint32_t i = 0; i < query.sort.count; ++i) {
        uint32_t column = query.sort.keys[i].column;
        recipients = recipients || column == MessageColumn_To || column == MessageColumn_Cc;
    }
    uint32_t count = prMailViewMessageCount(view, query.account, query.folder);
    Array<OrderedMessage> messages;
    PrMailSearch* search = prMailSearchCreate(query.filter);
    PrMailSummary chunk[256];
    bool stopped = false;
    for (uint32_t first = 0; first < count && !stopped;) {
        if (stop && stop()) {
            stopped = true;
            break;
        }
        uint32_t read = prMailViewMessages(view, query.account, query.folder, first, 256, chunk);
        if (read == 0)
            break;
        for (uint32_t i = 0; i < read; ++i) {
            const PrMailSummary& message = chunk[i];
            if (query.hidden.contains(message.uid) || !prMailSearchMatches(search, &message))
                continue;
            const bool* marked = query.seen.get(message.uid);
            OrderedMessage ordered{
                .uid = message.uid,
                .row = first + i,
                .seen = marked != nullptr ? *marked : (message.flags & PrMailFlag_Seen) != 0,
                .kept = message.bodyKept,
                .from = String(message.fromName.isEmpty() ? message.fromAddress : message.fromName),
                .subject = String(message.subject),
            };
            if (recipients) {
                ordered.to = shownAddresses(message.to, PrMimeAddressShow_Name);
                ordered.cc = shownAddresses(message.cc, PrMimeAddressShow_Name);
            }
            messages.push(static_cast<OrderedMessage&&>(ordered));
        }
        first += read;
    }
    prMailSearchDestroy(search);
    if (stopped)
        return false;
    const PrKitTableSort& sort = query.sort;
    sortItems(messages.span(), [&](const OrderedMessage& a, const OrderedMessage& b) {
        for (uint32_t i = 0; i < sort.count; ++i) {
            int order = compareMessages(a, b, sort.keys[i].column);
            if (order != 0)
                return sort.keys[i].descending ? order > 0 : order < 0;
        }
        return a.row < b.row;
    });
    for (const OrderedMessage& message : messages)
        out.push(message.uid);
    return true;
}

// Shows `order`, the listing for request `request` of `query`, in the list. The selection keeps only messages that it
// lists.
void showListing(Courier& c, const ListQuery& query, uint64_t request, Array<uint32_t>&& order) {
    c.order = static_cast<Array<uint32_t>&&>(order);
    c.orderRows.clear();
    for (uint32_t i = 0; i < c.order.count(); ++i)
        c.orderRows.set(c.order[i], i);
    c.messageCount = c.order.count();
    c.listShown = request;
    c.orderAccount = query.account;
    c.orderFolder = query.folder;
    if (!query.filtered)
        return;
    Set<uint32_t> kept;
    for (uint32_t uid : c.selected) {
        if (c.orderRows.get(uid) != nullptr)
            kept.add(uid);
    }
    if (kept.count() != c.selected.count())
        c.selected = static_cast<Set<uint32_t>&&>(kept);
}

// Runs `context`'s listing requests until none are pending.
void runListings(void* context) {
    Listing& l = *static_cast<Listing*>(context);
    prMutexLock(&l.mutex);
    while (l.waiting && !l.closed) {
        ListQuery query = static_cast<ListQuery&&>(l.next);
        PrMailView* view = l.nextView;
        uint64_t request = l.nextRequest;
        l.waiting = false;
        l.nextView = nullptr;
        prMutexUnlock(&l.mutex);
        Array<uint32_t> order;
        bool listed = listMessages(view, query, order, [&l, &query] {
            prMutexLock(&l.mutex);
            bool stop = l.closed || (l.waiting && !sameQuery(l.next, query));
            prMutexUnlock(&l.mutex);
            return stop;
        });
        prMailViewRelease(view);
        prMutexLock(&l.mutex);
        if (listed && !l.closed) {
            l.result = static_cast<ListQuery&&>(query);
            l.resultRequest = request;
            l.order = static_cast<Array<uint32_t>&&>(order);
            l.finished = true;
            if (l.done)
                l.done();
        }
    }
    l.running = false;
    prConditionBroadcast(&l.idle);
    prMutexUnlock(&l.mutex);
}

// Moves the list cursor back to the rows of the messages it was on, which may have moved.
void placeCursor(Courier& c) {
    uint32_t anchor = c.anchorUid != 0 ? messageRowOf(c, c.anchorUid) : kPrMailNone;
    uint32_t lead = c.leadUid != 0 ? messageRowOf(c, c.leadUid) : kPrMailNone;
    if (anchor != kPrMailNone)
        c.messageCursor.anchor = anchor;
    if (lead != kPrMailNone)
        c.messageCursor.lead = lead;
}

// The commands of a message's context menu, which act on the reader's message.
constexpr PrStringView kRowCommands[] = {
    "message.reply", "message.replyAll", "message.forward", "", "message.toggleRead", "message.download",
    "message.purge", "", "message.moveToInbox", "message.delete",
};

// How many recent move targets a row's menu lists before the folder picker for other folders.
constexpr uint32_t kRecentMoves = 5;

// Declares the context menu of the message row at `index`. Opening it on an unselected message selects only that
// message, so the commands act on it. Opening it on a selected message keeps the selection, so the commands act on all
// selected messages.
void buildRowMenu(Courier& c, PrLayoutNode row, uint32_t index) {
    PrLayoutNode menu = prKitContextMenu(c.kit, row, {.key = prHashString("row.menu", index)}, {.minWidth = 200});
    if (menu == kPrLayoutNodeNone)
        return;
    PrMailSummary message;
    if (messageAt(c, index, &message) && !c.selected.contains(message.uid))
        showMessage(c, index);
    for (PrStringView id : kRowCommands) {
        if (id.isEmpty())
            prKitMenuSeparator(c.kit, menu, {});
        else
            prKitRegistryMenuItem(c.kit, menu, c.commands, c.keymap, id, {});
    }
    // The recent move targets, and the picker for any folder.
    prKitMenuSeparator(c.kit, menu, {});
    String chosen;
    uint32_t shown = 0;
    for (const String& name : c.recentMoves) {
        const Folder* folder = moveTarget(c, name);
        if (folder == nullptr || shown == kRecentMoves)
            continue;
        ++shown;
        String text = format("Move to {}", shownName(*folder));
        PrLayoutNode item = prKitMenuItem(c.kit, menu, {.key = prHashString(folder->name, 1), .text = text}, {});
        if (prKitActivated(c.kit, item))
            chosen = folder->name;
    }
    prKitRegistryMenuItem(c.kit, menu, c.commands, c.keymap, "message.moveTo", {});
    if (!chosen.isEmpty())
        chooseMove(c, chosen);
}

// Takes `gone`, the messages of the open folder that the user just moved or deleted, out of the list, which was at row
// `index` before, and shows the message that takes their place. A sorted or filtered list shows its listing until the
// next one arrives from the pool: the messages leave it now, as they leave the store, so that the rows close up, and no
// listing asked for before, which lists the store as it was, is shown after.
void leaveList(Courier& c, const Array<uint32_t>& gone, uint32_t index) {
    clearReading(c);
    c.selected.clear();
    if (listed(c) && !c.order.isEmpty()) {
        Set<uint32_t> left;
        for (uint32_t uid : gone)
            left.add(uid);
        uint32_t kept = 0;
        for (uint32_t i = 0; i < c.order.count(); ++i) {
            if (!left.contains(c.order[i]))
                c.order[kept++] = c.order[i];
        }
        c.order.resize(kept);
        c.orderRows.clear();
        for (uint32_t i = 0; i < c.order.count(); ++i)
            c.orderRows.set(c.order[i], i);
        c.messageCount = c.order.count();
        c.listShown = c.listRequest;
    }
    readStore(c);
    if (index == kPrMailNone)
        return;
    if (index < c.messageCount)
        showMessage(c, index);
    else if (index != 0)
        showMessage(c, index - 1);
}

} // namespace

void countEdits(Courier& c) {
    for (Folder& folder : c.folders) {
        Set<uint32_t> counted;
        for (const Courier::Edit& edit : c.edits) {
            if (edit.account != c.account || edit.folder != folder.name)
                continue;
            for (uint32_t uid : edit.uids) {
                PrMailSummary stored;
                if (counted.contains(uid) || !prMailViewMessage(c.view, c.account, folder.name, uid, &stored))
                    continue;
                counted.add(uid);
                uint32_t wasUnseen = (stored.flags & PrMailFlag_Seen) == 0 ? 1 : 0;
                if (editMoves(c, c.account, folder.name, uid)) {
                    folder.messages -= folder.messages != 0 ? 1 : 0;
                    folder.unseen -= folder.unseen >= wasUnseen ? wasUnseen : 0;
                    continue;
                }
                bool unseen = (editedFlags(c, c.account, folder.name, uid, stored.flags) & PrMailFlag_Seen) == 0;
                if (unseen && wasUnseen == 0)
                    ++folder.unseen;
                else if (!unseen && wasUnseen != 0 && folder.unseen != 0)
                    --folder.unseen;
            }
        }
    }
}

bool listed(const Courier& c) {
    return !storeOrder(c) || !c.filter.isEmpty();
}

void orderMessages(Courier& c) {
    if (!c.orderStale)
        return;
    c.orderStale = false;
    ++c.listRequest;
    c.hiddenRows.clear();
    if (!listed(c) || c.view == nullptr || c.folder.isEmpty()) {
        c.order.clear();
        c.orderRows.clear();
        for (const Courier::Edit& edit : c.edits) {
            if (!edit.moves || edit.account != c.account || edit.folder != c.folder || c.view == nullptr)
                continue;
            for (uint32_t uid : edit.uids) {
                uint32_t row = prMailViewMessageIndex(c.view, c.account, c.folder, uid);
                if (row != kPrMailNone && !c.hiddenRows.contains(row))
                    c.hiddenRows.push(row);
            }
        }
        sortItems(c.hiddenRows.span(), [](uint32_t a, uint32_t b) { return a < b; });
        c.messageCount = c.folderCount - c.hiddenRows.count();
        c.listShown = c.listRequest;
        c.orderAccount = c.account;
        c.orderFolder = c.folder;
        return;
    }
    ListQuery query = queryOf(c);
    if (c.orderAccount != c.account || c.orderFolder != c.folder) {
        c.order.clear();
        c.orderRows.clear();
        c.messageCount = 0;
        c.orderAccount = c.account;
        c.orderFolder = c.folder;
    }
    if (c.pool == nullptr) {
        Array<uint32_t> order;
        listMessages(c.view, query, order, {});
        showListing(c, query, c.listRequest, static_cast<Array<uint32_t>&&>(order));
        return;
    }
    if (c.listing == nullptr) {
        c.listing = new Listing;
        prMutexInit(&c.listing->mutex);
        prConditionInit(&c.listing->idle);
        c.listing->done = c.listingDone;
    }
    Listing& l = *c.listing;
    prMutexLock(&l.mutex);
    prMailViewRelease(l.nextView);
    l.next = static_cast<ListQuery&&>(query);
    l.nextView = prMailViewCopy(c.view);
    l.nextRequest = c.listRequest;
    l.waiting = true;
    bool start = !l.running;
    l.running = true;
    prMutexUnlock(&l.mutex);
    if (start)
        prTaskPoolPost(c.pool, runListings, &l);
}

bool requestEdit(Courier& c, Courier::Edit&& edit, uint32_t uidValidity, PrStringView what, ProblemSource source,
        PrStringView to) {
    PrMailSession* const* found = c.sessions.get(edit.account);
    PrMailSession* engine = found != nullptr ? *found : nullptr;
    if (engine == nullptr) {
        reportProblem(c, edit.account, what, "the account is not signed in", source);
        return false;
    }
    const uint32_t* uids = edit.uids.data();
    uint32_t count = edit.uids.count();
    if (edit.moves)
        edit.operation = prMailSessionMove(engine, edit.folder, uidValidity, uids, count, to);
    else
        edit.operation = prMailSessionSetFlags(engine, edit.folder, uidValidity, uids, count, edit.add, edit.remove);
    c.edits.push(static_cast<Courier::Edit&&>(edit));
    readStore(c);
    return true;
}

void stepMessage(Courier& c, int32_t step) {
    if (c.messageCount == 0)
        return;
    int64_t at = int64_t(c.messageCursor.lead) + step;
    at = at < 0 ? 0 : at >= int64_t(c.messageCount) ? int64_t(c.messageCount) - 1 : at;
    showMessage(c, uint32_t(at));
}

void buildDeleteConfirmation(Courier& c, PrLayoutNode bar) {
    PrLayoutNode trigger = prKitBox(c.kit, bar, {.key = prHashString("delete.confirm.anchor", 0)}, {});
    if (c.deleting.requested)
        prKitSetOpen(c.kit, trigger, true);
    c.deleting.requested = false;
    PrLayoutNode body = prKitDialog(c.kit, trigger, {.key = prHashString("delete.confirm", 0), .title = "Delete"}, {});
    if (body == kPrLayoutNodeNone) {
        c.deleting = Courier::Deleting{};
        return;
    }
    uint32_t count = c.deleting.uids.count();
    String text = format("Delete {} permanently? This cannot be undone.",
        count == 1 ? String("this message") : format("these {} messages", count));
    prKitLabel(c.kit, body, {.text = text}, {});
    PrLayoutNode footer = prKitDialogFooter(c.kit, body);
    PrKitButton cancel{.key = prHashString("delete.cancel", 0), .text = "Cancel"};
    bool cancelled = prKitActivated(c.kit, prKitButton(c.kit, footer, cancel, {}));
    PrKitButton remove{.key = prHashString("delete.confirmed", 0), .text = "Delete"};
    bool confirmed = prKitActivated(c.kit, prKitButton(c.kit, footer, remove, {.variant = PrKitButtonVariant_Danger}));
    if (confirmed)
        deleteConfirmed(c);
    if (confirmed || cancelled) {
        c.deleting = Courier::Deleting{};
        prKitSetOpen(c.kit, trigger, false);
    }
}

bool hasTargets(const Courier& c) {
    return c.view != nullptr && (!c.selected.isEmpty() || c.reading.uid != 0);
}

const Folder* moveTarget(const Courier& c, PrStringView name) {
    for (const Folder& folder : c.folders) {
        if (folder.name == name)
            return folder.selectable && folder.name != c.folder ? &folder : nullptr;
    }
    return nullptr;
}

void buildMovePicker(Courier& c, PrLayoutNode trigger) {
    Array<const Folder*> listed;
    auto list = [&](const Folder* folder) {
        if (folder != nullptr && !listed.contains(folder) &&
                prCommandMatches(c.moveQuery, shownName(*folder), parentName(*folder)))
            listed.push(folder);
    };
    for (const String& name : c.recentMoves)
        list(moveTarget(c, name));
    for (const Folder& folder : c.folders)
        list(moveTarget(c, folder.name));
    PrLayoutNode palette = prKitCommandPalette(c.kit, trigger, {
        .key = prHashString("move.picker", 0),
        .prompt = "Move to folder",
        .count = listed.count(),
        .query = c.moveQuery,
        .searchable = true,
    });
    if (palette == kPrLayoutNodeNone) {
        c.moveQuery.clear();
        return;
    }
    // Run the move after the list is built, so that it does not change what the list is reading.
    String chosen;
    for (const Folder* folder : listed) {
        PrKitCommandItem item{
            .key = prHashString(folder->name, 2),
            .text = shownName(*folder),
            .category = parentName(*folder),
            .icon = iconOf(*folder),
        };
        if (prKitActivated(c.kit, prKitCommandItem(c.kit, palette, item)))
            chosen = folder->name;
    }
    prKitCommandPaletteFooter(c.kit, palette);
    PrStringView query{};
    if (prKitTextChanged(c.kit, palette, &query))
        c.moveQuery = query;
    if (!chosen.isEmpty())
        chooseMove(c, chosen);
}

void buildMessages(Courier& c, PrLayoutNode pane) {
    // The filter field, above the list. Escape clears it.
    PrLayoutNode bar = prKitBox(c.kit, pane, {}, {
        .direction = PrKitDirection_Row,
        .padding = prKitEdgesXY(kPrKitSpace1, kPrKitSpace2),
    });
    PrKitTextField filter{
        .key = prHashString("filter", 0),
        .text = c.filter,
        .placeholder = "Filter",
        .icon = PrIconKind_Search,
        .clearable = true,
    };
    PrLayoutNode field = prKitTextField(c.kit, bar, filter, {.size = PrKitControlSize_Sm});
    if (c.filterRequested) {
        prUiSetFocus(c.ui, field);
        c.filterRequested = false;
    }
    PrStringView text{};
    if (prKitTextChanged(c.kit, field, &text))
        setFilter(c, text);
    else if (!c.filter.isEmpty() && prUiKeyPressed(c.ui, field, PrAppKey_Escape, 0))
        setFilter(c, {});
    // The read state and stored-body columns come first, side by side, then the message's columns. Every column sorts,
    // the text columns resize, and the name and date columns can be hidden.
    const PrKitTableColumn columns[MessageColumn_Count] = {
        {.icon = PrIconKind_Dot, .width = 12, .align = PrKitTextAlign_Center, .sortable = true},
        {.icon = PrIconKind_HardDrive, .width = 14, .align = PrKitTextAlign_Center, .sortable = true, .snug = true},
        {
            .label = "From",
            .width = 120,
            .flex = PrKitFlex_Fill,
            .weight = 1,
            .sortable = true,
            .resizable = true,
            .hideable = true,
        },
        {
            .label = "To",
            .width = 120,
            .flex = PrKitFlex_Fill,
            .weight = 1,
            .sortable = true,
            .resizable = true,
            .hideable = true,
        },
        {
            .label = "Cc",
            .width = 100,
            .flex = PrKitFlex_Fill,
            .weight = 1,
            .sortable = true,
            .resizable = true,
            .hideable = true,
        },
        {.label = "Subject", .width = 160, .flex = PrKitFlex_Fill, .weight = 2, .sortable = true, .resizable = true},
        {.label = "Date", .width = 96, .align = PrKitTextAlign_End, .sortable = true, .hideable = true},
    };
    orderMessages(c);
    placeCursor(c);
    // The cells highlight the filter's words.
    Array<PrStringView> search;
    for (uint32_t i = 0; c.search != nullptr && i < prMailSearchWordCount(c.search); ++i)
        search.push(prMailSearchWord(c.search, i));
    PrLayoutNode table = prKitTable(c.kit, pane, {
        .key = prHashString("messages", 0),
        .count = c.messageCount,
        .selection = &c.messageCursor,
        .columns = columns,
        .columnCount = MessageColumn_Count,
        .sort = &c.sort,
        .widths = c.widths,
        .hidden = c.hiddenColumns,
        .search = search.data(),
        .searchCount = search.count(),
    }, {.rowHeight = kRowHeight, .tileWidth = 0, .place = {.flex = PrKitFlex_Fill}});
    if (prKitSorted(c.kit, table))
        c.orderStale = true;
    PrTimeSystem now = prClockSystemNow(c.clock);
    PrDateTime today = localTime(c, now);
    PrKitRowWindow window = prKitListWindow(c.kit, table);
    // Read only the visible rows from the store: as ranges in the store's order, or one by one in any other order. The
    // summaries' text belongs to the view, which a row menu's command may replace, so the menus come after every row.
    struct RowMenu {
        PrLayoutNode row;
        uint32_t index;
    };
    Array<RowMenu> menus;
    auto buildRow = [&](uint32_t i, const PrMailSummary& message) {
        // A message whose summary cannot be read shows as such, neither read nor unread.
        bool seen = (shownFlags(c, message.uid, message.flags) & PrMailFlag_Seen) != 0 || message.unreadable;
        PrLayoutNode row = prKitTableRow(c.kit, table,
            {.index = i, .item = message.uid, .selected = c.selected.contains(message.uid)});
        menus.push(RowMenu{.row = row, .index = i});
        // An unread message has a dot and bold, bright text. A read message is muted.
        PrKitTextRole role = seen ? PrKitTextRole_Body : PrKitTextRole_Strong;
        PrKitTone tone = seen ? PrKitTone_Muted : PrKitTone_Primary;
        prKitTableCell(c.kit, row, {
            .column = MessageColumn_Read,
            .text = seen ? "" : "\xE2\x97\x8F",
            .role = PrKitTextRole_BodySmall,
            .tone = PrKitTone_Accent,
        });
        prKitTableCell(c.kit, row, {
            .column = MessageColumn_Local,
            .icon = PrIconKind(message.bodyKept ? PrIconKind_HardDrive : PrIconKind_None),
            .role = PrKitTextRole_BodySmall,
            .tone = PrKitTone_Muted,
        });
        auto textCell = [&](uint32_t column, PrStringView text) {
            prKitTableCell(c.kit, row, {.column = column, .text = text, .role = role, .tone = tone});
        };
        textCell(MessageColumn_From, message.fromName.isEmpty() ? message.fromAddress : message.fromName);
        // Format the recipients only if their columns are visible.
        if (!c.hiddenColumns[MessageColumn_To])
            textCell(MessageColumn_To, shownAddresses(message.to, PrMimeAddressShow_Name));
        if (!c.hiddenColumns[MessageColumn_Cc])
            textCell(MessageColumn_Cc, shownAddresses(message.cc, PrMimeAddressShow_Name));
        textCell(MessageColumn_Subject, subjectShown(message));
        String date = shortDate(c, message.date, today);
        prKitTableCell(c.kit, row,
            {.column = MessageColumn_Date, .text = date, .role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted});
    };
    if (c.view != nullptr && !listed(c) && !reversed(c)) {
        PrMailSummary rows[64];
        for (uint32_t done = 0; done < window.count;) {
            uint32_t wanted = window.count - done < 64 ? window.count - done : 64;
            uint32_t read = prMailViewMessages(c.view, c.account, c.folder, window.first + done, wanted, rows);
            for (uint32_t r = 0; r < read; ++r)
                buildRow(window.first + done + r, rows[r]);
            if (read < wanted)
                break;
            done += read;
        }
    } else {
        // A listing from the pool may name a message that the store no longer holds, until the next listing comes: its
        // row is left out, and the rows after it are shown.
        for (uint32_t k = 0; k < window.count; ++k) {
            PrMailSummary message;
            if (messageAt(c, window.first + k, &message))
                buildRow(window.first + k, message);
        }
    }
    for (const RowMenu& menu : menus)
        buildRowMenu(c, menu.row, menu.index);
    PrKitSelectionEdit edit{};
    if (prKitSelectionEdited(c.kit, table, &edit))
        editSelection(c, edit);
    // Track the cursor by message, because a sync or a sort can move messages to other rows.
    c.anchorUid = messageUidAt(c, c.messageCursor.anchor);
    c.leadUid = messageUidAt(c, c.messageCursor.lead);
}

bool messageAt(Courier& c, uint32_t index, PrMailSummary* out) {
    uint32_t uid = messageUidAt(c, index);
    return uid != 0 && prMailViewMessage(c.view, c.account, c.folder, uid, out);
}

PrMailFlags shownFlags(const Courier& c, uint32_t uid, PrMailFlags flags) {
    return editedFlags(c, c.account, c.folder, uid, flags);
}

uint32_t messageUidAt(Courier& c, uint32_t index) {
    if (c.view == nullptr || c.folder.isEmpty() || index >= c.messageCount)
        return 0;
    orderMessages(c);
    if (listed(c))
        return index < c.order.count() ? c.order[index] : 0;
    uint32_t uid = 0;
    uint32_t row = reversed(c) ? c.messageCount - 1 - index : index;
    for (uint32_t hidden : c.hiddenRows)
        row += hidden <= row ? 1 : 0;
    return prMailViewMessageUids(c.view, c.account, c.folder, row, 1, &uid) == 1 ? uid : 0;
}

uint32_t messageRowOf(Courier& c, uint32_t uid) {
    if (c.view == nullptr || c.folder.isEmpty())
        return kPrMailNone;
    orderMessages(c);
    if (listed(c)) {
        const uint32_t* row = c.orderRows.get(uid);
        return row != nullptr ? *row : kPrMailNone;
    }
    uint32_t row = prMailViewMessageIndex(c.view, c.account, c.folder, uid);
    if (row == kPrMailNone || c.hiddenRows.contains(row))
        return kPrMailNone;
    uint32_t before = 0;
    for (uint32_t hidden : c.hiddenRows)
        before += hidden < row ? 1 : 0;
    row -= before;
    return !reversed(c) ? row : c.messageCount - 1 - row;
}

void showMessage(Courier& c, uint32_t index) {
    PrMailSummary message;
    if (!messageAt(c, index, &message))
        return;
    c.messageCursor = PrKitSelection{index, index};
    c.anchorUid = message.uid;
    c.leadUid = message.uid;
    c.selected.clear();
    c.selected.add(message.uid);
    read(c, message.uid);
}

void editSelection(Courier& c, const PrKitSelectionEdit& edit) {
    if (c.view == nullptr || edit.op == PrKitSelectionOp_None)
        return;
    Array<uint32_t> uids;
    for (uint32_t i = edit.first; i < edit.first + edit.count; ++i) {
        uint32_t uid = messageUidAt(c, i);
        if (uid != 0)
            uids.push(uid);
    }
    if (edit.op == PrKitSelectionOp_Replace)
        c.selected.clear();
    for (uint32_t uid : uids) {
        if (edit.op == PrKitSelectionOp_Toggle && c.selected.contains(uid))
            c.selected.erase(uid);
        else
            c.selected.add(uid);
    }
    // Show a single selected message. If several or none are selected, the reader says so.
    if (c.selected.count() == 1)
        read(c, c.selected.items()[0]);
    else
        clearReading(c);
}

Array<uint32_t> targetMessages(Courier& c) {
    Array<uint32_t> targets;
    for (uint32_t uid : c.selected)
        targets.push(uid);
    if (targets.isEmpty() && c.reading.uid != 0)
        targets.push(c.reading.uid);
    // In list order.
    sortItems(targets.span(), [&](uint32_t a, uint32_t b) { return messageRowOf(c, a) < messageRowOf(c, b); });
    return targets;
}

void markTargets(Courier& c, ReadMark mark) {
    Array<uint32_t> targets = targetMessages(c);
    if (c.store == nullptr || targets.isEmpty())
        return;
    Courier::Edit edit{
        .account = c.account,
        .folder = c.folder,
        .uids = static_cast<Array<uint32_t>&&>(targets),
        .add = mark == ReadMark_Read ? PrMailFlag_Seen : PrMailFlags(0),
        .remove = mark == ReadMark_Read ? PrMailFlags(0) : PrMailFlag_Seen,
    };
    requestEdit(c, static_cast<Courier::Edit&&>(edit), c.uidValidity,
        mark == ReadMark_Read ? "marking messages read" : "marking messages unread", ProblemSource_User);
}

void downloadTargets(Courier& c) {
    Array<uint32_t> targets = targetMessages(c);
    if (c.session == nullptr || targets.isEmpty())
        return;
    // A few bodies are fetched as interactive work; many go in the background, behind what the user opens.
    PrMailPriority priority = targets.count() <= 20 ? PrMailPriority_Interactive : PrMailPriority_Background;
    prMailSessionFetchBodies(c.session, c.folder, targets.data(), targets.count(), priority);
}

void purgeTargets(Courier& c) {
    Array<uint32_t> targets = targetMessages(c);
    if (c.store == nullptr || targets.isEmpty())
        return;
    uint32_t purged = prMailStorePurge(c.store, c.account, c.folder, targets.data(), targets.count());
    if (storeTook(c, c.account, "removing local copies", purged != 0, ProblemSource_User))
        c.notice = format("local copies removed: {}", grouped(c, purged));
    readStore(c);
}

void takeListing(Courier& c) {
    if (c.listing == nullptr)
        return;
    Listing& l = *c.listing;
    prMutexLock(&l.mutex);
    bool finished = l.finished;
    ListQuery query = static_cast<ListQuery&&>(l.result);
    uint64_t request = l.resultRequest;
    Array<uint32_t> order = static_cast<Array<uint32_t>&&>(l.order);
    l.finished = false;
    prMutexUnlock(&l.mutex);
    if (finished && request > c.listShown && listed(c) && sameQuery(query, queryOf(c)))
        showListing(c, query, request, static_cast<Array<uint32_t>&&>(order));
}

void setFilter(Courier& c, PrStringView filter) {
    c.filter = filter;
    prMailSearchDestroy(c.search);
    c.search = prMailSearchCreate(filter);
    c.orderStale = true;
    orderMessages(c);
}

void moveTargets(Courier& c, PrStringView to) {
    Array<uint32_t> targets = targetMessages(c);
    if (c.store == nullptr || c.view == nullptr || targets.isEmpty() || to.isEmpty() || to == c.folder)
        return;
    uint32_t index = messageRowOf(c, targets[0]);
    Courier::Edit edit{.account = c.account, .folder = c.folder, .uids = targets, .moves = true};
    // Messages that did not move stay, and stay selected.
    if (!requestEdit(c, static_cast<Courier::Edit&&>(edit), c.uidValidity, "moving messages", ProblemSource_User, to))
        return;
    leaveList(c, targets, index);
}

void chooseMove(Courier& c, PrStringView to) {
    c.recentMoves.removeFirst(to);
    c.recentMoves.insert(0, String(to));
    moveTargets(c, to);
}

void deleteTargets(Courier& c) {
    PrStringView trash = {};
    for (const Folder& folder : c.folders) {
        if (folder.role == PrMailRole_Trash && folder.name != c.folder)
            trash = folder.name;
    }
    if (!trash.isEmpty()) {
        moveTargets(c, trash);
        return;
    }
    // Deleting messages permanently cannot be undone, so it waits for the user to confirm it.
    Array<uint32_t> targets = targetMessages(c);
    if (targets.isEmpty())
        return;
    c.deleting.account = c.account;
    c.deleting.folder = c.folder;
    c.deleting.uidValidity = c.uidValidity;
    c.deleting.uids = static_cast<Array<uint32_t>&&>(targets);
    c.deleting.requested = true;
}

void deleteConfirmed(Courier& c) {
    Courier::Deleting deleting = static_cast<Courier::Deleting&&>(c.deleting);
    c.deleting = Courier::Deleting{};
    if (c.store == nullptr || deleting.uids.isEmpty())
        return;
    bool shown = deleting.account == c.account && deleting.folder == c.folder;
    uint32_t index = shown ? messageRowOf(c, deleting.uids[0]) : kPrMailNone;
    Courier::Edit edit{.account = deleting.account, .folder = deleting.folder, .uids = deleting.uids, .moves = true};
    bool took = requestEdit(c, static_cast<Courier::Edit&&>(edit), deleting.uidValidity, "deleting messages",
        ProblemSource_User, "");
    if (shown && took)
        leaveList(c, deleting.uids, index);
}

void stopListing(Courier& c) {
    if (c.listing == nullptr)
        return;
    Listing& l = *c.listing;
    prMutexLock(&l.mutex);
    l.closed = true;
    while (l.running)
        prConditionWait(&l.idle, &l.mutex);
    prMailViewRelease(l.nextView);
    prMutexUnlock(&l.mutex);
    prConditionReset(&l.idle);
    prMutexReset(&l.mutex);
    delete c.listing;
    c.listing = nullptr;
}

} // namespace courier
