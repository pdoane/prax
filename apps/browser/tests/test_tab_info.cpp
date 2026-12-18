#include "apps/browser/tab_info.h"
#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace browser;
using namespace harness;

namespace {

// A publication of a loaded page whose view asks for nothing.
TabInfo loaded() {
    TabInfo info;
    info.url = "https://example.com/";
    info.title = "Example";
    return info;
}

} // namespace

TEST_CASE("a publication is the same as one that shows the same document with the same output") {
    CHECK(tabInfoIsSame(loaded(), loaded()));
}

TEST_CASE("a publication differs from one in another state of the document") {
    TabInfo titled = loaded();
    titled.title = "Another";
    CHECK(!tabInfoShowsSameDocument(loaded(), titled));
    CHECK(!tabInfoIsSame(loaded(), titled));
}

TEST_CASE("a publication differs if its document starts or stops asking for frames") {
    TabInfo asking = loaded();
    asking.output.wantsFrame = true;
    CHECK(tabInfoShowsSameDocument(loaded(), asking));
    CHECK(!tabInfoIsSame(asking, loaded()));
    CHECK(!tabInfoIsSame(loaded(), asking));
}

TEST_CASE("a publication differs if its document's cursor, frame time or text input changes") {
    TabInfo cursor = loaded();
    cursor.output.cursor = PrAppCursor_Text;
    CHECK(!tabInfoIsSame(loaded(), cursor));
    TabInfo timed = loaded();
    timed.output.frameTime = manualTime(2500);
    CHECK(!tabInfoIsSame(loaded(), timed));
    TabInfo input = loaded();
    input.output.hasTextInput = true;
    input.output.textInput = PrRect{10, 20, 11, 36};
    TabInfo taller = input;
    taller.output.textInput.bottom = 40;
    CHECK(!tabInfoIsSame(loaded(), input));
    CHECK(!tabInfoIsSame(input, taller));
}
