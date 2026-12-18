// Session history: the entries of a traversable's documents, and the History interface over them.
//
// html - https://html.spec.whatwg.org/multipage/browsing-the-web.html#session-history
// html - https://html.spec.whatwg.org/multipage/nav-history-apis.html#the-history-interface

#pragma once

#include "pr/html.h"
#include "pr/html_history.h"
#include "pr/html_page.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A session history entry (html/#session-history-entry) of one navigable of the traversable.
struct HtmlHistoryEntry {
    PrRawString url;
    PrRawString state;          // html/#she-classic-history-api-state, serialized, or null
    uint64_t document;          // the number of the document whose entry it is (HtmlSessionHistory::documents)
    uint64_t navigable;         // 0 for the top-level traversable, or a frame's number (HtmlSessionHistory::navigables)
    uint32_t step;              // html/#she-step
    PrHtmlScrollRestoration scrollRestoration;
    bool initial;               // the entry of a navigable's initial about:blank, which its first load replaces
};

// How a document that a navigable commits takes its entry (htmlHistoryCommit).
enum {
    HtmlHistoryCommit_Push,     // pushes an entry at a new step after the current one, dropping the steps after it
    HtmlHistoryCommit_Traverse, // takes the navigable's entry at a step, which keeps its state, as a traversal does
    HtmlHistoryCommit_Reload,   // takes the navigable's current entry, which keeps its state
    HtmlHistoryCommit_Replace,  // replaces the navigable's current entry, as location.replace() does

    // Records a navigable's initial about:blank: replaces the navigable's current initial entry if it has one, and
    // otherwise adds an entry at the current step.
    HtmlHistoryCommit_Initial,
};
typedef uint8_t HtmlHistoryCommit;

// A top-level traversable's session history (html/#tn-session-history-entries): the entries of every navigable in it,
// in the order of their steps, and its current step (html/#tn-current-session-history-step). A navigable's current
// entry is its last entry at or before the current step, and a new frame's initial entry takes the current step, so
// that only navigations add steps. Finding a navigable's entry at a step scans the entries, so each query costs time
// linear in the length of the history, which stays short.
struct HtmlSessionHistory {
    RawArray<HtmlHistoryEntry> entries;
    uint64_t documents;         // the number given to the last document that committed an entry
    uint64_t navigables;        // the number given to the last frame that took entries
    uint32_t step;
};

// Records the commit of a new document of `navigable` at `url`, in the entry that `commit` selects. `step` selects the
// entry for a traversal. A push replaces the entry of the initial about:blank, if that entry is current. A commit with
// no entry to take pushes one. Returns the document's number.
uint64_t htmlHistoryCommit(HtmlSessionHistory* history, uint64_t navigable, PrStringView url, HtmlHistoryCommit commit,
    uint32_t step);

// Removes the entries of a destroyed frame's navigable (html/#destroy-a-child-navigable). The current step moves back
// to the last remaining step at or before it.
void htmlHistoryForget(HtmlSessionHistory* history, uint64_t navigable);

// Returns the number of the top-level traversable's own entries, without those of its frames.
uint32_t htmlHistoryTopLevelEntryCount(const HtmlSessionHistory* history);

// Frees the entries.
void htmlHistoryReset(HtmlSessionHistory* history);

// Fires popstate at the window, whose history state the event carries, and queues a hashchange from `oldUrl` to the
// document's URL if their fragments differ (html/#update-document-for-history-step-application).
void htmlHistoryNotify(PrHtmlWindow* window, PrStringView oldUrl);

// Adds an entry for the window's document at its URL, with `state`, which it takes, or replaces the current entry with
// it, as the URL and history update steps and a fragment navigation do (html/#url-and-history-update-steps,
// html/#navigate-fragid). The document of an initial about:blank replaces its entry. The history state becomes `state`.
void htmlHistoryUpdate(PrHtmlWindow* window, PrRawString state, PrHtmlHistoryHandling handling);

// Queues a traversal of the window's session history by `delta` steps, which each navigable of the traversable follows
// to its entry at the step it reaches (prHtmlPageTraverse). A delta of 0 reloads the window's document.
void htmlHistoryTraverse(PrHtmlWindow* window, int32_t delta);

// Creates the trusted BeforeUnloadEvent that the steps to fire beforeunload fire (html/#steps-to-fire-beforeunload):
// cancelable, with an empty returnValue, created at `time`. The caller holds the one reference.
PrHtmlBeforeUnloadEvent* htmlBeforeUnloadEventCreate(PrClockTime time);

} // namespace pr_impl

// C opaque types
struct PrHtmlSessionHistory : pr_impl::HtmlSessionHistory {};

PR_ASSUME_NONNULL_END
