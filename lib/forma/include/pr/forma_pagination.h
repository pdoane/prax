// Forma's pagination: the pages of a long list or a search's results, which the user moves among.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A pagination: its name, or empty for "Pagination", the bound index of the current page, from 0, and the number of
// pages.
typedef struct PrFormaPagination {
    PrUiKey key;
    PrStringView name;
    uint32_t* page;
    uint32_t count;
} PrFormaPagination;

// Creates a pagination, a navigation landmark that holds a row of buttons: the previous page, the first and the last
// pages, the pages beside the current one, an ellipsis for each run of pages between that it leaves out, and the next
// page. Activating a button changes the current page. The current page's button declares that it is the current page.
PrLayoutNode prFormaPagination(PrUiBuilder* builder, PrLayoutNode parent, PrFormaPagination pagination);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
