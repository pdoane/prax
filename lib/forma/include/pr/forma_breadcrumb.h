// Forma's breadcrumb: the path from the root of a hierarchy to the current page, each step of which leads back to its
// page.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A breadcrumb: its key, and its name, or empty for "Breadcrumb".
typedef struct PrFormaBreadcrumb {
    PrUiKey key;
    PrStringView name;
} PrFormaBreadcrumb;

// Creates a breadcrumb, a navigation landmark that holds its steps in a row, which wraps.
PrLayoutNode prFormaBreadcrumb(PrUiBuilder* builder, PrLayoutNode parent, PrFormaBreadcrumb breadcrumb);

// A step of a breadcrumb: its label, and whether it is the current page, which ends the path.
typedef struct PrFormaBreadcrumbItem {
    PrUiKey key;
    PrStringView label;
    bool current;
} PrFormaBreadcrumbItem;

// Creates a step of `breadcrumb`. A step that is not the current page is a link, whose page the caller goes to when it
// is activated (prFormaActivated). The current page is not a link, and declares that it is the current page.
PrLayoutNode prFormaBreadcrumbItem(PrUiBuilder* builder, PrLayoutNode breadcrumb, PrFormaBreadcrumbItem item);

// A separator between two steps of a breadcrumb.
typedef struct PrFormaBreadcrumbSeparator {
    PrUiKey key;
} PrFormaBreadcrumbSeparator;

// Creates a separator in `breadcrumb`, which the caller puts between each step and the next: a chevron that points
// along the path, toward the end of the line, and that a reader passes over.
PrLayoutNode prFormaBreadcrumbSeparator(PrUiBuilder* builder, PrLayoutNode breadcrumb,
    PrFormaBreadcrumbSeparator separator);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
