// Courier's folder pane: each account's folders, as a tree, and opening them.

#include "apps/courier/sidebar.h"

#include "pr/hash.h"
#include "pr/layout_tree.h"
#include "pr/sort.h"
#include "pr/string_ops.h"

#include "apps/courier/message_list.h"
#include "apps/courier/reader.h"

namespace courier {

namespace {

// Returns the key under which the folder pane records that a folder of `account` is collapsed.
String sidebarFolderKey(PrMailAccountId account, PrStringView name) {
    return format("{}/{}", account, name);
}

// Adds rows for `account`'s `folders`, in foldersOf order, to the folder pane as a tree rooted at `depth`. Folders with
// a role are at the top level; any other folder is nested under the folder whose name, followed by the hierarchy
// delimiter, is a prefix of its own, if there is one. The folders under a collapsed folder are not shown.
void addFolderRows(Courier& c, PrMailAccountId account, Array<Folder>& folders, uint32_t depth) {
    constexpr uint32_t kNoParent = 0xffffffffu;
    Array<uint32_t> parents(folders.count(), kNoParent);
    Array<Array<uint32_t>> children(folders.count());
    Array<uint32_t> tops;
    for (uint32_t i = 0; i < folders.count(); ++i) {
        const Folder& folder = folders[i];
        size_t last = folder.delimiter != 0 ? prStringFindLastByte(folder.name, folder.delimiter) : folder.name.count();
        if (folder.role == PrMailRole_Other && last != folder.name.count()) {
            PrStringView parent = prStringHead(folder.name, last);
            for (uint32_t j = 0; j < folders.count(); ++j) {
                if (j != i && folders[j].name == parent)
                    parents[i] = j;
            }
        }
        if (parents[i] == kNoParent)
            tops.push(i);
        else
            children[parents[i]].push(i);
    }
    // Walk the tree from the top, writing each row with its depth.
    Array<uint32_t> stack;
    Array<uint32_t> depths;
    for (uint32_t i = tops.count(); i-- > 0;) {
        stack.push(tops[i]);
        depths.push(depth);
    }
    while (!stack.isEmpty()) {
        uint32_t at = stack.last();
        uint32_t level = depths.last();
        stack.erase(stack.count() - 1);
        depths.erase(depths.count() - 1);
        bool open = !c.collapsedFolders.contains(sidebarFolderKey(account, folders[at].name));
        PrKitTreeItem place{.depth = level, .hasChildren = !children[at].isEmpty(), .open = open};
        c.sidebar.push(SidebarRow{.account = account, .folder = folders[at], .place = place});
        if (!open)
            continue;
        for (uint32_t i = children[at].count(); i-- > 0;) {
            stack.push(children[at][i]);
            depths.push(level + 1);
        }
    }
}

} // namespace

PrStringView shownName(const Folder& folder) {
    if (folder.role == PrMailRole_Inbox)
        return "Inbox";
    PrStringView name = folder.label.isEmpty() ? folder.name.view() : folder.label.view();
    if (folder.delimiter != 0) {
        size_t last = prStringFindLastByte(name, folder.delimiter);
        if (last != name.size)
            return prStringFrom(name, last + 1);
    }
    return name;
}

PrStringView parentName(const Folder& folder) {
    PrStringView name = folder.label.isEmpty() ? folder.name.view() : folder.label.view();
    PrStringView shown = shownName(folder);
    if (folder.role == PrMailRole_Inbox || shown.size == name.size)
        return {};
    return prStringHead(name, name.size - shown.size - 1);
}

PrIconKind iconOf(const Folder& folder) {
    switch (folder.role) {
        case PrMailRole_Trash:
            return PrIconKind_Trash;
        case PrMailRole_Junk:
            return PrIconKind_Alert;
        case PrMailRole_Drafts:
            return PrIconKind_Script;
        case PrMailRole_Sent:
            return PrIconKind_ArrowRight;
        case PrMailRole_Archive:
            return PrIconKind_Cube;
        default:
            return PrIconKind_Folder;
    }
}

PrStringView folderTitle(const Courier& c, PrStringView name) {
    for (const Folder& folder : c.folders) {
        if (folder.name == name)
            return shownName(folder);
    }
    return name;
}

Array<Folder> foldersOf(PrMailView* view, PrMailAccountId account) {
    Array<Folder> folders;
    for (uint32_t i = 0; i < prMailViewFolderCount(view, account); ++i) {
        PrMailFolder read = prMailViewFolder(view, account, i);
        folders.push(Folder{
            .name = String(read.name),
            .label = String(read.label),
            .delimiter = read.delimiter,
            .role = read.role,
            .selectable = read.selectable,
            .messages = read.messages,
            .unseen = read.unseen,
        });
    }
    sortItems(folders.span(), [](const Folder& a, const Folder& b) {
        if (a.role != b.role)
            return a.role != PrMailRole_Other && (b.role == PrMailRole_Other || a.role < b.role);
        return prStringCompareNatural(a.name, b.name) < 0;
    });
    return folders;
}

void buildFolders(Courier& c, PrLayoutNode pane) {
    PrKitTreeView tree{
        .key = prHashString("folders", 0),
        .count = c.sidebar.count(),
        .selection = &c.folderCursor,
        .items = c.sidebarItems.data(),
    };
    PrLayoutNode view = prKitTreeView(c.kit, pane, tree, {.rowHeight = kRowHeight, .place = {.flex = PrKitFlex_Fill}});
    PrKitRowWindow window = prKitListWindow(c.kit, view);
    for (uint32_t i = window.first; i < window.first + window.count && i < c.sidebar.count(); ++i) {
        const SidebarRow& entry = c.sidebar[i];
        // Show the row under the cursor, whether or not it opens anything.
        bool selected = i == c.folderCursor.lead;
        if (entry.heading) {
            // An account heading, which shows the account and its connection state.
            PrKitRow content{
                .index = i,
                .item = prHashString("heading", entry.account),
                .selected = selected,
                .heading = true,
            };
            PrLayoutNode row = prKitTreeRow(c.kit, view, content);
            prKitRowLabel(c.kit, row, {.text = entry.text}, PrKitTone_Secondary);
            PrStringView progress = accountProgress(c, entry.account);
            if (!progress.isEmpty())
                prKitRowMeta(c.kit, row, {.text = progress});
            continue;
        }
        const Folder& folder = entry.folder;
        PrKitRow content{.index = i, .item = prHashString(folder.name, entry.account), .selected = selected};
        PrLayoutNode row = prKitTreeRow(c.kit, view, content);
        prKitRowIcon(c.kit, row, {.icon = iconOf(folder)});
        prKitRowLabel(c.kit, row, {.text = shownName(folder)}, folder.selectable ? PrKitTone_Primary : PrKitTone_Muted);
        if (folder.unseen != 0)
            prKitRowMeta(c.kit, row, {.text = format("{}", folder.unseen)});
    }
    // Activating a row changes the rows, so do it after they are built.
    PrKitTreeFold fold{};
    PrKitSelectionEdit edit{};
    if (prKitFolded(c.kit, view, &fold))
        foldSidebarRow(c, fold.row, fold.open ? SidebarFold_Expand : SidebarFold_Collapse);
    else if (prKitSelectionEdited(c.kit, view, &edit))
        openSidebarRow(c, c.folderCursor.lead);
}

PrStringView inboxOf(const Courier& c) {
    for (const Folder& folder : c.folders) {
        if (folder.role == PrMailRole_Inbox)
            return folder.name;
    }
    return {};
}

bool openFolderKept(const Courier& c) {
    PrMailFolder kept{};
    return c.view != nullptr && prMailViewFindFolder(c.view, c.account, c.folder, &kept) && kept.kept;
}

void readSidebar(Courier& c) {
    if (c.store == nullptr)
        return;
    // Keep the cursor on the same item, matched by what the row shows, as the rows change around it.
    PrMailAccountId cursorAccount = 0;
    bool cursorHeading = false;
    String cursorFolder;
    bool cursorKept = c.folderCursor.lead < c.sidebar.count();
    if (cursorKept) {
        const SidebarRow& at = c.sidebar[c.folderCursor.lead];
        cursorAccount = at.account;
        cursorHeading = at.heading;
        cursorFolder = at.folder.name;
    }
    // The pane reads its own view, so other accounts' changes do not alter the list from what the interface read.
    PrMailView* view = prMailStoreView(c.store);
    c.sidebar.clear();
    uint32_t accounts = c.profile.accounts.count();
    for (const Account& account : c.profile.accounts) {
        Array<Folder> folders = foldersOf(view, account.id);
        uint32_t depth = 0;
        if (accounts > 1) {
            bool open = !c.collapsed.contains(account.id);
            PrKitTreeItem place{.depth = 0, .hasChildren = !folders.isEmpty(), .open = open};
            c.sidebar.push(SidebarRow{.account = account.id, .heading = true, .text = account.address, .place = place});
            if (!open)
                continue;
            depth = 1;
        }
        addFolderRows(c, account.id, folders, depth);
    }
    prMailViewRelease(view);
    c.sidebarItems.clear();
    for (const SidebarRow& row : c.sidebar)
        c.sidebarItems.push(row.place);
    // If the cursor's row is gone, move the cursor to the row of what is shown.
    uint32_t kept = kPrMailNone;
    uint32_t shown = kPrMailNone;
    for (uint32_t i = 0; i < c.sidebar.count(); ++i) {
        const SidebarRow& row = c.sidebar[i];
        bool cursor = row.account == cursorAccount && row.heading == cursorHeading && row.folder.name == cursorFolder;
        if (cursorKept && cursor)
            kept = i;
        if (row.account == c.account && (row.heading ? c.folder.isEmpty() : row.folder.name == c.folder))
            shown = i;
    }
    uint32_t lead = kept != kPrMailNone ? kept : shown != kPrMailNone ? shown : 0;
    c.folderCursor = PrKitSelection{lead, lead};
}

void foldSidebarRow(Courier& c, uint32_t index, SidebarFold fold) {
    if (index >= c.sidebar.count())
        return;
    bool open = fold == SidebarFold_Expand;
    const SidebarRow& row = c.sidebar[index];
    if (row.heading) {
        if (open)
            c.collapsed.erase(row.account);
        else
            c.collapsed.add(row.account);
    } else {
        String key = sidebarFolderKey(row.account, row.folder.name);
        if (open)
            c.collapsedFolders.erase(key);
        else
            c.collapsedFolders.add(static_cast<String&&>(key));
    }
    readSidebar(c);
}

void openSidebarRow(Courier& c, uint32_t index) {
    if (index >= c.sidebar.count())
        return;
    c.folderCursor = PrKitSelection{index, index};
    const SidebarRow& row = c.sidebar[index];
    PrMailAccountId account = row.account;
    if (row.heading) {
        if (account != c.account || !c.folder.isEmpty())
            showAccount(c, account, {}, DefaultFolder_None);
        return;
    }
    if (!row.folder.selectable)
        return;
    String name = row.folder.name;
    if (account != c.account) {
        showAccount(c, account, name);
        return;
    }
    for (uint32_t i = 0; i < c.folders.count(); ++i) {
        if (c.folders[i].name == name)
            openFolder(c, i);
    }
}

void openFolder(Courier& c, uint32_t index) {
    c.inboxWanted = false;
    if (index >= c.folders.count() || !c.folders[index].selectable || c.folders[index].name == c.folder)
        return;
    clearReading(c);
    c.selected.clear();
    c.folder = c.folders[index].name;
    c.messageCursor = PrKitSelection{};
    c.anchorUid = 0;
    c.leadUid = 0;
    // Move the folder pane's cursor to the folder's row when the store is read.
    c.folderCursor = PrKitSelection{kPrMailNone, kPrMailNone};
    // Show the stored messages immediately while the session syncs. Cancel the sync and the download of the folder
    // being left, so that the session moves to the new folder once the command in flight is done.
    readStore(c);
    c.loadingMessages = !openFolderKept(c);
    if (c.session != nullptr) {
        // A cancelled operation reports no finish, so clear its progress now.
        if (c.activity.operation == c.syncing)
            c.activity = MailNotice{};
        prMailSessionCancel(c.session, c.syncing);
        prMailSessionCancel(c.session, c.fetching);
        c.fetching = 0;
        c.syncFailed = false;
        c.syncing = prMailSessionSync(c.session, c.folder, PrMailPriority_Interactive);
    }
    if (c.messageCount != 0)
        showMessage(c, 0);
}

} // namespace courier
