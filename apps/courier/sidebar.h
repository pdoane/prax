// Courier's folder pane: each account's folders, as a tree, and opening them.

#pragma once

#include "apps/courier/courier.h"

PR_ASSUME_NONNULL_BEGIN

namespace courier {

// Returns a folder's display name: the last level of its hierarchical name, or "Inbox" for the inbox.
PrStringView shownName(const Folder& folder);

// Returns the display path of a folder's ancestors, or empty for a top-level folder.
PrStringView parentName(const Folder& folder);

// Returns the icon of a folder, from its role.
PrIconKind iconOf(const Folder& folder);

// Returns the display name of folder `name`, or `name` itself if the folder is unknown.
PrStringView folderTitle(const Courier& c, PrStringView name);

// Returns `account`'s folders in `view`: the inbox first, then the special folders in their usual order, then the rest
// by name.
Array<Folder> foldersOf(PrMailView* view, PrMailAccountId account);

// Builds the folder pane in `pane`: each account's folders as a tree.
void buildFolders(Courier& c, PrLayoutNode pane);

// Returns the name of the account's inbox, or empty if it has none.
PrStringView inboxOf(const Courier& c);

// Returns whether the store holds the open folder's messages, as of the interface's last read of it.
bool openFolderKept(const Courier& c);

// Rebuilds the folder pane's rows from the store: each account's folders, under the account's heading if there are
// several accounts, omitting the folders of collapsed accounts.
void readSidebar(Courier& c);

// Folds the folder pane row at `index` as `fold` says.
void foldSidebarRow(Courier& c, uint32_t index, SidebarFold fold);

// Opens the folder pane row at `index`: a folder, of any account, or a heading, which shows its account with no folder
// open so that the status line shows that account's connection state.
void openSidebarRow(Courier& c, uint32_t index);

// Opens the folder at index `index`.
void openFolder(Courier& c, uint32_t index);

} // namespace courier

PR_ASSUME_NONNULL_END
