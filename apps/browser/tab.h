// Tabs: each tab's page on the page's thread, and what the window's thread asks of it.

#pragma once

#include "pr/base.h"
#include "pr/pdf_document.h"
#include "pr/string_view.h"

#include "apps/browser/browser.h"

#include <stdint.h>

PR_ASSUME_NONNULL_BEGIN

namespace browser {

using namespace pr;

// Opens a tab at `index` in the tab strip, or last if `index` is past the last tab, which loads `url`, or shows the
// start page if `url` is empty. The page opens on the page's thread. Returns the tab.
Tab* tabOpen(Browser& b, PrStringView url, uint32_t index);

// Returns the tab's id in the tab strip and the compositor, which no other tab of the browser has had, and the window's
// thread's tab of an id, or null for one that is closed, or 0. What outlives a tab, as a dialog does, names it by its
// id.
uint64_t tabId(const Tab& tab);
Tab* PR_NULLABLE tabFromId(const Browser& b, uint64_t id);

// Returns the tab at `index` in the tab strip, or null past the last tab.
Tab* PR_NULLABLE tabAt(const Browser& b, uint32_t index);

// Opens a tab after the active one, which loads `url`, or shows the start page if `url` is empty, and makes it the
// active tab.
void tabOpenNext(Browser& b, PrStringView url);

// Where tabsLoad loads a URL.
enum {
    TabTarget_Active,               // the active tab
    TabTarget_New,                  // a new tab after the active one, which becomes the active tab
};
typedef uint8_t TabTarget;

// Loads `url` in the tab that `target` names.
void tabsLoad(Browser& b, PrStringView url, TabTarget target);

// Shows the history page: activates the tab that shows it, or else loads it in the active tab if that tab shows the
// start page, or else in a new tab.
void tabsShowHistory(Browser& b);

// Closes the tab, and remembers its URL so that it can reopen. If it was active, the tab after it becomes active, or
// the last tab. Closing the last tab opens the start page. The page closes on the page's thread.
void tabClose(Browser& b, Tab& tab);

// Makes the tab the active tab, which shows and takes input, and hides the others.
void tabActivate(Browser& b, Tab& tab);

// Shows the active tab, which the strip selects, and hides the others, unless it shows already.
void tabsShowActive(Browser& b);

// Navigates the tab's page to `url`, as a user does by entering an address.
void tabNavigate(Browser& b, Tab& tab, PrStringView url);

// Traverses the tab's session history by `delta` entries, or reloads it for zero.
void tabTraverse(Tab& tab, int32_t delta);

// Moves the tab's PDF viewer to the page at `index` of its PDF (prHtmlPdfViewerGoToPage), or to `destination`
// (prHtmlPdfViewerGoTo), on the page's thread, and the chrome shows the page as current at once. The move is for the
// PDF that the tab's last publication showed (TabInfo::pdf), and nothing moves if the tab shows no PDF, the page is
// none of its pages, or the tab's document no longer shows it once the page's thread runs the move.
void tabGoToPage(Browser& b, Tab& tab, uint32_t index);
void tabGoTo(Browser& b, Tab& tab, const PrPdfDestination& destination);

// Prints the tab's document as a PDF to `file`, the file that a Save dialog answered. The print starts from scratch:
// the page's thread loads the URL of the tab's document again in a print of its own (pr/html_print.h), whose page
// nobody sees, laid out for print media on US letter paper and presented by the prints' renderer in memory, so that the
// PDF holds its images whatever renderer the window has. Nothing of the page that the tab shows carries over: not its
// scroll offsets, its form controls' values, nor what its scripts changed. The tab's page goes on as it was. The print
// runs on the agent's event loop with the pages, and once it has loaded with every image of its pages, it writes the
// PDF and publishes it; the window's thread saves it as it takes what the page's thread published (tabsRefresh). A
// print that is not ready yet gives way to the tab's next print, and to its closing. An archival print is a PDF/A-4
// document (PrDrawWriterOptions::archival).
void tabPrint(Browser& b, Tab& tab, PrAppDataSource file, bool archival);

// Takes what the page's thread published of each tab since the last call, and records in the history each document that
// loaded. Returns true if anything changed.
bool tabsRefresh(Browser& b);

// Removes the visit to `url` from the history, or every visit if `url` is empty, and saves the history. The links to
// the URLs removed become unvisited in every tab's page.
void tabsForget(Browser& b, PrStringView url);

// Gives every page, and the scripts of the pages, the user's preferred languages as the application reports them now.
// The browser calls it once it starts, and again for each LocaleChanged event.
void tabsSetLanguages(Browser& b, PrApp* app);

// Reads the local time zone again, for the history and for the scripts' dates. The browser calls it once it starts, and
// again for each TimeZoneChanged event.
void tabsSetTimeZone(Browser& b, PrApp* app);

// Runs the page's thread: the agent's event loop, until the agent stops.
void tabsRun(Browser& b);

// Closes every tab's page, and the script engine, on the page's thread, and stops the agent's event loop. The window's
// thread forgets its tabs.
void tabsShutdown(Browser& b);

} // namespace browser

PR_ASSUME_NONNULL_END
