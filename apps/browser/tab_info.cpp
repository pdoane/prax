// What the chrome and the window show of a tab's page, which the page's thread publishes, and when a publication
// changes it.

#include "apps/browser/tab_info.h"

namespace browser {

bool tabInfoShowsSameDocument(const TabInfo& a, const TabInfo& b) {
    return a.url == b.url && a.title == b.title && a.iconUrl == b.iconUrl && a.loading == b.loading &&
        a.canGoBack == b.canGoBack && a.canGoForward == b.canGoForward;
}

bool tabInfoIsSame(const TabInfo& a, const TabInfo& b) {
    const PrAppOutput& x = a.output;
    const PrAppOutput& y = b.output;
    // A view reports no title bar regions.
    bool sameInput = x.hasTextInput == y.hasTextInput && x.textInputKind == y.textInputKind &&
        x.textInput.left == y.textInput.left && x.textInput.top == y.textInput.top &&
        x.textInput.right == y.textInput.right && x.textInput.bottom == y.textInput.bottom &&
        x.textInputWindow == y.textInputWindow;
    bool samePdf = a.pdf == b.pdf && a.pdfPage == b.pdfPage;
    return tabInfoShowsSameDocument(a, b) && samePdf && x.cursor == y.cursor && x.wantsFrame == y.wantsFrame &&
        sameInput && x.frameTime == y.frameTime && x.dropOperation == y.dropOperation;
}

} // namespace browser
