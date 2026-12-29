// Forma's tabs: a row of tabs, each of which shows its panel.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A row of tabs: its key, its name, and whether it is disabled.
typedef struct PrFormaTabList {
    PrUiKey key;
    PrStringView name;
    bool disabled;
} PrFormaTabList;

// Creates a row of tabs, which is one stop of Tab traversal, at its selected tab. The arrow keys along the row select
// the tab before or after, wrapping at either end, and Home and End the first and the last.
PrLayoutNode prFormaTabList(PrUiBuilder* builder, PrLayoutNode parent, PrFormaTabList list);

// A tab: its key, its label, whether it is the selected one, and whether it is disabled.
typedef struct PrFormaTab {
    PrUiKey key;
    PrStringView label;
    bool selected;
    bool disabled;
} PrFormaTab;

// Creates a tab of `list`, which must be a row of tabs itself. The caller selects it when it is activated
// (prFormaActivated), by a click or by the keyboard.
PrLayoutNode prFormaTab(PrUiBuilder* builder, PrLayoutNode list, PrFormaTab tab);

// The panel of the selected tab: its key, and its name, the selected tab's label.
typedef struct PrFormaTabPanel {
    PrUiKey key;
    PrStringView name;
} PrFormaTabPanel;

// Creates the panel that the selected tab shows, a column that the caller fills, which is a stop of Tab after the tabs.
PrLayoutNode prFormaTabPanel(PrUiBuilder* builder, PrLayoutNode parent, PrFormaTabPanel panel);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
