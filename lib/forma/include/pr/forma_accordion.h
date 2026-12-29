// Forma's accordion: a stack of sections, each a header that shows and hides its panel, as the questions of a FAQ.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// An accordion: its key, its name, if it has one, and the key of its open section, or zero for none, which the caller
// holds, for an accordion that opens one section at a time. An accordion without it lets each section open and close by
// itself.
typedef struct PrFormaAccordion {
    PrUiKey key;
    PrStringView name;
    PrUiKey* PR_NULLABLE open;
} PrFormaAccordion;

// Creates an accordion, a column of sections apart by rules, which fills the width of its parent.
PrLayoutNode prFormaAccordion(PrUiBuilder* builder, PrLayoutNode parent, PrFormaAccordion accordion);

// A section of an accordion: its key, which is not zero, its title, whether it is open, which the caller holds, or the
// section keeps if `open` is null, and whether it is disabled. The section of an accordion that opens one at a time is
// open while it is the accordion's open section, and takes no `open` of its own.
typedef struct PrFormaAccordionItem {
    PrUiKey key;
    PrStringView title;
    bool* PR_NULLABLE open;
    bool disabled;
} PrFormaAccordionItem;

// Creates a section of `accordion`, which must be an accordion itself: a header that shows its title, and below it,
// while the section is open, its panel. Returns the panel, a column that the caller fills, or none while the section is
// closed. Activating the header opens and closes the section, and closes the accordion's other section if it opens one
// at a time. The header is a heading that holds a button, which declares that it expands, and whether it is expanded,
// and the panel is a region named by the title, which fades in as the section opens.
PrLayoutNode prFormaAccordionItem(PrUiBuilder* builder, PrLayoutNode accordion, PrFormaAccordionItem item);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
